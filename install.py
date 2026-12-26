"""Installs or removes the RTSP add-on on the DVR over telnet.
   python install.py            install (then reboot the DVR)
   python install.py uninstall  put the original boot script back
   Set DVR_IP to the recorder's address first."""
import sys
from dvr_shell import DVR
D = "/mnt/mtd/vtap"; B = "/mnt/mtd/boot.sh"; APP = "/mnt/mtd/modules/td3515 &"
d = DVR()
if sys.argv[1:] == ["uninstall"]:
    print(d.run(f"[ -s {B}.orig ] && cp -p {B}.orig {B} && rm -rf {D} && sync && echo removed, reboot the DVR to finish"))
    sys.exit()
d.run(f"[ -e {B}.orig ] || cp -p {B} {B}.orig; mkdir -p {D}; ln -sf /mnt/mtd/libhi3515.so {D}/libhi3515r.so")
for src, dst in (("out/vtap.so", "libhi3515.so"), ("out/dvrtsp", "dvrtsp"), ("start.sh", "start.sh")):
    d.put(open(src, "rb").read(), f"{D}/{dst}.new"); d.run(f"mv {D}/{dst}.new {D}/{dst}")
orig = d.get(f"{B}.orig")
new = orig.replace(APP.encode(), f"if [ -s {D}/start.sh ]; then sh {D}/start.sh & else {APP} fi".encode())
assert orig.count(APP.encode()) == 2 and b"\r" not in new, "unexpected boot script"
d.put(new, "/dev/boot.new")
print(d.run(f"sh -n /dev/boot.new && sh -n {D}/start.sh && cat /dev/boot.new > {B} && sync && cmp /dev/boot.new {B} && echo installed"))
print(d.run(f"diff {B}.orig {B}; ls -la {D}; md5sum {B}.orig; df / | tail -1"))
