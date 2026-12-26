"""Sets the DVR clock from this computer's clock over telnet, so the DVR needs no internet.
   Set DVR_IP, TZ (the zone to show on screen) and OSD_OFFSET_HOURS, then run it on a schedule.
   OSD_OFFSET_HOURS is the on-screen time minus what `date` prints on the DVR."""
import calendar, os, time
from dvr_shell import DVR

offset = round(float(os.environ["OSD_OFFSET_HOURS"]) * 3600)
d = DVR()
old = int(d.run("date +%s"))
want = calendar.timegm(time.localtime()) - offset
if abs(want - old) > 2:
    d.run(f"date -u -s @{calendar.timegm(time.localtime()) - offset} >/dev/null")
print(time.strftime("%F %T"), "DVR was off by", old - want, "s")
