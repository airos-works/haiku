#!/usr/bin/env python3
"""Regenerate MobileKit.h's paths from an unpacked @mdi/svg 7.4.47 (fontTools)."""

import argparse
import json
from pathlib import Path
import re
import textwrap
from xml.etree import ElementTree

from fontTools.pens.recordingPen import RecordingPen
from fontTools.svgLib.path import parse_path


# Mobile Kit names map to upstream SVGs. Keep the public enum independent of
# the artwork, including CLEAR and STOP which both denote a plain cross.
ICONS = dict(line.split() for line in """
PLAY play
PAUSE pause
PREVIOUS skip-previous
NEXT skip-next
REPEAT repeat
REPEAT_ONE repeat-once
SHUFFLE shuffle
BACK chevron-left
SEARCH magnify
CLEAR close
SPEAKER volume-low
SPEAKER_LOUD volume-high
NOTE music-note
ARROW_BACK arrow-left
ARROW_FORWARD arrow-right
RELOAD refresh
STOP close
ADD plus
PAGES checkbox-multiple-blank-outline
BOOK book-open-page-variant
ACTION export-variant
CLOCK clock-outline
FOLDER folder
STAR star
GLASSES glasses
PRIVATE incognito
CHEVRON chevron-right
CHECK check
GLOBE web
MORE dots-horizontal
LOCK lock
DOWNLOAD download
COMPOSE square-edit-outline
REPLY reply
FORWARD share
TRASH delete
CAMERA camera
PICTURE image
EDIT pencil
INFO information
SETTINGS cog
UNDO undo-variant
REDO redo-variant
REMOVE minus
CLOSE close-circle
REWIND rewind
FAST_FORWARD fast-forward
ORGANIZE archive
MAIL email
ATTACH paperclip
FLAG flag
PERSON account
LOCATION map-marker
HOME home
CALENDAR calendar-month
LIST format-list-bulleted
GRID view-grid
FILTER filter
SORT sort
PRINT printer
HEART heart
EYE eye
MICROPHONE microphone
WIFI wifi
WARNING alert
ZOOM_IN magnify-plus-outline
ZOOM_OUT magnify-minus-outline
KEYBOARD keyboard-close
LAYERS layers
BRUSH brush
CHEVRON_UP chevron-up
CHEVRON_DOWN chevron-down
""".strip().splitlines())


def encode(svg, rotate):
    root = ElementTree.parse(svg).getroot()
    path, = root.findall('{http://www.w3.org/2000/svg}path')
    assert root.attrib['viewBox'] == '0 0 24 24' and 'transform' not in path.attrib
    pen = RecordingPen()
    parse_path(path.attrib['d'], pen)
    commands = {'moveTo': 'M', 'lineTo': 'L', 'curveTo': 'C',
                'closePath': 'Z', 'endPath': 'Z'}
    result = []
    for op, points in pen.value:
        result.append(repr(commands[op]))
        for point in points:
            for coordinate in point:
                # Eighths of a design unit keep cubic controls subpixel at
                # toolbar sizes. The tabs icon's count belongs at lower left.
                value = round((24 - coordinate if rotate else coordinate) * 8)
                assert 0 <= value <= 255
                result.append(str(value))
    return result


def generate(package, header):
    if json.loads((package / 'package.json').read_text())['version'] != '7.4.47':
        raise ValueError('expected @mdi/svg 7.4.47')
    enum = header.split('enum Glyph {', 1)[1].split('};', 1)[0]
    names = re.findall(r'^\s*B_GLYPH_(\w+)', enum, re.M)
    assert names[0] == 'NONE' and names[-1] == 'COUNT'
    assert set(names[1:-1]) == ICONS.keys()

    lines = ['\tstatic const uint8 paths[] = {']
    offsets = [0, 0]  # NONE has an empty range.
    for name in names[1:-1]:
        source = ICONS[name]
        data = encode(package / 'svg' / (source + '.svg'), name == 'PAGES')
        lines.append(f'\t\t// B_GLYPH_{name} ({source})')
        lines.extend('\t\t' + line for line in textwrap.wrap(', '.join(data) + ',', 76))
        offsets.append(offsets[-1] + len(data))
    assert offsets[-1] < 65536
    lines += ['\t};', '\tstatic const uint16 offsets[] = {']
    lines.extend('\t\t' + line for line in textwrap.wrap(', '.join(map(str, offsets)), 76))
    lines += ['\t};']
    start = header.index('\n', header.index('// BEGIN generated glyph paths')) + 1
    end = header.index('\t// END generated glyph paths', start)
    return header[:start] + '\n'.join(lines) + '\n' + header[end:]


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    args = parser.parse_args()
    header = Path(__file__).resolve().parents[2] / 'headers/os/MobileKit.h'
    header.write_text(generate(args.package, header.read_text()))
