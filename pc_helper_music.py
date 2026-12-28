#!/usr/bin/env python3
"""
DeskDisplay PC helper
Sends CPU, RAM, active window, music, volume, brightness, and Windows notifications
to the ESP8266 DeskDisplay.

Run:  python pc_helper.py
"""

import time
import threading
import requests
import psutil
import pygetwindow as gw

from ctypes import cast, POINTER
from comtypes import CLSCTX_ALL
from pycaw.pycaw import AudioUtilities, IAudioEndpointVolume
import screen_brightness_control as sbc

# ============== CONFIG ==============
ESP_IP     = "deskdisplay.local"     # or "192.168.x.x" — the IP shown on the clock screen
ESP_PORT   = 80
POST_URL   = f"http://{ESP_IP}:{ESP_PORT}/pc"
NOTIFY_URL = f"http://{ESP_IP}:{ESP_PORT}/notify"
# ====================================


# ---------- volume ----------
def get_volume():
    try:
        devices = AudioUtilities.GetSpeakers()
        interface = devices.Activate(IAudioEndpointVolume._iid_, CLSCTX_ALL, None)
        volume = cast(interface, POINTER(IAudioEndpointVolume))
        return int(round(volume.GetMasterVolumeLevelScalar() * 100))
    except Exception:
        return -1


# ---------- brightness ----------
def get_brightness():
    try:
        b = sbc.get_brightness()
        if isinstance(b, list):
            return int(b[0])
        return int(b)
    except Exception:
        return -1


# ---------- active window ----------
def get_active_window():
    try:
        w = gw.getActiveWindow()
        return w.title if w else ""
    except Exception:
        return ""


# ---------- music (placeholder) ----------
# Replace this with your own music scraper if you have one.
# Return: (track, artist, app, playing, pos, dur)
def get_music():
    return ("", "", "", False, 0, 0)


# ---------- Windows toast notifications ----------
def start_toast_listener():
    try:
        from wintoastlistener import ToastListener

        def on_toast(event_data, resources):
            try:
                title = event_data.get("title", "") or ""
                body  = event_data.get("body", "") or ""
                text  = (title + " - " + body).strip(" -")
                if text:
                    requests.post(NOTIFY_URL, data={"t": text[:70]}, timeout=2)
            except Exception:
                pass

        def listen():
            try:
                ToastListener(callback=on_toast).listen()
            except Exception as e:
                print("Toast listener stopped:", e)

        threading.Thread(target=listen, daemon=True).start()
        print("Notification listener started.")
    except Exception as e:
        print("Could not start notification listener:", e)


# ---------- main loop ----------
def main():
    print("DeskDisplay helper starting...")
    start_toast_listener()

    last_vol    = -1
    last_bright = -1

    while True:
        try:
            cpu  = psutil.cpu_percent(interval=None)
            ram  = psutil.virtual_memory().percent
            win  = get_active_window()
            track, artist, app, playing, pos, dur = get_music()
            vol    = get_volume()
            bright = get_brightness()

            payload = {
                "cpu":     round(cpu, 1),
                "ram":     round(ram, 1),
                "win":     win[:71],
                "track":   track[:63],
                "artist":  artist[:47],
                "app":     app[:31],
                "playing": "1" if playing else "0",
                "pos":     round(pos, 1),
                "dur":     round(dur, 1),
                "vol":     vol if vol >= 0 else 0,
                "bright":  bright if bright >= 0 else 0,
            }

            try:
                requests.post(POST_URL, data=payload, timeout=2)
            except Exception:
                pass

            # Volume change → popup on display
            if vol >= 0 and abs(vol - last_vol) >= 2:
                last_vol = vol
                try:
                    requests.post(NOTIFY_URL,
                                  data={"t": f"Vol {vol}%"}, timeout=2)
                except Exception:
                    pass

            # Brightness change → popup on display
            if bright >= 0 and abs(bright - last_bright) >= 2:
                last_bright = bright
                try:
                    requests.post(NOTIFY_URL,
                                  data={"t": f"Bright {bright}%"}, timeout=2)
                except Exception:
                    pass

        except Exception as e:
            print("Loop error:", e)

        time.sleep(1)


if __name__ == "__main__":
    main()