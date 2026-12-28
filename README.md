# Desk-Smart-Clock
DeskDisplay ESP8266 / ESP 32 Dev kit

<img width="1280" height="960" alt="photo_2026-12-28_16-44-15" src="https://github.com/user-attachments/assets/c1ad32a0-e974-4184-8823-416d8d236ed0" />

A small Wi-Fi desk dashboard for a LOLIN NodeMCU V3 (ESP8266), 128×160 ST7735 TFT, and TTP223B touch sensor. The display is rotated to landscape (160×128) and uses a dark blue background with cyan and magenta accents.

## Features

- Clock synced over Wi-Fi/NTP
- PC monitor with CPU and memory use, active-window title, and CPU history graph
- Animated pixel pet
- Phone dashboard for screen selection, pet actions, message ticker, and text/image/GIF/video frame streaming
- Conditional **Now Playing** screen when the PC helper reports active Windows media playback
- Boot title credit: “by MrSG501”

The small TFT is not a normal video display. The phone browser scales image/video/GIF frames to 160×128 RGB565 and streams them while that dashboard page stays open. The ESP8266 does not store full videos. Some music apps do not publish a Windows media session, so their track details will not be available.

## Hardware and wiring

| Display/sensor pin | NodeMCU V3 | Details |
|---|---|---|
| TFT LED | 3V3 | Backlight always on |
| TFT SCK | D5 / GPIO14 | SPI clock |
| TFT SDA | D7 / GPIO13 | SPI MOSI/data |
| TFT A0 | D2 / GPIO4 | Data/command |
| TFT RESET | D3 / GPIO0 | Reset |
| TFT CS | D0 / GPIO16 | Chip select |
| TFT GND | GND | Shared ground |
| TFT VCC | 3V3 | Only use 5V if the module specifically supports 5V at VCC |
| TTP223B OUT/SIG | D1 / GPIO5 | Touch input |
| TTP223B VCC | 3V3 | Active-high mode expected |
| TTP223B GND | GND | Shared ground |

Keep ESP8266 GPIO signals at 3.3V. Never connect 5V to a GPIO.

## Firmware setup

1. Install Arduino IDE and select **NodeMCU 1.0 (ESP-12E Module)**.
2. Install **Adafruit GFX Library** and **Adafruit ST7735 and ST7789 Library** through Library Manager.
3. Put your 2.4 GHz Wi-Fi name and password in DeskDisplay.ino file (Line 36 & 37).
4. Open `DeskDisplay.ino` and upload it to the NodeMCU.
5. Keep only one `.ino` sketch in the Arduino sketch folder to avoid duplicate `setup()` and global definitions.
6. Open the TFT page shown in the clock footer from a phone on the same Wi-Fi. The fallback access point is available if Wi-Fi cannot connect.


## PC helper

Use Python 3.12 or newer on Windows. Install its packages and run it with the ESP's address:

```powershell
py -3.12 -m pip install psutil winrt-Windows.Media.Control
py -3.12 .\pc_helper_music.py 10.100.89.7
```
Use IP address shown on display




<img width="1280" height="960" alt="photo_2026-12-28_16-44-11" src="https://github.com/user-attachments/assets/e57364e4-89b8-4751-8a2c-a97597c95377" />

<img width="1280" height="960" alt="photo_2026-12-28_16-44-05" src="https://github.com/user-attachments/assets/a483576e-2aba-43d8-9ed5-ad60c3a3c593" />

