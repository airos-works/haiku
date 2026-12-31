#!/bin/sh
# Run on Haiku from the directory containing the test executables. These
# tests open windows and switch workspaces. Leave the desktop unobscured.
set -u
usage()
{
	echo "Usage: $0 pi|vulkan|rock|gles|capture [all|gpu|desktop|motion|idle|effects|busy|stream|large|dpms|chrome|observer] [limit-ms]" >&2
	echo "For busy and observer, the limit requires GPU-only slides and bounds the first mixed sample. Other timed tests use p95." >&2
	exit 2
}

backend=${1:-}
group=${2:-all}
limit=${3:-}
[ "$#" -le 3 ] || usage
case "$backend" in
	pi|vulkan) display=--display ;;
	rock) backend=gles; display=--display ;;
	gles|capture) display= ;;
	*) usage ;;
esac
case "$group" in
	all|gpu|desktop|motion|idle|effects) ;;
	dpms|chrome) [ -n "$display" ] && [ -z "$limit" ] || usage ;;
	busy|observer|stream|large) [ -n "$display" ] || usage ;;
	*) usage ;;
esac
if [ "$backend" = capture ]; then
	[ -z "$limit" ] && [ "$group" != gpu ] && [ "$group" != idle ] || usage
fi
if [ -n "$limit" ]; then
	[ -n "$display" ] || usage
	[ "$group" != desktop ] || usage
	[ "$group" != effects ] || usage
	[ "$group" != gpu ] || [ "$backend" = pi ] || usage
	awk -v n="$limit" 'BEGIN {exit !(n ~ /^[0-9]+([.][0-9]+)?$/ && n > 0)}' || usage
fi
failures=0
skipped=0
checks=0

run()
{
	checks=$((checks + 1))
	echo "Running $*"
	output=$(./"$@" 2>&1)
	status=$?
	printf '%s\n' "$output"
	if [ "$status" = 77 ]; then
		echo "SKIP $* requires unavailable hardware or configuration"
		skipped=$((skipped + 1))
	elif [ "$status" != 0 ]; then
		echo "FAIL $* exited with $status"
		failures=$((failures + 1))
	fi
}

timed()
{
	run "$@"
	[ -n "$limit" ] || return 0
	[ "$status" = 0 ] || return 0
	# Scan every workload, including the worst one. Missing measurements
	# cannot satisfy a budget, even if the executable exited successfully.
	if ! printf '%s\n' "$output" | awk -v limit="$limit" -v test="$1" -v group="$group" '
		BEGIN { stream = group == "stream" || group == "large" }
		stream && / at 60 Hz: / {
			# A run that drops updates can have short gaps between
			# the few frames it did display. Check both quantities.
			name = $1 " " $2
			if (name !~ /^(cell update|scroll redraw|window move|window resize)$/ || seen[name]++ ||
					$6 !~ /^[0-9]+\/[1-9][0-9]*$/ || $7 " " $8 " " $9 != "visible, p95 gap" ||
					$10 !~ /^[0-9]+[.][0-9]+$/ || $11 != "ms,") {
				print "FAIL invalid stream result " $0
				bad = 1
				next
			}
			split($6, counts, "/")
			n++
			if (counts[1] + 0 > counts[2] + 0 || counts[1] * 100 < counts[2] * 95 ||
					$10 + 0 > limit + 0) {
				print "FAIL expected at least 95% visible and p95 gap within " limit " ms for " $0
				bad = 1
			}
		}
		!stream && /samples, median/ {
			for (i = 1; i < NF; i++) {
				if ($i != "p95" || $(i+1) !~ /^[0-9]+[.][0-9]+$/) continue
				n++
				if ($(i+1) + 0 > limit + 0) {
					print "FAIL p95 exceeds " limit " ms for " $0
					bad = 1
				}
			}
		}
		END {
			if (n != (stream ? 4 : (test == "pi_compositor_test" ? 1 : 3))) {
				print "FAIL missing p95 measurements"
				bad = 1
			}
			exit bad
		}'; then
		failures=$((failures + 1))
	fi
}

if [ "$backend" != capture ]; then
	run compositor_backend_test "$backend"
	if [ "$group" = all ] || [ "$group" = gpu ]; then
		if [ "$backend" = pi ]; then
			run pi_compositor_test
			timed pi_compositor_test --rpi-display
		elif [ "$backend" = gles ]; then
			run gles_buffered_test
			run gles_buffered_test --capture
		else
			run vulkan_compositor_test
		fi
	fi
fi
# Opt in separately. The test toggles the team Overview shortcut and
# temporarily enables transparent blur if it was off.
if [ "$group" = effects ]; then
	run compositor_window_effects_test
	run compositor_scene_test
	run compositor_scene_view_test
	if [ "$backend" = capture ]; then
		run compositor_effects_test
	else
		run compositor_effects_test $display --require-gpu
	fi
fi
if [ "$group" = busy ] || [ "$group" = observer ]; then
	set -- "$display" "--$group" --require-gpu
	if [ -n "$limit" ]; then
		set -- "$@" --gpu-slide-ms "$limit"
	fi
	run compositor_transition_test "$@"
	if [ "$group" = busy ]; then
		run compositor_transition_test "$@" --vertical
	fi
fi
if [ "$group" = chrome ]; then
	run compositor_palette_test "$display"
	run compositor_chrome_test --stock
fi
if [ "$group" = stream ]; then
	timed compositor_latency_test --stream
	timed compositor_latency_test --stream --small-peer 370
fi
if [ "$group" = large ]; then
	timed compositor_latency_test --stream --large
fi
# Only an explicit dpms request may power down the display.
if [ "$group" = dpms ]; then
	run compositor_display_change_test --dpms "$display"
	run compositor_palette_test "$display"
fi
if [ "$group" = all ] || [ "$group" = desktop ]; then
	run compositor_palette_test $display
	run compositor_tab_shadow_test
	run compositor_direct_clip_test $display
	run compositor_resize_test
	run compositor_flicker_test $display
	run compositor_palette_test $display
fi
if [ "$group" = all ] || [ "$group" = motion ]; then
	run compositor_transition_test $display
	run compositor_transition_test $display --vertical
	if [ -z "$display" ]; then
		run compositor_latency_test --capture
	else
		timed compositor_latency_test
	fi
fi
if [ "$backend" != capture ]; then
	if [ "$group" = all ] || [ "$group" = idle ]; then
		run compositor_latency_test --idle --small-peer 370
		if [ -z "$display" ]; then
			run compositor_latency_test --capture --small-peer 370
		else
			timed compositor_latency_test --small-peer 370
		fi
	fi
	run compositor_backend_test "$backend"
fi
echo "$checks checks, $failures failures, $skipped skipped"
[ "$failures" = 0 ] || exit 1
[ "$skipped" = 0 ] || exit 77
