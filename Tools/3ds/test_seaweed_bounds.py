"""Verify the render bound for M_kaisou under arbitrary joint rotations."""
import argparse
import math
import struct
from pathlib import Path

import j3d_native_geometry as geometry
import j3d_native_pose as pose
from list_stage_spawns import rarc_files, read_fst, yaz0


def check_model(model):
    scene, _, manifest = geometry.convert(model)
    skeleton, _, _ = pose.convert(model)
    joints = geometry.sections(model)['JNT1']
    for joint in range(geometry.u16(joints, 8)):
        remap = geometry.u16(joints, geometry.u32(joints, 16) + 2 * joint)
        at = geometry.u32(joints, 12) + 64 * remap
        assert struct.unpack_from('>3f', joints, at + 4) == (1, 1, 1)
    # Each callback only rotates its joint. No rotation can increase the
    # length of a link, so the sum of link lengths bounds every pivot.
    reach = [0.]
    for node in skeleton['nodes']:
        translation = [row[3] for row in node['local']]
        reach.append(reach[node['parent']] + math.hypot(*translation))
    furthest = 0.
    for mesh, group in zip(scene['meshes'], manifest['meshes'], strict=True):
        for vertex in mesh['vertices']:
            position = vertex['position']
            matrix = group['draw_matrix_palette'][vertex['bones'][0]]
            recipe = skeleton['matrices'][matrix]
            if 'node' in recipe:
                distance = reach[recipe['node']] + math.hypot(*position)
            else:
                distance = 0.
                for term in recipe['terms']:
                    local = [sum(a * b for a, b in zip(row, [*position, 1.]))
                             for row in term['inverse_bind']]
                    distance += term['weight'] * (reach[term['node']] + math.hypot(*local))
            furthest = max(furthest, distance)
    assert 0 < furthest < 272, furthest
    print(f'M_kaisou maximum reach {furthest:.3f} model units; draw radius 280')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('disc', type=Path)
    with parser.parse_args().disc.open('rb') as disc:
        offset, size = read_fst(disc)['/res/Object/M_kaisou.arc']
        disc.seek(offset)
        check_model(dict(rarc_files(yaz0(disc.read(size))))['m_kaisou.bmd'])
