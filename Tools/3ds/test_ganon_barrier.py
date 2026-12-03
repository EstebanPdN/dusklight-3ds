#!/usr/bin/env python3
"""Verify alpha and rigid bounds of the final duel and twilight barriers on the supplied disc."""
import argparse
import struct
from pathlib import Path

from j3d_native_geometry import convert
from j3d_material_source import Tables, sections, u16, u32
from list_stage_spawns import rarc_files, read_fst, yaz0


def names(block, offset):
    return [block[offset + u16(block, offset + 6 + 4*i):].split(b'\0', 1)[0]
            for i in range(u16(block, offset))]


def verify_bounds(model):
    # Use referenced vertices. The VTX1 arrays include alignment padding
    # which is not part of either shape.
    geometry, _, manifest = convert(model)
    assert manifest['draw_matrices'] == [dict(weighted_envelope=False, pose_index=0)]
    joints = sections(model)['JNT1']
    assert u16(joints, 8) == 1
    joint = u32(joints, 12)
    assert struct.unpack_from('>3f', joints, joint + 4) == (1, 1, 1)
    assert struct.unpack_from('>3h', joints, joint + 16) == (0, 0, 0)
    assert struct.unpack_from('>3f', joints, joint + 24) == (0, 0, 0)
    bounds = struct.unpack_from('>6f', joints, joint + 40)
    for mesh in geometry['meshes']:
        for index in mesh['indices']:
            pos = mesh['vertices'][index]['position']
            assert all(bounds[i] <= pos[i] <= bounds[i + 3] for i in range(3))
    return bounds


def verify(model, animation):
    material = sections(model)['MAT3']
    table = Tables(material)
    count = u16(material, 8)
    brk = animation[32:]
    assert brk[:4] == b'TRK1' and u16(brk, 14) == count == 2
    assert set(names(material, u32(material, 20))) == set(names(brk, u32(brk, 0x34)))
    for i in range(count):
        key = u32(brk, 0x24) + i * 0x1c
        assert brk[key + 0x18] == 2
        key_count, first, tangent = struct.unpack_from('>3H', brk, key + 0x12)
        assert key_count >= 2 and tangent in (0, 1)
        samples = u32(brk, 0x54) + 2*first
        assert struct.unpack_from('>hh', brk, samples) == (0, 0)
        assert struct.unpack_from('>hh', brk, samples + (4 if tangent else 3)*2) == (29, 255)
        rec = table.get(12, u16(table.get(16, i, 2), 0), 332)
        assert table.get(88, rec[4], 1)[0] == 3
        # Stage 1 multiplies the previous alpha by K2.A, stage 2 multiplies
        # the result by a texture alpha. No indirect UV can change a zero.
        for stage, inputs in [(1, (7, 6, 0, 7)), (2, (7, 0, 4, 7))]:
            op = table.get(92, u16(rec, 228 + 2*stage), 20)
            assert tuple(op[10:14]) == inputs and tuple(op[14:17]) == (0, 0, 0) and op[18] == 0
        assert rec[173] == 0x1e
        assert tuple(table.get(112, u16(rec, 328), 4)[:3]) in ((1, 4, 5), (1, 4, 1))
        assert table.get(116, rec[6], 4)[2] == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('disc', type=Path)
    with parser.parse_args().disc.open('rb') as disc:
        fst = read_fst(disc)
        start, size = fst['/res/Object/Obj_gb.arc']
        disc.seek(start)
        assets = dict(rarc_files(yaz0(disc.read(size))))
        start, size = fst['/res/Object/Obj_tp.arc']
        disc.seek(start)
        twilight = dict(rarc_files(yaz0(disc.read(size))))
    for stem in ('ef_gndbarrier_a', 'ef_gndbarrier_b'):
        verify(assets[stem + '.bmd'], assets[stem + '.brk'])
        verify_bounds(assets[stem + '.bmd'])
    print('Obj_gb: four transparent passes at frame zero, both fade-in curves intact, rigid bounds contain every rendered vertex')
    for pillar in ('tpa.bmd', 'tpb.bmd'):
        verify_bounds(twilight[pillar])
    assert verify_bounds(twilight['ef_nsbarrier01.bmd']) == verify_bounds(twilight['ef_nsbarrier02.bmd'])
    print('Obj_tp: both pillars fit their posed joint bounds, both filter sheets have the same rigid bounds')


if __name__ == '__main__':
    main()
