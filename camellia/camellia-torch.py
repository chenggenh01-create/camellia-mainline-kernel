#!/usr/bin/python3
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
from gi.repository import Gtk


class Torch(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="org.camellia.Torch")
        self.leds = [
            Path(f"/sys/class/leds/white:torch-{channel}")
            for channel in (1, 2)
        ]

    def do_activate(self):
        window = self.get_active_window()
        if window is None:
            window = Gtk.ApplicationWindow(application=self, title="手电筒")
            window.set_default_size(250, 135)
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
            box.set_border_width(16)
            window.add(box)
            self.status = Gtk.Label()
            box.pack_start(self.status, False, False, 0)
            self.button = Gtk.Button()
            self.button.set_size_request(-1, 52)
            self.button.connect("clicked", self.toggle)
            box.pack_start(self.button, True, True, 0)
        self.refresh()
        window.show_all()
        window.present()

    def is_on(self):
        return any(int((led / "brightness").read_text()) for led in self.leds)

    def refresh(self):
        try:
            enabled = self.is_on()
        except OSError:
            self.status.set_text("未检测到手电筒")
            self.button.set_label("开启手电筒")
            self.button.set_sensitive(False)
            return
        self.status.set_text("已开启" if enabled else "已关闭")
        self.button.set_label("关闭手电筒" if enabled else "开启手电筒")
        self.button.set_sensitive(True)

    def toggle(self, _button):
        try:
            enabled = self.is_on()
            for led in self.leds:
                value = "0\n" if enabled else (led / "max_brightness").read_text()
                (led / "brightness").write_text(value)
        except OSError:
            for led in self.leds:
                try:
                    (led / "brightness").write_text("0\n")
                except OSError:
                    pass
            self.refresh()
            self.status.set_text("无法切换手电筒")
            return
        self.refresh()


if __name__ == "__main__":
    Torch().run()
