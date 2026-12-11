# ESP-NOW sump monitor

The 1.9-inch display shows a rolling five-minute history for up to four sump
devices. It accepts unencrypted ESP-NOW messages on the configured channel:

```text
24:6F:28:7A:AE:7C,3,7587347,89,0.7,71.6,55.0
```

The fields are the original sender's MAC address, hop number, decimal message
number, water level, motor current, temperature in degrees Fahrenheit, and
relative humidity percent. The hop number is read unchanged; this device does
not relay or increment it. Configure `SUMP_DEVICE_MACS` near the top of
`src/main.cpp`: the four entries map to Sump 1 through 4 in order. Replace an
entry with a quoted, colon-separated MAC address, for example
`"24:6F:28:7A:AE:7C"`. Uppercase and lowercase letters are accepted. An empty
string (`""`) or `"00:00:00:00:00:00"` disables that device; the receiver
reports missing entries on serial. Invalid or duplicate configured MACs are an
error.

Only packets naming a configured original MAC are processed, regardless of the
repeater's radio MAC. All seven fields are required; the older `Sump` format is
not accepted. Whitespace around fields and a trailing NUL or line ending are
accepted. Malformed packets from configured MACs are reported on serial.
Valid packets, including duplicates, are printed to the serial monitor at
115200 baud, prefixed with their receive time in milliseconds since boot.
The timestamp is captured in the receive callback, before queueing.

For each configured sender, the receiver remembers the 64 most recently
processed message numbers, ignores duplicates in that cache for display and SD
logging, and accepts out-of-order numbers not in it. The cache is cleared when
the display reboots.
A duplicate older than the cache can be processed again. Since sender message
numbers reset on reboot, a new message can also be mistaken for a cached
duplicate until its number has been evicted; a unique sender boot ID would be
needed to avoid that ambiguity. The original MAC in an unencrypted payload is
not authenticated.

The white graph has no units. Water level is the raw value from the sender, and
each device's trace is scaled so that device's lowest and highest level ever
seen fill the full height of the graph (the range only widens, and a flat range
is drawn centered). The ranges are saved in EEPROM, at most once a minute after
they change, and restored at boot as the starting point. Because each device
uses its own scale, traces cannot be compared by height, and the whole graph is
redrawn when a range widens. Set `PLOT_DURATION_SECONDS`
near the top of `src/main.cpp` to a positive whole number of seconds to change
the plot's time span (the default is 300 seconds). The 300 horizontal pixels
divide that duration evenly, with newest data on the right. Each sample uses the
most recent valid reading for each device. A reading is held for at most 30
seconds; after that, its line and motor bar have gaps until another message
arrives. The motor rows below the graph use the same timeline; a colored
pixel appears when current is greater than 0.2, including a brief on reading
between samples. Rows from top to bottom correspond to devices 1 through 4.
At longer durations, brief stale gaps and motor events can fall between
samples; the motor bar preserves an on reading within a sample interval when
the device is still fresh at the sample time.

| Device | Color |
| --- | --- |
| Sump 1 | Dark blue |
| Sump 2 | Light blue |
| Sump 3 | Green |
| Sump 4 | Orange |

The colored counters in the upper-right corner show seconds since each
device's last valid message. `--` means no message has arrived from that
device yet. Counters flash after 30 seconds and show `9999+` for longer
intervals; `--` also flashes if the device has not sent a message within 30
seconds of startup.

The lines beneath the file number show temperature (F), humidity (%), and the
latest message's hop number for Sump 1 through 4 in their device colors. A
device's row is blank if no message with environment data has arrived. Values
remain visible when a device stops reporting; the flashing counter indicates a
stale device. `OVF` indicates a value too large to fit in the display.

## Radio and hardware

The receiver uses Wi-Fi station mode on channel 1. All senders must use the
same channel; change `ESPNOW_CHANNEL` in `src/main.cpp` if needed. No peer
needs to be added to receive unencrypted broadcasts. Encrypted senders require
peer configuration, which this monitor does not provide.

Packets are buffered in a 64-message queue. Queue overflow is reported on
serial; broadcasts and sustained traffic exceeding processing capacity cannot
guarantee delivery. Only the configured plot history is kept, and it is
cleared on restart.

### SD packet logging

Connect a FAT-formatted micro SD card reader to CS GPIO 5, SCK GPIO 14,
MOSI GPIO 13, and MISO GPIO 12, plus appropriate power and ground. It uses
a separate SPI bus from the display. GPIO 5 and GPIO 12 are ESP32 boot
strapping pins: ensure the reader does not force an incompatible level at
reset.

Each boot creates a new file in the card root, from `log00001.csv` through
`log99999.csv`, without overwriting existing logs. Only successfully parsed
messages from configured devices are logged once per cached message number;
unrelated, malformed, and duplicate packets are not. The CSV
columns are `time` (milliseconds since boot), `device` (1 through 4), `depth`,
`current`, `temp` (degrees Fahrenheit), and `humidity` (percent). Numeric
readings retain their original text.

The upper-left corner shows the current file number without leading zeroes,
such as `CSV 1` for `log00001.csv`.
If logging fails, it turns red and shows `!` after the number, or `SD error`
if no file was created.

The log is flushed after every packet. Card initialization, file creation, and
write errors are reported on serial and disable logging until reboot; the
display and receiver continue to operate. Packets lost over the radio or
dropped when the queue is full cannot be logged. Logging latency can also
increase the chance of queue overflow.

The display uses the existing 170 x 320 panel configuration, landscape
orientation, and pins (CS 15, DC 2, reset 4, backlight 32, SPI MOSI 23 and
SCK 18).

Build and upload using `pio run -e esp32dev` and
`pio run -e esp32dev -t upload`. The standalone C++ tests in
`test/sump_monitor_test.cpp` can be compiled and run with a host C++ compiler.
