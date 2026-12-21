#!/bin/sh
# Install the air/OS UI skills for Claude Code into ~/.claude/skills.
# --link makes symbolic links to this checkout instead of copies.
set -e
src=$(cd "$(dirname "$0")" && pwd)
dest="${CLAUDE_SKILLS_DIR:-$HOME/.claude/skills}"
mkdir -p "$dest"
for skill in airos-native-ui airos-mobile-ui airos-icons; do
	rm -rf "${dest:?}/$skill"
	if [ "$1" = "--link" ]; then
		ln -s "$src/$skill" "$dest/$skill"
	else
		cp -R "$src/$skill" "$dest/$skill"
	fi
	echo "installed $dest/$skill"
done
