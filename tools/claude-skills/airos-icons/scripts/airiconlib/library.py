"""The Material Design Icons (Pictogrammers, 7.4.47): the outlines Mobile Kit's
glyphs come from. The names in the action catalog are bundled with the skill;
any other one comes from the npm package, downloaded once."""
import hashlib
import io
import json
import os
import re
import sys
import tarfile
import urllib.request
from pathlib import Path

VERSION = "7.4.47"
URL = "https://registry.npmjs.org/@mdi/svg/-/svg-%s.tgz" % VERSION
SHA256 = "de92e5dc9ce46c392ab5c53aa7190b19f82b40cb48872a083f788c7e13e91fef"
BUNDLED = Path(__file__).resolve().parents[2] / "assets" / "mdi-subset.json"


class LibraryError(ValueError):
	pass


def cache_directory():
	if os.environ.get("AIRICON_CACHE"):
		return Path(os.environ["AIRICON_CACHE"])
	workspace = Path("/mnt/HaikuWork/.cache")
	return (workspace if workspace.is_dir() else Path.home() / ".cache") / "airos-icons"


def _bundled():
	return json.loads(BUNDLED.read_text()) if BUNDLED.exists() else {}


def _index():
	"""{name: {"d": path data, "words": aliases and tags}} of the whole set."""
	directory = cache_directory()
	index = directory / ("mdi-%s.json" % VERSION)
	if index.exists():
		return json.loads(index.read_text())
	package = directory / ("mdi-svg-%s.tgz" % VERSION)
	if not package.exists():
		print("Downloading Material Design Icons %s (1.3 MB) ..." % VERSION, file=sys.stderr)
		try:
			data = urllib.request.urlopen(URL, timeout=60).read()
		except OSError as error:
			raise LibraryError("cannot download the icon library (%s); only the bundled icons are available" % error)
		directory.mkdir(parents=True, exist_ok=True)
		package.write_bytes(data)
	data = package.read_bytes()
	if hashlib.sha256(data).hexdigest() != SHA256:
		raise LibraryError("%s is damaged: delete it and try again" % package)
	icons = {}
	# read in memory: nothing from the archive is written as a file
	with tarfile.open(fileobj=io.BytesIO(data)) as archive:
		for entry in json.load(archive.extractfile("package/meta.json")):
			if not entry["deprecated"]:
				icons[entry["name"]] = {"words": entry["aliases"] + [t.lower() for t in entry["tags"]]}
		for member in archive:
			name = Path(member.name).stem
			if member.name.startswith("package/svg/") and name in icons:
				match = re.search(r' d="([^"]+)"', archive.extractfile(member).read().decode())
				icons[name]["d"] = match.group(1)
	icons = {name: icon for name, icon in icons.items() if "d" in icon}
	index.write_text(json.dumps(icons))
	return icons


def outline(name):
	"""Path data on a 24 x 24 canvas."""
	bundled = _bundled()
	if name in bundled:
		return bundled[name]
	icons = _index()
	if name not in icons:
		close = [n for n in icons if name in n][:8]
		raise LibraryError("no icon '%s'%s" % (name, ": did you mean %s?" % ", ".join(close) if close else ""))
	return icons[name]["d"]


def find(words):
	"""Names whose name, aliases or tags match all words, best first."""
	icons = _index()
	found = []
	for name, icon in icons.items():
		if name.startswith("alpha-") and "alpha" not in words:
			continue
		score = 0
		parts = name.split("-")
		for word in words:
			word = word.lower()
			if word == name:
				value = 100
			elif word in parts:
				value = 50 - 4 * len(parts)
			elif any(word == a or word in a.split("-") for a in icon["words"]):
				value = 24 - len(parts)
			elif word in name:
				value = 12 - len(parts)
			else:
				value = 0
			if not value:
				score = 0
				break
			score += value
		if score:
			found.append((-score, len(name), name))
	return [name for _, _, name in sorted(found)]
