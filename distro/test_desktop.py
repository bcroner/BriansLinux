#!/usr/bin/env python3
"""Boots a BRIANSLINUX_DESKTOP=1 image and uses it like a person would: waits for the
desktop, types a command into the terminal window with the (virtual) keyboard, takes a
screenshot, and checks over the serial console that the command ran.

usage: test_desktop.py [OUT_DIR]      writes OUT_DIR/desktop.ppm and OUT_DIR/desktop.log
"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import time

out = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "dist")
kvm = os.access("/dev/kvm", os.W_OK)
KEYS = {" ": ["spc"], "/": ["slash"], "-": ["minus"], ".": ["dot"], "\n": ["ret"]}


class Machine:
    def __init__(self, tmp):
        self.log = b""
        serial, qmp = os.path.join(tmp, "serial"), os.path.join(tmp, "qmp")
        self.proc = subprocess.Popen([
            "qemu-system-x86_64", "-machine", "q35", "-smp", "2", "-m", "2G", "-no-reboot",
            *(["-accel", "kvm", "-cpu", "host"] if kvm else ["-accel", "tcg", "-cpu", "max"]),
            "-display", "none", "-vga", "none", "-device", "virtio-gpu-pci",
            "-device", "virtio-keyboard-pci", "-device", "virtio-tablet-pci",
            "-nic", "user,model=virtio-net-pci",
            "-kernel", f"{out}/vmlinuz", "-initrd", f"{out}/brianslinux-initramfs.cpio.gz",
            "-append", "console=ttyS0 quiet brians.desktop",
            "-serial", f"unix:{serial},server=on", "-qmp", f"unix:{qmp},server=on,wait=off"])
        self.serial = self.connect(serial)
        self.serial.settimeout(0.5)
        self.qmp = self.connect(qmp).makefile("rw")
        self.qmp.readline()
        self.command("qmp_capabilities")

    @staticmethod
    def connect(path):
        for _ in range(100):
            try:
                s = socket.socket(socket.AF_UNIX)
                s.connect(path)
                return s
            except OSError:
                time.sleep(0.1)
        raise SystemExit("QEMU didn't start")

    def command(self, name, **args):
        self.qmp.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.qmp.flush()
        while True:
            reply = json.loads(self.qmp.readline())
            if "error" in reply:
                raise SystemExit(reply["error"])
            if "return" in reply:
                return

    def wait_for(self, text, seconds):
        """Reads the serial console until `text` appears."""
        start, end = len(self.log), time.time() + seconds
        while time.time() < end:
            try:
                data = self.serial.recv(65536)
                if not data:
                    break
                self.log += data
            except socket.timeout:
                pass
            if text.encode() in self.log[start:]:
                return True
        return False

    def type(self, text):
        for c in text:
            self.command("send-key", keys=[{"type": "qcode", "data": k} for k in KEYS.get(c, [c])])
            time.sleep(0.15)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        m = Machine(tmp)
        try:
            ok = m.wait_for("brians-init: up desktop", 180)
            if ok:
                m.wait_for("never printed", 5 if kvm else 15)  # let the terminal open and draw
                m.type("cat /run/brians-sched.stats\ntouch /run/typed\n")
                m.wait_for("never printed", 3)
                m.command("screendump", filename=f"{out}/desktop.ppm")
                m.serial.sendall(b"\n[ -e /run/typed ] && echo desktop-$((6*7))\n")
                ok = m.wait_for("desktop-42", 20)
                m.serial.sendall(b"brians-initctl poweroff\n")
                ok = m.wait_for("brians-init: goodbye", 40) and ok
        finally:
            m.proc.kill()
            m.proc.wait()
            with open(f"{out}/desktop.log", "wb") as f:
                f.write(m.log)
    if not ok:
        print(m.log.decode(errors="replace")[-6000:])
        raise SystemExit("[FAIL] desktop")
    print("[PASS] desktop session: compositor on screen, keyboard input reached a window")


main()
