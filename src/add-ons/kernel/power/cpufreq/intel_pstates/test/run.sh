#!/bin/bash
# Host test of what intel_pstates asks a processor without HWP for
# (../pstate_policy.h). No Haiku and no such processor needed.
#
# Needs: c++.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../../../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined -I"$here" -I"$here/.." \
	-idirafter "$top/headers/private/kernel" \
	-o "$work/policy_test" "$here/policy_test.cpp"
"$work/policy_test"
