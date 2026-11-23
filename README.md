# ESP-NOW sump monitor

The 1.9-inch display shows a rolling five-minute history for up to four sump
devices. It accepts unencrypted ESP-NOW messages on the configured channel:

```text
Sump 1, 8, 0.1
```

The fields are device number (1 through 4), water level, and motor current.
Whitespace around the numbers and commas is allowed. Messages must start with
`Sump` and contain all three fields; unrelated packets are ignored and
malformed Sump messages are reported on serial. A trailing NUL or line ending
is accepted. Valid messages are also printed to the serial monitor at 115200
baud.

The white graph has a vertical range of 0 to 100, without units. Readings
outside that range are clipped at the graph edge. Set `PLOT_DURATION_SECONDS`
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

## Radio and hardware

The receiver uses Wi-Fi station mode on channel 1. All senders must use the
same channel; change `ESPNOW_CHANNEL` in `src/main.cpp` if needed. No peer
needs to be added to receive unencrypted broadcasts. Encrypted senders require
peer configuration, which this monitor does not provide.

Packets are buffered in a 64-message queue. Queue overflow is reported on
serial; broadcasts and sustained traffic exceeding processing capacity cannot
guarantee delivery. Only the configured plot history is kept, and it is
cleared on restart.

The display uses the existing 170 x 320 panel configuration, landscape
orientation, and pins (CS 15, DC 2, reset 4, backlight 32, SPI MOSI 23 and
SCK 18).

Build and upload using `pio run -e esp32dev` and
`pio run -e esp32dev -t upload`. The standalone C++ tests in
`test/sump_monitor_test.cpp` can be compiled and run with a host C++ compiler.
