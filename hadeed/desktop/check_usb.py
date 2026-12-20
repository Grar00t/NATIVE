#!/usr/bin/env python3
import json, os, socket, subprocess, sys, time
DEBUG="/tmp/hadeed-usb-debug.log"; SOCK="/tmp/hadeed-usb-qmp.sock"
for p in (DEBUG,SOCK):
    try: os.unlink(p)
    except FileNotFoundError: pass
args=["qemu-system-x86_64","-machine","pc,accel=tcg,i8042=off","-m","64M","-vga","std",
 "-nic","none","-snapshot",
 "-drive","file=build/desktop/hadeed-desktop.img,format=raw,if=ide,index=0,media=disk",
 "-drive","file=build/desktop/fat32-d.img,format=raw,if=ide,index=1,media=disk",
 "-device","qemu-xhci,id=xhci",
 "-device","usb-kbd,id=usbkbd,bus=xhci.0",
 "-device","usb-mouse,id=usbmouse,bus=xhci.0",
 "-boot","c","-display","none","-serial","none","-monitor","none",
 "-debugcon","file:"+DEBUG,"-global","isa-debugcon.iobase=0xe9","-no-reboot",
 "-qmp","unix:"+SOCK+",server=on,wait=off"]
proc=subprocess.Popen(args,stdin=subprocess.DEVNULL,
                      stdout=subprocess.DEVNULL,stderr=open('/tmp/hadeed-usb-qemu.log','w'))
def log():
    try: return open(DEBUG,errors="ignore").read()
    except FileNotFoundError: return ""
def wait_for(needle,secs):
    end=time.time()+secs
    while time.time()<end:
        if needle in log(): return True
        if proc.poll() is not None: return False
        time.sleep(0.05)
    return needle in log()
ok=False
try:
    if not wait_for("HADEED_DESKTOP_READY",20): raise SystemExit("NO_READY")
    sock=socket.socket(socket.AF_UNIX); sock.settimeout(5); sock.connect(SOCK)
    f=sock.makefile("rw")
    def cmd(obj):
        f.write(json.dumps(obj)+"\n"); f.flush()
        while True:
            line=f.readline()
            if not line: raise SystemExit("QMP_EOF")
            msg=json.loads(line)
            if "return" in msg or "error" in msg: return msg
    print(cmd({"execute":"qmp_capabilities"}))
    for down in (True,False):
        print(cmd({"execute":"input-send-event","arguments":{
          "events":[{"type":"key","data":{"down":down,
          "key":{"type":"qcode","data":"a"}}}]}}))
        time.sleep(0.2)
    print(cmd({"execute":"input-send-event","arguments":{
      "events":[{"type":"rel","data":{"axis":"x","value":20}},
                {"type":"rel","data":{"axis":"y","value":5}}]}}))
    kbd=wait_for("XHCI_KBD_REPORT usage=0x04",5)
    mouse=wait_for("XHCI_MOUSE_REPORT",5)
    print("kbd_report",kbd,"mouse_report",mouse)
    ok=kbd and mouse and "XHCI_HID keyboard" in log() and "XHCI_HID mouse" in log()
    cmd({"execute":"quit"})
finally:
    try: proc.wait(timeout=5)
    except Exception: proc.kill()
    for line in log().splitlines():
        if line.startswith("XHCI_"): print(line)
print("USB_INPUT_CHECK=PASS" if ok else "USB_INPUT_CHECK=FAIL")
sys.exit(0 if ok else 1)
