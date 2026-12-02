#!/bin/bash
# glbench.sh <mode> <seconds> <width>x<height>...: GLTeapot's frame rate,
# instrumented (HAIKU_EGL_STATS: eglSwapBuffers() counted and timed), at
# each window size in turn. Mode: gpu (this directory's Mesa on apple_agx)
# or softpipe (this directory's Mesa, drawn by the CPU). A size is the
# GL view's; each is held for two periods and both are printed.
mode=$1; secs=$2; shift 2
here=/boot/home/agx-mesa
teapot=/boot/system/non-packaged/demos/GLTeapot
log=$here/glbench-$mode.log
cd $here
case $mode in
gpu) HAIKU_EGL_STATS=$secs ./run $teapot > $log 2>&1 & ;;
softpipe) HAIKU_AGX_DEVICE=softpipe HAIKU_EGL_STATS=$secs ./run $teapot > $log 2>&1 & ;;
*) echo "mode: gpu or softpipe" >&2; exit 1 ;;
esac
team=$!
sleep 3
for size in "$@"; do
	w=${size%x*}; h=${size#*x}
	# the window's frame: the view and GLTeapot's menu bar (22)
	hey $team set Frame of Window 0 to \
		"BRect(10,30,$((10 + w - 1)),$((30 + h - 1 + 22)))" > /dev/null
	sleep $((secs * 2 + 1))
done
hey $team quit > /dev/null
sleep 2
grep "haiku egl stats" $log
