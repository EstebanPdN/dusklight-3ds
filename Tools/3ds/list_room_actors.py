#!/usr/bin/env python3
"""List placed actors, chests, triggers and doors to plan physical room tests.

Reads placement metadata from the owner's disc. Common records appear once,
even if several layers use them. Spawns created by events or other actors
must be identified during play.
"""
import argparse
import csv
import re
import struct
import sys
from pathlib import Path

from list_stage_spawns import be32, rarc_files, read_fst, yaz0


COMMON = {'ACTR': 32, 'TGOB': 32, 'TRES': 32, 'TGSC': 36, 'SCOB': 36, 'TGDR': 36, 'Door': 36}
LAYERED = {'ACT': 32, 'TRE': 32, 'SCO': 36, 'Doo': 36}
ACTOR = struct.Struct('>8sI3f3h')


def placements(layout, layer=None):
    for node in range(be32(layout, 0)):
        raw_tag, count, offset = struct.unpack_from('>4sII', layout, 4 + 12 * node)
        tag = raw_tag.decode('ascii')
        record_layer = 'common'
        if tag in COMMON:
            stride = COMMON[tag]
        elif tag[:3] in LAYERED and tag[3] in '0123456789abcde':
            record_layer = int(tag[3], 16)
            if layer is not None and layer != record_layer:
                continue
            stride = LAYERED[tag[:3]]
        else:
            continue
        if offset + count * stride > len(layout):
            raise ValueError(f'{tag} placement records exceed the layout')
        for index in range(count):
            name, parameters, x, y, z, ax, ay, az = ACTOR.unpack_from(layout, offset + index * stride)
            yield (record_layer, tag, index, name.rstrip(b'\0').decode('ascii'), f'{parameters:08x}',
                   x, y, z, ax, ay, az)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--private-disc', type=Path, required=True)
    parser.add_argument('--stage', required=True)
    parser.add_argument('--room', type=int, help='Only the named room')
    parser.add_argument('--layer', type=int, choices=range(15), help='Common placements plus this layer')
    parser.add_argument('--stage-actors', action='store_true', help='Also list stage-wide placements')
    args = parser.parse_args()
    writer = csv.writer(sys.stdout, lineterminator='\n')
    writer.writerow(('stage', 'room', 'layer', 'chunk', 'index', 'actor', 'params',
                     'x', 'y', 'z', 'angle_x', 'angle_y', 'angle_z'))
    room_found = False
    with args.private_disc.open('rb') as disc:
        for path, (offset, size) in sorted(read_fst(disc).items()):
            match = re.fullmatch(rf'/res/Stage/{re.escape(args.stage)}/(?:R(\d+)|STG)_00\.arc', path)
            if not match:
                continue
            room = int(match[1]) if match[1] is not None else None
            if room is None:
                if not args.stage_actors:
                    continue
            elif args.room not in (None, room):
                continue
            disc.seek(offset)
            layout = 'stage.dzs' if room is None else 'room.dzr'
            for name, payload in rarc_files(yaz0(disc.read(size))):
                if name == layout:
                    if room is not None:
                        room_found = True
                    for actor in placements(payload, args.layer):
                        writer.writerow((args.stage, 'stage' if room is None else room, *actor))
                    break
            else:
                raise ValueError(f'{path} lacks {layout}')
    if not room_found:
        parser.error('Stage or room absent from disc')


if __name__ == '__main__':
    main()
