// As of November 2026 this code is used to monitor sump pump status and water levels

#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <EEPROM.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "packet_csv.h"
#include "sump_monitor.h"

#define LCD_CS 15
#define LCD_DC 2
#define LCD_RST 4
#define LCD_BLK 32

#define SD_CS 5
#define SD_SCK 14
#define SD_MOSI 13
#define SD_MISO 12

constexpr const char *SUMP_DEVICE_MACS[SUMP_DEVICE_COUNT] = {
    "DC:06:75:34:15:90",  // Sump 1
    "CC:BA:97:4D:84:B8",  // Sump 2
    "dc:06:75:3e:f2:04",  // Sump 3
    "",  // Sump 4
};
uint8_t sumpDeviceMacs[SUMP_DEVICE_COUNT][MAC_LENGTH] = {};
constexpr uint8_t ESPNOW_CHANNEL = 1; //WiFi channel for ESPNOW communication

constexpr uint32_t PLOT_DURATION_SECONDS = 28800;  // Full width of the plot, in seconds. 10800 = 3 hrs
static_assert(PLOT_DURATION_SECONDS > 0, "Plot duration must be at least one second");
constexpr size_t MESSAGE_QUEUE_SIZE = 64;
constexpr uint32_t RANGE_MAGIC = 0x4C565231;  // "LVR1"
constexpr uint64_t RANGE_SAVE_INTERVAL_MS = 60000;  // Limits flash wear
constexpr int PLOT_X = 20;
constexpr int PLOT_TOP = 48;
constexpr int PLOT_BOTTOM = 148;
constexpr int MOTOR_TOP = 153; 
constexpr int MOTOR_ROW_HEIGHT = 4;
constexpr int MOTOR_BAR_WIDTH = 3;  // Pixels per motor-on sample
constexpr uint16_t DEVICE_COLORS[SumpMonitor::DEVICE_COUNT] = {
    0x0013, 0x041F, 0x04A0, 0xFC00};

struct ReceivedMessage {
  uint64_t receivedAt;
  uint16_t length;
  uint8_t data[ESP_NOW_MAX_DATA_LEN];
};

struct StoredRanges {
  uint32_t magic;
  uint8_t valid[SumpMonitor::DEVICE_COUNT];
  float minimum[SumpMonitor::DEVICE_COUNT];
  float maximum[SumpMonitor::DEVICE_COUNT];
  uint32_t checksum;
};

Adafruit_ST7789 lcd(LCD_CS, LCD_DC, LCD_RST);
SPIClass sdSpi(HSPI);
int packetLog = -1;
unsigned long packetLogNumber = 0;
SumpMonitor monitor(PLOT_DURATION_SECONDS);
RecentMessages recentMessages;
QueueHandle_t messageQueue = nullptr;
bool receiverReady = false;
portMUX_TYPE dropMutex = portMUX_INITIALIZER_UNLOCKED;
uint32_t droppedMessages = 0;

uint64_t nowMilliseconds() {
  return static_cast<uint64_t>(esp_timer_get_time()) / 1000;
}

void drawLogStatus() {
  lcd.fillRect(0, 0, 128, 16, ST77XX_WHITE);
  lcd.setTextSize(1);
  lcd.setTextWrap(false);
  lcd.setTextColor(packetLog >= 0 ? ST77XX_BLACK : ST77XX_RED);
  lcd.setCursor(0, 4);
  if (packetLogNumber == 0) {
    lcd.print("SD error");
  } else {
    lcd.printf("CSV %lu%s", packetLogNumber, packetLog >= 0 ? "" : "!");
  }
}

bool writeLog(const char *data, size_t length) {
  const ssize_t written = write(packetLog, data, length);
  if (written < 0) {
    Serial.printf("SD log write failed: %s; logging disabled\n", strerror(errno));
  } else if (static_cast<size_t>(written) != length) {
    Serial.printf("SD log short write (%d of %u bytes); logging disabled\n",
                  static_cast<int>(written), static_cast<unsigned>(length));
  } else if (fsync(packetLog) != 0) {
    Serial.printf("SD log sync failed: %s; logging disabled\n", strerror(errno));
  } else {
    return true;
  }
  close(packetLog);
  packetLog = -1;
  drawLogStatus();
  return false;
}

void beginPacketLog() {
  sdSpi.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS, sdSpi)) {
    Serial.println("SD card initialization failed; logging disabled");
    return;
  }
  char name[16];
  for (unsigned long i = 1; i <= 99999; ++i) {
    snprintf(name, sizeof(name), "/log%05lu.csv", i);
    char path[20];
    snprintf(path, sizeof(path), "/sd%s", name);
    packetLog = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (packetLog < 0) {
      if (errno == EEXIST) continue;
      Serial.printf("Cannot create SD log %s: %s; logging disabled\n", name, strerror(errno));
      return;
    }
    packetLogNumber = i;
    const char header[] = "time,device,depth,current,temp,humidity\n";
    if (writeLog(header, sizeof(header) - 1)) Serial.printf("Logging packets to %s\n", name);
    return;
  }
  Serial.println("No available SD log filename; logging disabled");
}

void logPacket(const ReceivedMessage &message, const SumpReading &reading) {
  if (packetLog < 0) return;
  char row[ESP_NOW_MAX_DATA_LEN + 32];
  const size_t length = formatPacketCsv(row, sizeof(row), message.receivedAt,
                                        reading.device + 1, message.data, message.length);
  if (length == 0) {
    Serial.println("SD log row formatting failed; logging disabled");
    close(packetLog);
    packetLog = -1;
    drawLogStatus();
    return;
  }
  writeLog(row, length);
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

uint32_t rangesChecksum(const StoredRanges &stored) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&stored);
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < offsetof(StoredRanges, checksum); ++i) {
    hash = (hash ^ bytes[i]) * 16777619u;
  }
  return hash;
}

void loadRanges() {
  StoredRanges stored;
  EEPROM.get(0, stored);
  if (stored.magic != RANGE_MAGIC || stored.checksum != rangesChecksum(stored)) {
    Serial.println("No saved level ranges");
    return;
  }
  for (size_t i = 0; i < SumpMonitor::DEVICE_COUNT; ++i) {
    if (stored.valid[i] == 1 && isfinite(stored.minimum[i]) &&
        isfinite(stored.maximum[i]) && stored.minimum[i] <= stored.maximum[i]) {
      monitor.setRange(i, stored.minimum[i], stored.maximum[i]);
    }
  }
}

void saveRanges() {
  StoredRanges stored = {};
  stored.magic = RANGE_MAGIC;
  for (size_t i = 0; i < SumpMonitor::DEVICE_COUNT; ++i) {
    const LevelRange &range = monitor.range(i);
    stored.valid[i] = range.valid ? 1 : 0;
    stored.minimum[i] = range.minimum;
    stored.maximum[i] = range.maximum;
  }
  stored.checksum = rangesChecksum(stored);
  EEPROM.put(0, stored);
  if (!EEPROM.commit()) Serial.println("Saving level ranges failed");
}

int levelY(size_t device, float level) {
  return PLOT_BOTTOM - static_cast<int>(
      (PLOT_BOTTOM - PLOT_TOP) * monitor.range(device).percent(level) / 100.0f + 0.5f);
}

int traceCenterY(size_t device, float level) {
  const int y = levelY(device, level);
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
        const int y = traceCenterY(device, sample.level[device]);
        if (i > 0 && (monitor.sample(i - 1).valid & mask)) {
          const int previousY = traceCenterY(device, monitor.sample(i - 1).level[device]);
          for (int offset = -1; offset <= 1; ++offset) {
            lcd.drawLine(x - 1, previousY + offset, x, y + offset, DEVICE_COLORS[device]);
          }
        } else {
          lcd.drawFastVLine(x, y - 1, 3, DEVICE_COLORS[device]);
        }
        if (sample.motorOn & mask) {
          lcd.fillRect(x - (MOTOR_BAR_WIDTH - 1), MOTOR_TOP + device * MOTOR_ROW_HEIGHT,
                       MOTOR_BAR_WIDTH, MOTOR_ROW_HEIGHT, DEVICE_COLORS[device]);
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

void drawEnvironment() {
  lcd.fillRect(0, 16, lcd.width(), PLOT_TOP - 16, ST77XX_WHITE);
  lcd.setTextSize(1);
  lcd.setTextWrap(false);
  for (size_t device = 0; device < SumpMonitor::DEVICE_COUNT; ++device) {
    const SumpMonitor::Device &state = monitor.device(device);
    if (!state.hasEnvironment) continue;
    lcd.setTextColor(DEVICE_COLORS[device]);
    lcd.setCursor(0, 16 + device * 8);
    lcd.printf("%u:", static_cast<unsigned>(device + 1));
    const float values[] = {state.temperature, state.humidity};
    const char units[] = {'F', '%'};
    for (size_t i = 0; i < 2; ++i) {
      char text[9];
      const int length = snprintf(text, sizeof(text), "%.1f", static_cast<double>(values[i]));
      if (length < 0 || static_cast<size_t>(length) >= sizeof(text)) {
        lcd.print("OVF");
      } else {
        lcd.print(text);
      }
      lcd.write(units[i]);
      if (i == 0) lcd.print(' ');
    }
    lcd.printf(" H:%llu", static_cast<unsigned long long>(state.hopNumber));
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
  if (EEPROM.begin(sizeof(StoredRanges))) {
    loadRanges();
  } else {
    Serial.println("EEPROM setup failed; level ranges will not be saved");
  }
  monitor.begin(nowMilliseconds());
  drawPlot();
  drawAges(nowMilliseconds());
  drawEnvironment();

  beginPacketLog();
  drawLogStatus();

  for (size_t i = 0; i < SUMP_DEVICE_COUNT; ++i) {
    const char *mac = SUMP_DEVICE_MACS[i];
    if (*mac != '\0' && (!parseMac(mac, sumpDeviceMacs[i]) || *mac != '\0')) {
      Serial.printf("Invalid MAC for Sump %u\n", static_cast<unsigned>(i + 1));
      showError("Invalid sump MAC", ESP_FAIL);
      return;
    }
    if (!isConfiguredMac(sumpDeviceMacs[i])) {
      Serial.printf("Sump %u MAC not configured\n", static_cast<unsigned>(i + 1));
      continue;
    }
    for (size_t j = 0; j < i; ++j) {
      if (memcmp(sumpDeviceMacs[i], sumpDeviceMacs[j], MAC_LENGTH) == 0) {
        showError("Duplicate sump MAC", ESP_FAIL);
        return;
      }
    }
  }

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

  static bool rangesDirty = false;
  static uint64_t lastRangeSave = 0;
  bool plotChanged = false;
  bool ageChanged = false;
  bool environmentChanged = false;
  ReceivedMessage message;
  for (size_t i = 0; i < MESSAGE_QUEUE_SIZE &&
                     xQueueReceive(messageQueue, &message, 0) == pdTRUE; ++i) {
    SumpPacket packet;
    const ParseResult result = parseSumpMessage(message.data, message.length, sumpDeviceMacs, packet);
    if (result == ParseResult::Ignored) continue;
    if (result == ParseResult::Invalid) {
      Serial.println("Invalid Sump message");
      continue;
    }
    Serial.printf("%llu ms: ", static_cast<unsigned long long>(message.receivedAt));
    size_t length = message.length;
    if (length > 0 && message.data[length - 1] == 0) --length;
    Serial.write(message.data, length);
    if (length == 0 || message.data[length - 1] != '\n') Serial.println();

    const SumpReading &reading = packet.reading;
    if (recentMessages.isDuplicate(reading.device, packet.messageNumber)) continue;
    logPacket(message, reading);
    plotChanged |= monitor.advance(message.receivedAt);
    if (monitor.update(reading, message.receivedAt)) {
      plotChanged = true;
      rangesDirty = true;
    }
    ageChanged = true;
    environmentChanged = true;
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
  if (rangesDirty && now - lastRangeSave >= RANGE_SAVE_INTERVAL_MS) {
    saveRanges();
    rangesDirty = false;
    lastRangeSave = now;
  }
  static uint64_t lastAgeUpdate = 0;
  if (plotChanged) drawPlot();
  if (environmentChanged) drawEnvironment();
  if (ageChanged || now - lastAgeUpdate >= 500) {
    drawAges(now);
    lastAgeUpdate = now;
  }
  delay(uxQueueMessagesWaiting(messageQueue) == 0 ? 10 : 1);
}
