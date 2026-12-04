#!/bin/sh
# wlexitloop.sh <server dir|-> <runs> <frames> [dc|rt]: "wltest exit" that many times
# (dc: disconnect first, rt: a roundtrip from an exit handler); counts the
# debugger calls in the syslog. WLCLIENT=1 puts ./wlclient (a libwayland-client)
# first, NEWBE=1 ./newbe (a libbe).
cd "$(dirname "$0")"
EXTRA=${WLCLIENT:+$PWD/wlclient:}${NEWBE:+$PWD/newbe:}
if [ "$1" = "-" ]; then LP=${EXTRA}/boot/system/non-packaged/lib:/boot/system/lib; else LP=$1:${EXTRA}/boot/system/non-packaged/lib:/boot/system/lib; fi
before=$(grep -c "entered the debugger" /var/log/syslog)
fails=0
i=0
while [ $i -lt $2 ]; do
	LIBRARY_PATH=$LP timeout 20 ./wltest exit $3 $4 > /dev/null 2>&1
	r=$?
	[ $r -ne 0 ] && fails=$((fails+1)) && echo "run $i: exit $r"
	i=$((i+1))
done
after=$(grep -c "entered the debugger" /var/log/syslog)
echo "runs $2, non-zero exits $fails, debugger entries $((after-before))"
grep "entered the debugger" /var/log/syslog | tail -n $((after-before)) | head -5
