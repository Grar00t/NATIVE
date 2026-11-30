#!/usr/bin/env python3
"""Exercise the freestanding desktop through QEMU's real PS/2 input path."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import select
import shlex
import subprocess
import sys
import tempfile
import time


class CheckFailure(RuntimeError):
    pass


# name: x, y, width, height, first 16 hex digits of the SHA-256 of the RGB bytes.
# Recorded from frames reviewed by eye. A deliberate theme change must update the
# value and the review.
THEME_RECTANGLES = {
    "moon": (760, 70, 130, 120, "5bd938f27298b9e6"),
    "dunes": (200, 540, 360, 140, "b1bf791abe1cec31"),
    "launcher-button": (704, 720, 116, 40, "c532422142f2d5b4"),
    "memory-button": (832, 720, 176, 40, "4d34c54f606ece96"),
    "title-bar": (280, 200, 560, 44, "891897d1e2240bcf"),
    "close-button": (796, 208, 32, 28, "91eed094308180a1"),
    "dialog-button": (714, 482, 102, 34, "14d43ce2f0f44e3a"),
    "launcher-menu": (560, 532, 260, 172, "d33650ed0fc95946"),
    "launcher-glass": (560, 532, 260, 172, "0e91dcb0c6aa2f40"),
    # Arabic text as the guest lays it out.
    "heading": (880, 24, 112, 56, "d47002392d699591"),
    "hint": (400, 332, 224, 28, "60b98537a45d1094"),
    "mixed-line": (580, 434, 236, 22, "b8879d4362fa69a5"),
}


class QMPPipes:
    """Bounded pipe transport for environments that prohibit local sockets."""

    def __init__(self, process):
        self.reader = process.stdout
        self.writer = process.stdin
        self.timeout = 4

    def settimeout(self, timeout):
        self.timeout = timeout

    def recv(self, count):
        readable, _, _ = select.select([self.reader], [], [], self.timeout)
        if not readable:
            raise TimeoutError("QMP pipe timed out")
        return os.read(self.reader.fileno(), count)

    def sendall(self, data):
        deadline = time.monotonic() + self.timeout
        while data:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("QMP pipe write timed out")
            _, writable, _ = select.select([], [self.writer], [], remaining)
            if not writable:
                raise TimeoutError("QMP pipe write timed out")
            count = os.write(self.writer.fileno(), data)
            data = data[count:]

    def close(self):
        self.writer.close()
        self.reader.close()


class Frame:
    def __init__(self, path):
        data = path.read_bytes()
        offset = 0
        tokens = []
        for _ in range(4):
            while offset < len(data):
                if data[offset] in b" \t\r\n":
                    offset += 1
                elif data[offset] == ord("#"):
                    end = data.find(b"\n", offset)
                    if end < 0:
                        raise CheckFailure("unterminated PPM header comment")
                    offset = end + 1
                else:
                    break
            start = offset
            while offset < len(data) and data[offset] not in b" \t\r\n":
                offset += 1
            tokens.append(data[start:offset])
        if tokens != [b"P6", b"1024", b"768", b"255"]:
            raise CheckFailure("unexpected PPM header: %r" % tokens)
        # Consume the header delimiter, never strip bytes from the pixel raster.
        if offset >= len(data) or data[offset] not in b" \t\r\n":
            raise CheckFailure("missing PPM raster delimiter")
        if data[offset:offset + 2] == b"\r\n":
            offset += 2
        else:
            offset += 1
        self.pixels = data[offset:]
        if len(self.pixels) != 1024 * 768 * 3:
            raise CheckFailure("wrong PPM raster size: %d" % len(self.pixels))

    def pixel(self, x, y):
        start = 3 * (y * 1024 + x)
        return tuple(self.pixels[start:start + 3])

    def region(self, x, y, width, height):
        return b"".join(
            self.pixels[3 * (row * 1024 + x):3 * (row * 1024 + x + width)]
            for row in range(y, y + height)
        )


class QMP:
    def __init__(self, transport):
        self.transport = transport
        self.buffer = b""
        self.next_id = 0
        greeting = self.read(time.monotonic() + 3)
        if "QMP" not in greeting:
            raise CheckFailure("QMP greeting missing")
        self.command("qmp_capabilities")

    def read(self, deadline):
        while True:
            if b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                if line.strip():
                    try:
                        return json.loads(line)
                    except (UnicodeError, ValueError) as error:
                        raise CheckFailure("invalid QMP JSON: %s" % error) from error
                continue
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise CheckFailure("QMP response timed out")
            self.transport.settimeout(remaining)
            try:
                chunk = self.transport.recv(65536)
            except TimeoutError as error:
                raise CheckFailure("QMP response timed out") from error
            if not chunk:
                raise CheckFailure("QMP connection closed")
            self.buffer += chunk
            if len(self.buffer) > 1048576:
                raise CheckFailure("QMP response exceeds 1 MiB")

    def command(self, name, arguments=None):
        self.next_id += 1
        request = {"execute": name, "id": self.next_id}
        if arguments is not None:
            request["arguments"] = arguments
        deadline = time.monotonic() + 4
        self.transport.settimeout(4)
        self.transport.sendall(json.dumps(request).encode("ascii") + b"\n")
        while True:
            reply = self.read(deadline)
            if reply.get("id") != self.next_id:
                continue
            if "error" in reply:
                raise CheckFailure("QMP %s: %s" % (name, reply["error"]))
            if "return" not in reply:
                raise CheckFailure("QMP %s returned no result" % name)
            return reply["return"]


class DesktopCheck:
    def __init__(self, image, artifacts):
        self.artifacts = artifacts
        self.artifacts.mkdir(parents=True, exist_ok=True)
        self.debug_path = artifacts / "qemu-debug.log"
        self.stderr_path = artifacts / "qemu-process.log"
        self.process = None
        self.output = None
        self.transport = None
        self.qmp = None
        self.pointer_x, self.pointer_y = 512, 384
        self.image = image

    def start(self):
        self.debug_path.write_bytes(b"")
        self.output = self.stderr_path.open("wb")
        qemu = shlex.split(os.environ.get("QEMU", "qemu-system-x86_64"))
        if not qemu:
            raise CheckFailure("QEMU environment variable is empty")
        # QEMU's key/value syntax escapes literal commas by doubling them.
        drive_path = str(self.image).replace(",", ",,")
        self.process = subprocess.Popen(
            qemu + [
                "-machine", "pc,accel=tcg", "-m", "64M", "-vga", "std",
                "-nic", "none", "-snapshot",
                "-drive", "file=%s,format=raw,if=ide,index=0,media=disk" % drive_path,
                "-boot", "c", "-display", "none", "-serial", "none",
                "-monitor", "none", "-no-reboot",
                "-qmp", "stdio",
                "-debugcon", "file:%s" % self.debug_path,
                "-global", "isa-debugcon.iobase=0xe9",
                "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
            ],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.output,
        )
        self.transport = QMPPipes(self.process)
        self.qmp = QMP(self.transport)
        self.wait_marker("HADEED_DESKTOP_READY", timeout=15)

    def log(self):
        return self.debug_path.read_text(encoding="utf-8", errors="replace")

    def healthy(self):
        log = self.log()
        if "DESKTOP_FAIL" in log or "EXC" in log:
            raise CheckFailure("guest reported a failure or exception")
        if self.process is not None and self.process.poll() is not None:
            raise CheckFailure("QEMU exited unexpectedly: %d" % self.process.returncode)
        return log

    def pause(self, seconds):
        time.sleep(seconds)
        self.healthy()

    def wait_marker(self, marker, after=0, timeout=4):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if marker in self.healthy()[after:]:
                return
            time.sleep(0.03)
        raise CheckFailure("guest did not emit %s" % marker)

    def screenshot(self, name):
        self.healthy()
        path = self.artifacts / (name + ".ppm")
        self.qmp.command("screendump", {"filename": str(path)})
        return Frame(path)

    def wait_frame(self, name, predicate, timeout=4):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            frame = self.screenshot(name)
            if predicate(frame):
                return frame
            self.pause(0.06)
        raise CheckFailure("framebuffer assertion timed out: %s" % name)

    def events(self, events):
        self.healthy()
        self.qmp.command("input-send-event", {"events": events})

    def key(self, qcode):
        for down in (True, False):
            self.events([{"type": "key", "data": {
                "down": down, "key": {"type": "qcode", "data": qcode},
            }}])
            self.pause(0.08)

    def button(self, down):
        self.events([{"type": "btn", "data": {
            "down": down, "button": "left",
        }}])
        self.pause(0.08)

    def click(self):
        self.button(True)
        self.button(False)

    def move(self, x, y):
        if not (0 <= x < 1008 and 0 <= y < 746):
            raise CheckFailure("test pointer target is outside cursor-safe bounds")
        while (self.pointer_x, self.pointer_y) != (x, y):
            dx = max(-48, min(48, x - self.pointer_x))
            dy = max(-48, min(48, y - self.pointer_y))
            events = []
            if dx:
                events.append({"type": "rel", "data": {"axis": "x", "value": dx}})
            if dy:
                events.append({"type": "rel", "data": {"axis": "y", "value": dy}})
            self.events(events)
            self.pointer_x += dx
            self.pointer_y += dy
            self.pause(0.06)
        # Observe the rendered pointer before clicking, rather than assuming that
        # QMP delivery means the PS/2 packets have reached the guest main loop.
        self.wait_frame("pointer", lambda frame:
                        frame.pixel(x + 1, y + 10) == (10, 20, 32) and
                        frame.pixel(x + 3, y + 7) == (247, 251, 255))

    @staticmethod
    def window_visible(frame, x=232, y=168):
        return (frame.pixel(x + 18, y + 62) == (236, 242, 249) and
                frame.pixel(x + 8, y + 12) == (46, 100, 173))

    def run(self):
        self.start()
        baseline = self.wait_frame("01-desktop", lambda frame:
                                   frame.pixel(20, 200) == (18, 48, 93) and
                                   frame.pixel(500, 730) == (30, 66, 116))
        print("FRAMEBUFFER_P6_1024X768_RGB=PASS", flush=True)

        before = len(self.log())
        self.key("m")
        self.wait_marker("DESKTOP_WINDOW_OPEN", before)
        self.wait_frame("02-keyboard-open", self.window_visible)
        before = len(self.log())
        self.key("esc")
        self.wait_marker("DESKTOP_WINDOW_CLOSE", before)
        restored = baseline.region(228, 160, 575, 355)
        self.wait_frame("03-keyboard-close", lambda frame:
                        frame.region(228, 160, 575, 355) == restored)
        print("KEYBOARD_M_ESCAPE_AND_RESTORE=PASS", flush=True)

        self.move(920, 740)
        before = len(self.log())
        self.click()
        self.wait_marker("DESKTOP_TASKBAR_CLICK", before)
        self.wait_marker("DESKTOP_WINDOW_OPEN", before)
        self.wait_frame("04-mouse-open", self.window_visible)
        print("PS2_TASKBAR_CLICK=PASS", flush=True)

        self.move(764, 190)
        before = len(self.log())
        self.click()
        self.wait_marker("DESKTOP_CLOSE_CLICK", before)
        self.wait_marker("DESKTOP_WINDOW_CLOSE", before)
        restore_corner = baseline.region(240, 210, 180, 100)
        self.wait_frame("05-mouse-close", lambda frame:
                        frame.region(240, 210, 180, 100) == restore_corner)
        print("PS2_WINDOW_CLOSE_AND_RESTORE=PASS", flush=True)

        self.move(920, 740)
        before = len(self.log())
        self.click()
        self.wait_marker("DESKTOP_WINDOW_OPEN", before)
        self.wait_frame("06-before-drag", self.window_visible)
        self.move(350, 190)
        clock_before = self.screenshot("drag-held").region(24, 735, 144, 16)
        self.button(True)
        # A changed clock proves that the guest ran another input/render cycle
        # while the button stayed down, even when TCG is competing for CPU time.
        self.wait_frame("drag-held", lambda frame:
                        frame.region(24, 735, 144, 16) != clock_before)
        self.move(398, 222)
        self.wait_frame("07-dragged", lambda frame:
                        self.window_visible(frame, 280, 200) and
                        frame.pixel(240, 180) == baseline.pixel(240, 180))
        self.button(False)
        before = len(self.log())
        self.key("esc")
        self.wait_marker("DESKTOP_WINDOW_CLOSE", before)
        restore_center = baseline.region(500, 220, 150, 80)
        self.wait_frame("08-final-desktop", lambda frame:
                        frame.region(500, 220, 150, 80) == restore_center)
        print("PS2_WINDOW_DRAG_AND_RESTORE=PASS", flush=True)
        self.theme(baseline)
        self.healthy()
        print("HADEED_DESKTOP_CHECK=PASS", flush=True)

    def fixed_rectangle(self, frame, name):
        x, y, width, height, expected = THEME_RECTANGLES[name]
        actual = hashlib.sha256(frame.region(x, y, width, height)).hexdigest()[:16]
        if actual != expected:
            raise CheckFailure("theme rectangle %s at %d,%d %dx%d is %s, expected %s"
                               % (name, x, y, width, height, actual, expected))

    def click_until(self, marker):
        before = len(self.log())
        self.click()
        self.wait_marker(marker, before)

    def theme(self, baseline):
        """Pixel checks of the theme. The pointer is parked outside every
        sampled rectangle."""
        self.move(60, 480)
        desktop = self.wait_frame("09-theme-desktop", lambda frame:
                                  frame.pixel(398 + 3, 222 + 7) != (247, 251, 255))
        for name in ("moon", "dunes", "launcher-button", "memory-button", "heading", "hint"):
            self.fixed_rectangle(desktop, name)
        print("THEME_WALLPAPER_AND_TASKBAR=PASS", flush=True)

        before = len(self.log())
        self.key("m")
        self.wait_marker("DESKTOP_WINDOW_OPEN", before)
        # The window returns to where the drag left it.
        window = self.wait_frame("10-theme-window", lambda frame:
                                 self.window_visible(frame, 280, 200))
        for name in ("title-bar", "close-button", "dialog-button", "mixed-line"):
            self.fixed_rectangle(window, name)
        # Rounded top corner: the corner pixel is not title bar paint.
        if window.pixel(280, 200) == window.pixel(280 + 30, 200 + 12):
            raise CheckFailure("window corner is not rounded")
        # A soft shadow below the window darkens the wallpaper and fades out.
        below = [sum(desktop.pixel(500, y)) - sum(window.pixel(500, y))
                 for y in (541, 545, 549, 553, 558)]
        if not (below[0] > below[1] > below[2] > below[3] > below[4] == 0):
            raise CheckFailure("window shadow does not fade: %r" % below)
        print("THEME_WINDOW_FRAME_AND_SHADOW=PASS", flush=True)

        # The task button of an open window is pressed: its bevel is swapped, so
        # the top edge is dark. Closed, the same edge is light.
        edge = (900, 721)
        if sum(window.pixel(*edge)) >= sum(desktop.pixel(*edge)) - 100:
            raise CheckFailure("task button bevel does not change when pressed")
        print("THEME_BUTTON_BEVEL=PASS", flush=True)

        # Drag the window under the launcher menu, so the glass has a bright
        # surface behind part of it.
        self.move(764, 730)
        self.click_until("DESKTOP_LAUNCHER_OPEN")
        self.move(60, 480)
        menu = self.wait_frame("13-theme-launcher", lambda frame:
                               frame.pixel(600, 560) != desktop.pixel(600, 560))
        self.fixed_rectangle(menu, "launcher-menu")
        before = len(self.log())
        self.key("esc")
        self.wait_marker("DESKTOP_LAUNCHER_CLOSE", before)
        self.move(350, 220)
        self.button(True)
        self.move(398, 428)
        self.button(False)
        self.move(764, 730)
        self.click_until("DESKTOP_LAUNCHER_OPEN")
        self.move(60, 480)
        over_window = self.wait_frame("14-theme-glass", lambda frame:
                                      sum(frame.pixel(600, 560)) > sum(menu.pixel(600, 560)) + 60)
        # Translucent, not opaque: the window brightens the panel, and the panel
        # still differs from the bare window body.
        if over_window.pixel(600, 560) == (236, 242, 249):
            raise CheckFailure("launcher menu is not drawn over the window")
        self.fixed_rectangle(over_window, "launcher-glass")
        print("THEME_LAUNCHER_GLASS=PASS", flush=True)

        # Each menu entry works: close the window, then open it again.
        self.move(700, 670)
        self.click_until("DESKTOP_WINDOW_CLOSE")
        self.move(764, 730)
        self.click_until("DESKTOP_LAUNCHER_OPEN")
        self.move(700, 618)
        self.click_until("DESKTOP_WINDOW_OPEN")
        before = len(self.log())
        self.key("esc")
        self.wait_marker("DESKTOP_WINDOW_CLOSE", before)
        self.move(60, 480)
        self.wait_frame("15-theme-restored", lambda frame:
                        frame.region(228, 160, 596, 545) ==
                        desktop.region(228, 160, 596, 545))
        print("THEME_LAUNCHER_ENTRIES=PASS", flush=True)

    def close(self):
        if self.transport is not None:
            self.transport.close()
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2)
        if self.output is not None:
            self.output.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--artifacts", type=Path,
                        help="preserve P6 screenshots and QEMU logs in this directory")
    args = parser.parse_args()
    image = args.image.resolve()
    if not image.is_file():
        parser.error("image does not exist: %s" % image)
    with tempfile.TemporaryDirectory(prefix="hadeed-desktop-") as temporary_name:
        temporary = Path(temporary_name)
        artifacts = args.artifacts.resolve() if args.artifacts else temporary / "artifacts"
        check = DesktopCheck(image, artifacts)
        try:
            check.run()
            return 0
        except (CheckFailure, OSError, ValueError) as error:
            print("HADEED_DESKTOP_CHECK=FAIL: %s" % error, file=sys.stderr)
            for path in (check.debug_path, check.stderr_path):
                if path.exists():
                    tail = path.read_text(encoding="utf-8", errors="replace")[-6000:]
                    print("%s:\n%s" % (path.name, tail), file=sys.stderr)
            return 1
        except KeyboardInterrupt:
            return 130
        finally:
            check.close()


if __name__ == "__main__":
    sys.exit(main())
