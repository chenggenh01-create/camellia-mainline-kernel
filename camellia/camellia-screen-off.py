#!/usr/bin/python3

import ctypes
import json
import logging
import subprocess
import time
from pathlib import Path

import dbus

SETTINGS = Path.home() / ".config/camellia/display-features.json"
SAVED_DELAYS = SETTINGS.with_name("saved-screen-off-delays.json")
DPMS_STATE = Path("/sys/class/drm/card0-DSI-1/dpms")
POWER = "org.deepin.dde.Power1"
POWER_PATH = "/org/deepin/dde/Power1"
SESSION = "org.deepin.dde.SessionManager1"
SESSION_PATH = "/org/deepin/dde/SessionManager1"
PROPERTIES = "org.freedesktop.DBus.Properties"
IDLE_SCREEN_OFF_SECONDS = 60
LOCK_SCREEN_OFF_SECONDS = 1.5
MANUAL_LOCK_IDLE_MS = 5000
DELAY_PROPERTIES = ("BatteryScreenBlackDelay", "LinePowerScreenBlackDelay")


def feature_enabled(name):
    try:
        with SETTINGS.open(encoding="utf-8") as settings_file:
            return bool(json.load(settings_file).get(name, True))
    except (OSError, ValueError):
        return True


def disable_native_screen_off(bus):
    delays = bus.call_blocking(POWER, POWER_PATH, PROPERTIES, "GetAll", "s", (POWER,), timeout=1)
    active_delays = {name: int(delays[name]) for name in DELAY_PROPERTIES if delays.get(name, 0) > 0}
    if not active_delays:
        return

    try:
        saved = json.loads(SAVED_DELAYS.read_text())
    except (FileNotFoundError, ValueError):
        saved = {}

    SETTINGS.parent.mkdir(parents=True, exist_ok=True)
    saved.update(active_delays)
    temporary = SAVED_DELAYS.with_suffix(".tmp")
    temporary.write_text(json.dumps(saved))
    temporary.replace(SAVED_DELAYS)
    for name in active_delays:
        bus.call_blocking(
            POWER, POWER_PATH, PROPERTIES, "Set", "ssv", (POWER, name, dbus.Int32(0)), timeout=1
        )


class XScreenSaverInfo(ctypes.Structure):
    _fields_ = [
        ("window", ctypes.c_ulong),
        ("state", ctypes.c_int),
        ("kind", ctypes.c_int),
        ("til_or_since", ctypes.c_ulong),
        ("idle", ctypes.c_ulong),
        ("event_mask", ctypes.c_ulong),
    ]


def open_idle_monitor():
    x11 = ctypes.CDLL("libX11.so.6")
    xss = ctypes.CDLL("libXss.so.1")
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XDefaultScreen.argtypes = [ctypes.c_void_p]
    x11.XDefaultScreen.restype = ctypes.c_int
    x11.XRootWindow.argtypes = [ctypes.c_void_p, ctypes.c_int]
    x11.XRootWindow.restype = ctypes.c_ulong
    xss.XScreenSaverAllocInfo.restype = ctypes.POINTER(XScreenSaverInfo)
    xss.XScreenSaverQueryInfo.argtypes = [
        ctypes.c_void_p,
        ctypes.c_ulong,
        ctypes.POINTER(XScreenSaverInfo),
    ]
    xss.XScreenSaverQueryInfo.restype = ctypes.c_int

    display = x11.XOpenDisplay(None)
    if not display:
        raise RuntimeError("cannot connect to the X display")
    root = x11.XRootWindow(display, x11.XDefaultScreen(display))
    info = xss.XScreenSaverAllocInfo()
    if not info:
        raise RuntimeError("cannot allocate X11 idle monitor")
    return x11, xss, display, root, info


def main():
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    x11, xss, display, root, info = open_idle_monitor()
    bus = dbus.SessionBus()
    was_locked = False
    lock_deadline = None
    enabled_since = None
    next_native_sync = 0

    while True:
        enabled = feature_enabled("auto_screen_off")
        now = time.monotonic()
        if enabled and enabled_since is None:
            enabled_since = now
        elif not enabled:
            enabled_since = None

        if not xss.XScreenSaverQueryInfo(display, root, info):
            logging.warning("cannot read X11 idle time")
            time.sleep(2)
            continue

        idle_ms = int(info.contents.idle)
        if (
            enabled_since is not None
            and now - enabled_since >= IDLE_SCREEN_OFF_SECONDS
            and idle_ms >= IDLE_SCREEN_OFF_SECONDS * 1000
            and DPMS_STATE.read_text().strip() == "On"
        ):
            subprocess.run(("/usr/bin/xset", "dpms", "force", "off"), check=True)
            logging.info("Screen off after %d seconds of idle", IDLE_SCREEN_OFF_SECONDS)

        try:
            locked = bool(bus.call_blocking(
                SESSION, SESSION_PATH, PROPERTIES, "Get", "ss", (SESSION, "Locked"), timeout=1
            ))
        except dbus.DBusException:
            pass
        else:
            now = time.monotonic()
            if locked and not was_locked and idle_ms < MANUAL_LOCK_IDLE_MS:
                lock_deadline = now + LOCK_SCREEN_OFF_SECONDS
            was_locked = locked
            if not locked:
                lock_deadline = None
            if lock_deadline is not None and now >= lock_deadline:
                if DPMS_STATE.read_text().strip() == "On":
                    subprocess.run(("/usr/bin/xset", "dpms", "force", "off"), check=True)
                    logging.info("Screen off after locking")
                lock_deadline = None

        if time.monotonic() >= next_native_sync and lock_deadline is None:
            # X11 owns idle blanking in both switch states.
            try:
                disable_native_screen_off(bus)
            except dbus.DBusException as error:
                logging.warning("Could not disable Deepin's idle screen-off timer: %s", error)
            next_native_sync = time.monotonic() + 10
        time.sleep(0.5)


if __name__ == "__main__":
    main()
