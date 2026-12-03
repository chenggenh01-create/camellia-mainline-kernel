#!/usr/bin/python3

import json
import os
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
from gi.repository import Gio, Gtk


SETTINGS = Path.home() / ".config/camellia/display-features.json"
DEFAULTS = {"auto_rotation": True, "auto_screen_off": True}
LABELS = {
    "auto_rotation": "自动旋转",
    "auto_screen_off": "空闲 1 分钟后自动熄屏",
}


def read_settings():
    try:
        with SETTINGS.open(encoding="utf-8") as settings_file:
            stored = json.load(settings_file)
    except (OSError, ValueError):
        stored = {}
    return {name: bool(stored.get(name, True)) for name in DEFAULTS}


def write_settings(settings):
    SETTINGS.parent.mkdir(parents=True, exist_ok=True)
    temporary = SETTINGS.with_suffix(".tmp")
    with temporary.open("w", encoding="utf-8") as settings_file:
        json.dump(settings, settings_file, ensure_ascii=False)
        settings_file.write("\n")
    os.replace(temporary, SETTINGS)


def update_setting(settings, name, enabled):
    settings[name] = enabled
    write_settings(settings)


def main():
    settings = read_settings()
    app = Gtk.Application(
        application_id="org.camellia.DisplayControls",
        flags=Gio.ApplicationFlags.FLAGS_NONE,
    )
    window_state = {}

    def activate(application):
        if "window" in window_state:
            window_state["window"].present()
            return

        window = Gtk.ApplicationWindow(application=application, title="显示控制")
        window.set_default_size(300, 118)
        window.set_resizable(False)
        window.set_position(Gtk.WindowPosition.CENTER)
        window.set_border_width(14)
        window.connect("delete-event", lambda widget, event: (widget.hide(), True)[1])
        rows = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)

        for name, label in LABELS.items():
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=16)
            text = Gtk.Label(label=label, xalign=0)
            text.set_hexpand(True)
            toggle = Gtk.Switch()
            toggle.set_active(settings[name])
            toggle.set_tooltip_text(label)
            toggle.connect(
                "notify::active",
                lambda widget, property_spec, setting_name=name: update_setting(
                    settings, setting_name, widget.get_active()
                ),
            )
            row.pack_start(text, True, True, 0)
            row.pack_end(toggle, False, False, 0)
            rows.pack_start(row, False, False, 0)

        window.add(rows)
        icon = Gtk.StatusIcon.new_from_icon_name("preferences-system")
        icon.set_tooltip_text("显示控制")
        icon.set_visible(True)
        icon.connect("activate", lambda status_icon: window.present())
        icon.connect("popup-menu", lambda status_icon, button, activate_time: window.present())
        window_state["icon"] = icon
        window_state["window"] = window
        window.show_all()

    app.connect("activate", activate)
    app.run([])


if __name__ == "__main__":
    main()
