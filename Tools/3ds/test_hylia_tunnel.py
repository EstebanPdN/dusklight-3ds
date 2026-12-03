"""Check the opaque occluder in the original F_SP115 room against the native visibility rule."""
import argparse
from collections import Counter
from itertools import product
import math
import struct
from pathlib import Path

from j3d_material_source import materials
from j3d_native_geometry import convert, sections, u16, u32
from j3d_native_model import hierarchy
from j3d_native_pose import convert as pose
from list_stage_spawns import rarc_files, read_fst, yaz0


def clip_z(polygon, plane, direction):
    result = []
    for a, b in zip(polygon, polygon[1:] + polygon[:1]):
        start, end = (a[2] - plane) * direction, (b[2] - plane) * direction
        if start >= 0:
            result.append(a)
        if start * end < 0:
            t = start / (start - end)
            result.append((a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), plane))
    return result


def check(model):
    blocks = sections(model)
    mat = blocks['MAT3']
    names = u32(mat, 20)
    for material in range(u16(mat, 8)):
        at = names + u16(mat, names + 6 + 4 * material)
        if mat[at:mat.index(0, at)] == b'aa_MA16_TuchiKabe_v_x':
            break
    else:
        raise ValueError('Tunnel wall missing')
    state = next(m['states'] for m in materials(model) if m['source_material'] == material)
    assert state['blend'][0] == 0 and state['depth'][:3] == (1, 3, 1)
    assert state['alpha'][0] == state['alpha'][3] == 7 and state['cull'] == 2
    owners = hierarchy(blocks)['shape_owners']
    scene, _, manifest = convert(model)
    skeleton, _, _ = pose(model)
    assert len(skeleton['nodes']) == 1 and skeleton['nodes'][0]['parent'] == 0
    assert skeleton['nodes'][0]['local'] == [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0]]
    edges = Counter()
    corners = list(product((-93520, -93210), (-31750, -31450), (34540, 36360)))
    clearance = math.inf
    faces = 0
    for mesh, group in zip(scene['meshes'], manifest['meshes'], strict=True):
        wall = owners[group['source_shape']] == material
        assert all(skeleton['matrices'][slot].get('node') == 1 for slot in group['draw_matrix_palette'])
        vertices = [v['position'] for v in mesh['vertices']]
        for a, b, c in zip(*[iter(mesh['indices'])] * 3, strict=True):
            tri = [vertices[i] for i in (a, b, c)]
            axes = list(zip(*tri))
            intersects = all(max(axis) >= lo and min(axis) <= hi for axis, lo, hi in
                             zip(axes, (-93615, -31830, 34500), (-93110, -31270, 36400)))
            if not intersects:
                continue
            assert wall, 'Another material enters the tube'
            poly = clip_z(clip_z(tri, 34500, 1), 36400, -1)
            if len(poly) < 3 or not all(-93615 <= x <= -93110 and -31830 <= y <= -31270 for x, y, _ in poly):
                continue
            faces += 1
            u, v = [[p - q for p, q in zip(point, tri[0])] for point in tri[1:]]
            normal = [u[1]*v[2] - u[2]*v[1], u[2]*v[0] - u[0]*v[2], u[0]*v[1] - u[1]*v[0]]
            for eye in corners:
                clearance = min(clearance, sum(n*(a-b) for n, a, b in zip(normal, tri[0], eye)) / math.hypot(*normal))
            points = [tuple(round(x, 4) for x in p) for p in poly]
            for p, q in zip(points, points[1:] + points[:1]):
                if p != q:
                    edges[tuple(sorted((p, q)))] += 1

    # A continuous, front-facing wall. Its only unpaired edges form exactly
    # one closed perimeter at each aperture; there are no lateral holes.
    assert clearance > 32 and faces > 0
    rims = {34500: {}, 36400: {}}
    for (p, q), count in edges.items():
        if count == 2:
            continue
        assert count == 1 and p[2] == q[2] and p[2] in rims
        rim = rims[p[2]]
        rim.setdefault(p, set()).add(q)
        rim.setdefault(q, set()).add(p)
    for rim in rims.values():
        assert rim and all(len(adjacent) == 2 for adjacent in rim.values())
        pending = [next(iter(rim))]
        seen = set()
        while pending:
            p = pending.pop()
            if p not in seen:
                seen.add(p)
                pending.extend(rim[p] - seen)
        assert len(seen) == len(rim)
    print(f'{faces} wall triangles, two closed apertures, {clearance:.2f} units minimum eye clearance')


def check_boulder(model, room):
    instances = []
    for i in range(u32(room, 0)):
        kind, count, offset = struct.unpack_from('>4sII', room, 4 + 12*i)
        if kind != b'ACTR':
            continue
        for j in range(count):
            at = offset + j*32
            if room[at:at+5] == b'mmvbg' and u32(room, at+8) == 0x1fe00027:
                x, y, z, _, yaw, switch = struct.unpack_from('>3f3h', room, at+12)
                if switch & 255 == 39:
                    instances.append((x, y, z, yaw))
    assert instances == [(-93374.515625, -31808.166015625, 36438.2265625, 0)]
    state = list(materials(model))
    assert all(m['states']['blend'][0] == 0 and m['states']['alpha'][0] == m['states']['alpha'][3] == 7
               and m['states']['depth'][0] == m['states']['depth'][2] == 1 for m in state)
    scene, _, _ = convert(model)
    skeleton, _, _ = pose(model)
    assert skeleton['nodes'] == [{'parent': 0, 'anchor': 1, 'local': [[1,0,0,0],[0,1,0,0],[0,0,1,0]]}]
    # The new water face is behind the original rock's front, and before its
    # back. Destroying the original game actor must therefore remove the face.
    vertices = [v['position'] for mesh in scene['meshes'] for v in mesh['vertices']]
    depths = [z + instances[0][2] for x, y, z in vertices]
    assert min(depths) < 36400 < max(depths)
    print('Tunnel boulder, original model depth and switch 39 verified')



if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('disc', type=Path)
    with parser.parse_args().disc.open('rb') as disc:
        files = read_fst(disc)
        def archive(name):
            offset, size = files[name]
            disc.seek(offset)
            return dict(rarc_files(yaz0(disc.read(size))))
        room = archive('/res/Stage/F_SP115/R00_00.arc')
        check(room['model.bmd'])
        check_boulder(archive('/res/Object/@bg0027.arc')['model0.bmd'], room['room.dzr'])
