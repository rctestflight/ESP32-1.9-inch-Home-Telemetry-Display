// As of November 2026 this code is used to monitor sump pump status and water levels

#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include "sump_monitor.h"

#define LCD_CS 15
#define LCD_DC 2
#define LCD_RST 4
#define LCD_BLK 32

constexpr uint8_t ESPNOW_CHANNEL = 1;
constexpr uint32_t PLOT_DURATION_SECONDS = 3600;  // Full width of the plot, in seconds.
static_assert(PLOT_DURATION_SECONDS > 0, "Plot duration must be at least one second");
constexpr size_t MESSAGE_QUEUE_SIZE = 64;
constexpr int PLOT_X = 20;
constexpr int PLOT_TOP = 24;
constexpr int PLOT_BOTTOM = 148;
constexpr int MOTOR_TOP = 153;
constexpr int MOTOR_ROW_HEIGHT = 4;
constexpr uint16_t DEVICE_COLORS[SumpMonitor::DEVICE_COUNT] = {
    0x0013, 0x041F, 0x04A0, 0xFC00};

struct ReceivedMessage {
  uint64_t receivedAt;
  uint16_t length;
  uint8_t data[ESP_NOW_MAX_DATA_LEN];
};

Adafruit_ST7789 lcd(LCD_CS, LCD_DC, LCD_RST);
SumpMonitor monitor(PLOT_DURATION_SECONDS);
QueueHandle_t messageQueue = nullptr;
bool receiverReady = false;
portMUX_TYPE dropMutex = portMUX_INITIALIZER_UNLOCKED;
uint32_t droppedMessages = 0;

uint64_t nowMilliseconds() {
  return static_cast<uint64_t>(esp_timer_get_time()) / 1000;
}

void receiveCallback(const uint8_t *mac, const uint8_t *data, int len) {
  (void)mac;
  if (len <= 0 || len > ESP_NOW_MAX_DATA_LEN || data == nullptr) {
    portENTER_CRITICAL(&dropMutex);
    ++droppedMessages;
    portEXIT_CRITICAL(&dropMutex);
    return;
  }

  ReceivedMessage message;
  message.receivedAt = nowMilliseconds();
  message.length = static_cast<uint16_t>(len);
  memcpy(message.data, data, message.length);
  if (xQueueSend(messageQueue, &message, 0) != pdTRUE) {
    portENTER_CRITICAL(&dropMutex);
    ++droppedMessages;
    portEXIT_CRITICAL(&dropMutex);
  }
}

int levelY(float level) {
  if (level < 0) level = 0;
  if (level > 100) level = 100;
  return PLOT_BOTTOM - static_cast<int>((PLOT_BOTTOM - PLOT_TOP) * level / 100.0f + 0.5f);
}

int traceCenterY(float level) {
  const int y = levelY(level);
  if (y <= PLOT_TOP) return PLOT_TOP + 1;
  if (y >= PLOT_BOTTOM) return PLOT_BOTTOM - 1;
  return y;
}

void drawPlot() {
  lcd.fillRect(0, PLOT_TOP, lcd.width(), lcd.height() - PLOT_TOP, ST77XX_WHITE);
  const size_t count = monitor.sampleCount();
  const int firstX = PLOT_X + SumpMonitor::HISTORY_SIZE - count;
  for (size_t i = 0; i < count; ++i) {
    const SumpMonitor::Sample &sample = monitor.sample(i);
    const int x = firstX + i;
    for (size_t device = 0; device < SumpMonitor::DEVICE_COUNT; ++device) {
      const uint8_t mask = 1U << device;
      if (sample.valid & mask) {
        const int y = traceCenterY(sample.level[device]);
        if (i > 0 && (monitor.sample(i - 1).valid & mask)) {
          const int previousY = traceCenterY(monitor.sample(i - 1).level[device]);
          for (int offset = -1; offset <= 1; ++offset) {
            lcd.drawLine(x - 1, previousY + offset, x, y + offset, DEVICE_COLORS[device]);
          }
        } else {
          lcd.drawFastVLine(x, y - 1, 3, DEVICE_COLORS[device]);
        }
        if (sample.motorOn & mask) {
          lcd.drawFastVLine(x, MOTOR_TOP + device * MOTOR_ROW_HEIGHT,
                            MOTOR_ROW_HEIGHT, DEVICE_COLORS[device]);
        }
      }
    }
  }
}

void drawAges(uint64_t now) {
  lcd.fillRect(128, 0, lcd.width() - 128, 16, ST77XX_WHITE);
  lcd.setTextSize(1);
  lcd.setTextWrap(false);
  for (size_t device = 0; device < SumpMonitor::DEVICE_COUNT; ++device) {
    const SumpMonitor::Device &state = monitor.device(device);
    const uint64_t age = state.seen && now >= state.receivedAt ? now - state.receivedAt : 0;
    if (!monitor.counterVisible(device, now)) continue;

    lcd.setTextColor(DEVICE_COLORS[device]);
    lcd.setCursor(128 + device * 48, 4);
    lcd.printf("%u:", static_cast<unsigned>(device + 1));
    if (!state.seen) {
      lcd.print("--");
    } else if (age / 1000 > 9999) {
      lcd.print("9999+");
    } else {
      lcd.printf("%lu", static_cast<unsigned long>(age / 1000));
    }
  }
}

void showError(const char *message, esp_err_t error) {
  Serial.printf("%s (error %d)\n", message, static_cast<int>(error));
  lcd.fillScreen(ST77XX_WHITE);
  lcd.setTextColor(ST77XX_RED);
  lcd.setTextSize(2);
  lcd.setCursor(0, 0);
  lcd.println(message);
}

void setup() {
  Serial.begin(115200);
  pinMode(LCD_BLK, OUTPUT);
  digitalWrite(LCD_BLK, HIGH);
  lcd.init(170, 320);
  lcd.setRotation(1);
  lcd.fillScreen(ST77XX_WHITE);
  monitor.begin(nowMilliseconds());
  drawPlot();
  drawAges(nowMilliseconds());

  messageQueue = xQueueCreate(MESSAGE_QUEUE_SIZE, sizeof(ReceivedMessage));
  if (messageQueue == nullptr) {
    showError("Message queue failed", ESP_ERR_NO_MEM);
    return;
  }
  if (!WiFi.mode(WIFI_STA)) {
    showError("Wi-Fi setup failed", ESP_FAIL);
    return;
  }
  WiFi.disconnect();

  esp_err_t error = esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (error == ESP_OK) error = esp_now_init();
  if (error != ESP_OK) {
    showError("Radio setup failed", error);
    return;
  }
  error = esp_now_register_recv_cb(receiveCallback);
  if (error != ESP_OK) {
    showError("Receive setup failed", error);
    return;
  }
  receiverReady = true;
  Serial.printf("Listening on channel %u, MAC %s\n", ESPNOW_CHANNEL, WiFi.macAddress().c_str());
}

void loop() {
  if (!receiverReady) {
    delay(100);
    return;
  }

  bool plotChanged = false;
  bool ageChanged = false;
  ReceivedMessage message;
  for (size_t i = 0; i < MESSAGE_QUEUE_SIZE &&
                     xQueueReceive(messageQueue, &message, 0) == pdTRUE; ++i) {
    SumpReading reading;
    const ParseResult result = parseSumpMessage(message.data, message.length, reading);
    if (result == ParseResult::Ignored) continue;
    if (result == ParseResult::Invalid) {
      Serial.println("Invalid Sump message");
      continue;
    }
    plotChanged |= monitor.advance(message.receivedAt);
    monitor.update(reading, message.receivedAt);
    ageChanged = true;
    size_t length = message.length;
    if (length > 0 && message.data[length - 1] == 0) --length;
    Serial.write(message.data, length);
    if (length == 0 || message.data[length - 1] != '\n') Serial.println();
  }

  portENTER_CRITICAL(&dropMutex);
  const uint32_t dropped = droppedMessages;
  droppedMessages = 0;
  portEXIT_CRITICAL(&dropMutex);
  if (dropped != 0) {
    Serial.printf("Dropped %lu ESP-NOW messages\n", static_cast<unsigned long>(dropped));
  }

  const uint64_t now = nowMilliseconds();
  plotChanged |= monitor.advance(now);
  static uint64_t lastAgeUpdate = 0;
  if (plotChanged) drawPlot();
  if (ageChanged || now - lastAgeUpdate >= 500) {
    drawAges(now);
    lastAgeUpdate = now;
  }
  delay(uxQueueMessagesWaiting(messageQueue) == 0 ? 10 : 1);
}
