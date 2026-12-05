#!/usr/bin/env python3
import os
import subprocess
import threading
from datetime import datetime
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf, GLib, Gtk


WIDTH = 1000
HEIGHT = 750
FRAME_SIZE = WIDTH * HEIGHT * 3


class CameraWindow(Gtk.Window):
    def __init__(self):
        super().__init__(title="相机")
        self.set_default_size(520, 460)
        self.connect("destroy", self.close)

        self.process = None
        self.frame = None
        self.displayed = None
        self.preview_size = None
        self.failure = None
        self.closing = False

        layout = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        layout.set_border_width(12)
        self.add(layout)

        self.preview = Gtk.Image()
        self.preview.set_halign(Gtk.Align.CENTER)
        self.preview.set_valign(Gtk.Align.CENTER)
        preview_container = Gtk.ScrolledWindow()
        preview_container.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.NEVER)
        preview_container.add(self.preview)
        layout.pack_start(preview_container, True, True, 0)
        self.preview_container = preview_container

        toolbar = Gtk.Box(spacing=12)
        self.status = Gtk.Label(label="正在打开后置相机…", xalign=0)
        self.status.set_line_wrap(True)
        toolbar.pack_start(self.status, True, True, 0)
        self.shutter = Gtk.Button(label="拍照")
        self.shutter.set_sensitive(False)
        self.shutter.connect("clicked", self.take_photo)
        toolbar.pack_end(self.shutter, False, False, 0)
        layout.pack_end(toolbar, False, False, 0)

        self.show_all()
        try:
            self.process = subprocess.Popen(
                [
                    "ffmpeg", "-nostdin", "-loglevel", "error", "-f", "v4l2",
                    "-input_format", "yuyv422", "-video_size", f"{WIDTH}x{HEIGHT}",
                    "-i", "/dev/camellia-rear-camera", "-pix_fmt", "rgb24",
                    "-f", "rawvideo", "pipe:1",
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
            )
        except OSError as exc:
            self.status.set_text(f"无法启动相机：{exc}")
            return
        threading.Thread(target=self.read_frames, daemon=True).start()
        GLib.timeout_add(40, self.update_preview)

    def read_frames(self):
        with self.process.stdout as frames:
            while not self.closing:
                frame = frames.read(FRAME_SIZE)
                if len(frame) != FRAME_SIZE:
                    break
                self.frame = frame
        self.process.wait()
        if not self.closing:
            self.failure = "相机连接已中断。请关闭窗口后重新打开。"

    def update_preview(self):
        if self.closing:
            return GLib.SOURCE_REMOVE
        if self.failure:
            self.status.set_text(self.failure)
            self.shutter.set_sensitive(False)
            return GLib.SOURCE_REMOVE

        frame = self.frame
        if frame is None:
            return GLib.SOURCE_CONTINUE
        width = self.preview_container.get_allocated_width()
        height = self.preview_container.get_allocated_height()
        scale = min(width / WIDTH, height / HEIGHT)
        size = (max(1, int(WIDTH * scale)), max(1, int(HEIGHT * scale)))
        if frame is self.displayed and size == self.preview_size:
            return GLib.SOURCE_CONTINUE

        pixbuf = self.make_pixbuf(frame).scale_simple(*size, GdkPixbuf.InterpType.BILINEAR)
        self.preview.set_from_pixbuf(pixbuf)
        self.displayed = frame
        self.preview_size = size
        if not self.shutter.get_sensitive():
            self.status.set_text("后置相机")
            self.shutter.set_sensitive(True)
        return GLib.SOURCE_CONTINUE

    @staticmethod
    def make_pixbuf(frame):
        return GdkPixbuf.Pixbuf.new_from_bytes(
            GLib.Bytes.new(frame), GdkPixbuf.Colorspace.RGB, False, 8, WIDTH, HEIGHT, WIDTH * 3
        )

    def take_photo(self, _button):
        if self.displayed is None:
            return
        pictures = GLib.get_user_special_dir(GLib.UserDirectory.DIRECTORY_PICTURES)
        pictures = Path(pictures) if pictures else Path.home()
        if pictures == Path.home():
            pictures = pictures / "Pictures"
        directory = pictures / "Camera"
        filename = datetime.now().strftime("IMG_%Y%m%d_%H%M%S_%f.jpg")
        try:
            directory.mkdir(parents=True, exist_ok=True)
            self.make_pixbuf(self.displayed).savev(
                os.fspath(directory / filename), "jpeg", ["quality"], ["92"]
            )
        except (OSError, GLib.Error) as exc:
            self.status.set_text(f"保存失败：{exc}")
            return
        self.status.set_text(f"已保存 {filename}")

    def close(self, _window):
        self.closing = True
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        Gtk.main_quit()


if __name__ == "__main__":
    window = CameraWindow()
    Gtk.main()
