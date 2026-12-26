#!/bin/sh
# Starts the recorder with the frame tap, plus the RTSP server. Called from boot.sh.
# After three starts in a row that do not last 90 seconds, the next boot runs the stock setup.
D=/mnt/mtd/vtap
APP=/mnt/mtd/modules/td3515
cd /mnt/mtd
N=`cat $D/tries 2>/dev/null`
[ -n "$N" ] || N=0
if [ "$N" -ge 3 ] || [ ! -s $D/libhi3515.so ] || [ ! -e $D/libhi3515r.so ]; then
	rm -f $D/tries
	exec $APP
fi
echo $((N + 1)) > $D/tries
LD_LIBRARY_PATH=$D $APP &
( while :; do $D/dvrtsp 554; sleep 3; done ) >/dev/null 2>&1 &
sleep 90
pidof td3515 >/dev/null && rm -f $D/tries
