#!/usr/bin/python3

import json
import logging
import time
from pathlib import Path

import dbus


SENSOR = "net.hadess.SensorProxy"
DISPLAY = "org.deepin.dde.Display1"
DISPLAY_PATH = "/org/deepin/dde/Display1"
MONITOR = DISPLAY + ".Monitor"
PROPERTIES = "org.freedesktop.DBus.Properties"
ROTATIONS = {"normal": 1, "left-up": 2, "bottom-up": 4, "right-up": 8}
SETTINGS = Path.home() / ".config/camellia/display-features.json"
DPMS_STATE = Path("/sys/class/drm/card0-DSI-1/dpms")


def feature_enabled(name):
    try:
        with SETTINGS.open(encoding="utf-8") as settings_file:
            return bool(json.load(settings_file).get(name, True))
    except (OSError, ValueError):
        return True


def rotate(session, rotation):
    display = session.get_object(DISPLAY, DISPLAY_PATH, introspect=False)
    paths = display.Get(DISPLAY, "Monitors", dbus_interface=PROPERTIES, timeout=3)
    for path in paths:
        monitor = session.get_object(DISPLAY, path, introspect=False)
        properties = monitor.GetAll(MONITOR, dbus_interface=PROPERTIES, timeout=3)
        if not properties["Name"].startswith("DSI-") or not properties["Enabled"]:
            continue
        if rotation not in properties["Rotations"]:
            raise RuntimeError(f"Display does not support rotation {rotation}")
        if properties["Rotation"] != rotation:
            monitor.SetRotation(dbus.UInt16(rotation), dbus_interface=MONITOR, timeout=3)
            display.ApplyChanges(dbus_interface=DISPLAY, timeout=5)
            logging.info("Set %s rotation to %s", properties["Name"], rotation)
        return
    raise RuntimeError("Deepin has no active DSI display")


def main():
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    system = dbus.SystemBus()
    session = dbus.SessionBus()
    sensor = system.get_object(SENSOR, "/net/hadess/SensorProxy", introspect=False)
    sensor.ClaimAccelerometer(dbus_interface=SENSOR, timeout=5)

    previous = None
    applied = None
    last_error = None
    while True:
        if not feature_enabled("auto_rotation") or (
            DPMS_STATE.exists() and DPMS_STATE.read_text().strip() != "On"
        ):
            previous = None
            time.sleep(0.5)
            continue

        orientation = str(sensor.Get(SENSOR, "AccelerometerOrientation",
                                     dbus_interface=PROPERTIES, timeout=3))
        rotation = ROTATIONS.get(orientation)
        # Wait for two consecutive readings before rotating the desktop.
        if rotation is not None and rotation == previous and rotation != applied:
            try:
                rotate(session, rotation)
            except (dbus.DBusException, RuntimeError) as error:
                if str(error) != last_error:
                    logging.warning("Rotation will retry: %s", error)
                    last_error = str(error)
            else:
                applied = rotation
                last_error = None
        previous = rotation
        time.sleep(0.5)


if __name__ == "__main__":
    main()
