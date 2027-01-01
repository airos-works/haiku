#!/bin/sh
# Regression checks for the file utilities. Run on a writable BFS volume.
set -eu
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
cd "$dir"

expect_failure()
{
	if "$@" >out 2>err; then
		echo "Unexpected success: $*" >&2
		exit 1
	fi
}

echo original >report
expect_failure unchop report
test "$(cat report)" = original
expect_failure unchop missing
test ! -e missing

name='a"b'
echo old >"$name"
printf first >"${name}00"
printf second >"${name}01"
unchop "$name"
test "$(cat "$name")" = firstsecond
mkdir "${name}02"
expect_failure unchop "$name"
test "$(cat "$name")" = firstsecond

dd if=/dev/zero of=data bs=1500 count=1
echo retained >data01
expect_failure chop -n 1 data
test "$(cat data01)" = retained
rm -f data00 data01
expect_failure chop -n 2097152 data
test ! -e data00
expect_failure chop -n 1oops data
expect_failure chop missing
chop -n 1 data
test "$(wc -c <data00)" -eq 1024
test "$(wc -c <data01)" -eq 476
printf end >>data01
unchop data
test "$(wc -c <data)" -eq 1503
test "$(tail -c 3 data)" = end

case "$(printf abcd | hd -n 2)" in
	*"6162 6364"*"abcd"*) ;;
	*) exit 1 ;;
esac
case "$(printf A | hd)" in
	*"41 20"*) exit 1 ;;
	*"41 "*"A "*) ;;
	*) exit 1 ;;
esac
expect_failure hd missing
expect_failure hd .
addattr test value data
expect_failure rmattr test report data
expect_failure catattr test data
addattr -- -test value data
expect_failure rmattr -unknown -test data
rmattr -- -test data
expect_failure catattr -- -test data
echo "File utility checks passed"
