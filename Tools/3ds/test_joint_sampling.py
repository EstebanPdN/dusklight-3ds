#!/usr/bin/env python3
"""Compare native joint sampling with J3D's original Hermite path on the host."""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
J3D = ROOT / 'Source/libs/JSystem/src/J3DGraphAnimator'


def rotation_tracks(path):
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from list_stage_spawns import read_fst, rarc_files, yaz0

    with path.open('rb') as disc:
        files = read_fst(disc)
        for name in 'E_ms E_bs E_dn E_oc E_gi E_gm E_hp E_kk E_rd E_hm E_tk E_po E_db AlAnm'.split():
            offset, size = files['/res/Object/' + name + '.arc']
            disc.seek(offset)
            for filename, data in rarc_files(yaz0(disc.read(size))):
                if not filename.lower().endswith('.bck'):
                    continue
                block = yaz0(data)[32:]
                if block[:4] != b'ANK1':
                    continue
                frames, joints = struct.unpack_from('>HH', block, 10)
                table, _, rotations = struct.unpack_from('>3I', block, 20)
                for axis in range(3 * joints):
                    count, at, split = struct.unpack_from('>3H', block, table + axis * 18 + 6)
                    if count > 1:
                        stride = 4 if split else 3
                        values = struct.unpack_from(f'>{count * stride}h', block, rotations + 2 * at)
                        yield struct.pack(f'=3I{len(values)}h', count, stride, frames, *values)


def function(text, signature):
    at = text.index(signature)
    return text[at:text.index('\n}', at) + 2] + '\n'


def source():
    anim = (J3D / 'J3DAnimation.cpp').read_text()
    joint = (J3D / 'J3DJoint.cpp').read_text()
    mtx = (ROOT / 'Source/extern/aurora/lib/dolphin/mtx/mtx.c').read_text()
    result = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
using f32 = float;
using s16 = int16_t;
using u32 = uint32_t;
using Mtx = float[3][4];
#define __REGISTER
#define J3D_ASSERT_NULLPTR(line, expr) assert(expr)
"""
    result += function(anim, 'inline f32 J3DHermiteInterpolation(__REGISTER f32 pp1, __REGISTER s16')
    result += function(anim, 'template<typename T>\nstatic f32 interpolateKeys')
    result += function(anim, 'template<unsigned stride>\nstatic inline f32 sampleRotation')
    result += function(mtx, 'void C_MTXConcat(')
    copy = function(mtx, 'void C_MTXCopy(')
    result += 'namespace original {\n' + copy + '}\n#define DUSK_TARGET_3DS 1\n' + copy
    result += """
struct Vec { float x,y,z; };
struct Transform { Vec mTranslate; };
namespace J3DSys { Mtx mCurrentMtx; }
void translate(Transform transInfo) {
"""
    start = joint.index('        const auto t = transInfo.mTranslate;', joint.index('void J3DMtxCalcCalcTransformMaya::'))
    result += joint[start:joint.index('        MTXCopy(', start)] + '}\n'
    return result + CHECKS


CHECKS = r"""
static unsigned long long tested;
void compare(float frame, unsigned stride, unsigned count, s16* keys) {
    float expected = interpolateKeys(frame,count,stride==4,keys);
    float actual = stride==4 ? sampleRotation<4>(frame,count,keys) : sampleRotation<3>(frame,count,keys);
    assert(memcmp(&expected,&actual,sizeof(float))==0);
    ++tested;
}
int main() {
    // A repeated timestamp picks the last matching key, as in the original search.
    std::mt19937 rng(2042);
    for (unsigned n=0;n<10000;++n) {
        const unsigned stride = 3+(rng()&1), count=2+rng()%100;
        std::vector<s16> keys(count*stride);
        int tick=-200;
        for (unsigned i=0;i<count;++i) {
            tick+=rng()%12;
            keys[i*stride]=tick;
            for(unsigned j=1;j<stride;++j) keys[i*stride+j]=s16(rng());
        }
        for(unsigned i=0;i<count;++i) {
            const float f=keys[i*stride];
            for(float delta : {-0.5f,0.0f,0.125f,0.75f}) compare(f+delta,stride,count,keys.data());
        }
    }
    printf("%llu synthetic rotation samples matched backwards, forwards and at keys\n",tested);
    auto value=[&](){switch(rng()%6) {case 0:return 0.f;case 1:return -0.f;
        case 2:return 1.f;case 3:return -1.f;default:return float(int(rng()%200000)-100000)/13.f;}};
    for (int trial=0;trial<100000;++trial) {
        float a[8][4],b[8][4];
        for(auto& row:a) for(float& x:row) x=value();
        memcpy(b,a,sizeof(b));
        unsigned from=rng()%6, to=rng()%6;
        original::C_MTXCopy(a+from,a+to);
        C_MTXCopy(b+from,b+to);
        assert(!memcmp(a,b,sizeof(a)));
        const Vec t{value(),value(),value()};
        Mtx local{{1,0,0,t.x},{0,1,0,t.y},{-0.f,0,1,t.z}}, expected;
        memcpy(J3DSys::mCurrentMtx,a,sizeof(Mtx));
        C_MTXConcat(a,local,expected);
        translate({t});
        assert(!memcmp(expected,J3DSys::mCurrentMtx,sizeof(Mtx)));
    }
    puts("100000 copies and 100000 joint translations matched bit for bit");
    unsigned header[3],tracks=0;
    tested=0;
    while(fread(header,sizeof(header),1,stdin)==1) {
        unsigned count=header[0], stride=header[1], frames=header[2];
        assert(count>1 && count<=65535 && (stride==3 || stride==4));
        std::vector<s16> keys(count*stride);
        assert(fread(keys.data(),sizeof(s16),keys.size(),stdin)==keys.size());
        for(int i=-2;i<=int(frames)*2+2;++i) compare(i*0.5f,stride,count,keys.data());
        ++tracks;
    }
    if(tracks) printf("%llu disc rotation samples from %u tracks matched bit for bit\n",tested,tracks);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--iso', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        cpp = Path(temp) / 'joint.cpp'
        exe = Path(temp) / 'joint'
        cpp.write_text(source())
        subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-O2', '-ffp-contract=off',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', str(cpp), '-o', str(exe)], check=True)
        tracks = b''.join(rotation_tracks(args.iso)) if args.iso else b''
        if args.iso and not tracks:
            raise ValueError('no rotation tracks in disc')
        subprocess.run([str(exe)], input=tracks, check=True)


if __name__ == '__main__':
    main()
