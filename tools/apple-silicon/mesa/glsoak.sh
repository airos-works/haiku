#!/bin/bash
# glsoak.sh <minutes>: GLTeapot on the GPU plus window churn (milestone 4,
# docs/apple-silicon/LAB.md). Two GLTeapots run throughout; every cycle
# starts another one and GLInfo, resizes the GLTeapot four times,
# minimises and restores it, switches to workspace 2 and back, then quits
# both (every fifth cycle kill -9 instead). The driver's counters and the
# system's memory go to glsoak.log every tenth cycle, the apple_agx lines
# of the syslog at the end.
minutes=${1:-60}
here=/boot/home/agx-mesa
teapot=/boot/system/non-packaged/demos/GLTeapot
log=$here/glsoak.log
cd $here
mkdir -p soak
: > $log
say() { echo "$(date +%T) $*" >> $log; }
agx() { tail -1 /dev/graphics/apple_agx/0; }
say "start: $(agx)"
say "memory: $(sysinfo -mem | head -1)"
syslog_start=$(wc -l < /var/log/syslog)
HAIKU_EGL_STATS=60 ./run $teapot > soak/long1.log 2>&1 &
long1=$!
sleep 2
HAIKU_EGL_STATS=60 ./run $teapot > soak/long2.log 2>&1 &
long2=$!
sleep 2
hey $long1 set Frame of Window 0 to "BRect(20,60,819,659)" > /dev/null
hey $long2 set Frame of Window 0 to "BRect(840,60,1439,559)" > /dev/null
end=$((SECONDS + minutes * 60))
cycle=0
while [ $SECONDS -lt $end ]; do
	cycle=$((cycle + 1))
	HAIKU_EGL_STATS=5 ./run $teapot > soak/short.log 2>&1 &
	t=$!
	./run ./GLInfo > soak/glinfo.log 2>&1 &
	g=$!
	sleep 2
	for i in 1 2 3 4; do
		w=$((200 + RANDOM % 800)); h=$((150 + RANDOM % 700))
		x=$((RANDOM % 1000)); y=$((40 + RANDOM % 300))
		hey $t set Frame of Window 0 to "BRect($x,$y,$((x + w)),$((y + h)))" > /dev/null
		sleep 0.5
	done
	hey $t set Minimize of Window 0 to true > /dev/null
	sleep 1
	hey $t set Minimize of Window 0 to false > /dev/null
	./wsswitch 1 > /dev/null
	sleep 1
	./wsswitch 0 > /dev/null
	sleep 1
	if [ $((cycle % 5)) -eq 0 ]; then
		kill -9 $t $g
	else
		hey $t quit > /dev/null
		hey $g quit > /dev/null
	fi
	sleep 1
	if [ $((cycle % 10)) -eq 0 ]; then
		say "cycle $cycle: $(agx)"
		say "memory: $(sysinfo -mem | head -1)"
		tail -n 1 soak/long1.log >> $log
	fi
	if ! kill -0 $long1 2> /dev/null || ! kill -0 $long2 2> /dev/null; then
		say "a long-running GLTeapot is gone"
		break
	fi
done
say "cycles: $cycle; before quitting: $(agx)"
hey $long1 quit > /dev/null
hey $long2 quit > /dev/null
sleep 3
ps | grep -E "GLTeapot|GLInfo" | grep -v grep >> $log
say "end: $(agx)"
say "memory: $(sysinfo -mem | head -1)"
grep "haiku egl stats" soak/long1.log soak/long2.log >> $log
echo "== syslog since the start (apple_agx)" >> $log
tail -n +$syslog_start /var/log/syslog | grep -E "apple_agx|apple rtkit: apple_agx|PANIC" >> $log
say "done"
