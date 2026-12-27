# HA WS2812 Strip Light

ESP32-C6 (PCB rev 2) / ESP32-C3 (PCB rev 1) firmware for a tunable-white LED strip (warm/cold white) that shows up in
Home Assistant through MQTT discovery.

## Features

- Home Assistant light with brightness and colour temperature (1600–5000 K), smooth fades
- On/off transitions: middle-out, center-out, wipe, dissolve, fluorescent tube (TL) blink-on, fade, instant
- Configuration entities in Home Assistant: on/off transition and LED count
- Diagnostic sensors: IP address, firmware, WiFi signal, uptime, last reset reason
- Availability with MQTT last will, automatic re-announce when Home Assistant or the broker restarts
- Web page for settings, firmware update (OTA) and a live log

## Setup

1. Copy `main/secret.h.example` to `main/secret.h` and fill in your WiFi credentials.
2. Build and flash with ESP-IDF 5.1 (`idf.py build flash`). The project is set up for PCB rev 2
   (ESP32-C6); for the rev 1 board run `idf.py set-target esp32c3` first. Pins per board are in
   `main/board.h`.
3. Open the device's web page and set the MQTT broker, device name and LED count.

## OTA from VS Code

`tools/ota.py` uploads the built firmware over WiFi and then shows the device log:

```
python tools/ota.py <device-ip>                # flash + monitor
python tools/ota.py <device-ip> --monitor-only # only the log
```

Set `ota.host` in `.vscode/settings.json` to use the VS Code tasks
(**Ctrl+Shift+B**: build, flash over WiFi and monitor).
