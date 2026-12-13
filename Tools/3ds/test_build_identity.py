#!/usr/bin/env python3
"""Beta 03 F2: the game's build code (runtime/build_identity.hpp) equals build_identity.py's.

Compiles codeHash with the host compiler, hashes random word arrays both ways, and checks the
ELF image reader on a two-segment synthetic ELF (page padding read as zeros, __exidx_start end).
"""
import os, random, struct, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / 'Tools/3ds'))
import build_identity as bi

def cpp_hashes(cases):
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / 't.cpp'; exe = Path(d) / 't'
        src.write_text('#include "build_identity.hpp"\n#include <cstdio>\n#include <vector>\n'
                       'int main(){unsigned n;while(std::scanf("%u",&n)==1){std::vector<std::uint32_t> w(n);'
                       'for(auto& x:w)std::scanf("%u",&x);char t[17];'
                       'dusk::native::build_identity::codeText(dusk::native::build_identity::codeHash(w.data(),n),t);std::puts(t);}}\n')
        subprocess.run(['clang++', '-std=c++20', '-Wall', '-Werror', '-I', str(root / 'Source/platforms/3ds/runtime'), str(src), '-o', str(exe)], check=True)
        text = ''.join(f'{len(c)} ' + ' '.join(map(str, c)) + '\n' for c in cases)
        return subprocess.run([str(exe)], input=text, capture_output=True, text=True, check=True).stdout.split()

def synthetic_elf():
    text = bytes(range(256)) * 5            # 1280 bytes at 0x100000
    rodata = b'RODATA!!' * 8                # 64 bytes at 0x101000, symbol at 0x101020
    strtab = b'\0__exidx_start\0'
    sym = struct.pack('<IIIBBH', 1, 0x101020, 0, 0, 0, 0)
    symtab = b'\0' * 16 + sym
    ph_off, data_off = 52, 52 + 2 * 32
    text_off = data_off; ro_off = text_off + len(text); st_off = ro_off + len(rodata); str_off = st_off + len(symtab)
    sh_off = str_off + len(strtab)
    hdr = b'\x7fELF\x01\x01\x01' + b'\0' * 9 + struct.pack('<HHIIIIIHHHHHH', 2, 40, 1, 0x100000, ph_off, sh_off, 0, 52, 32, 2, 40, 3, 0)
    ph = struct.pack('<IIIIIIII', 1, text_off, 0x100000, 0x100000, len(text), len(text), 5, 0x1000)
    ph += struct.pack('<IIIIIIII', 1, ro_off, 0x101000, 0x101000, len(rodata), len(rodata), 4, 0x1000)
    sh = b'\0' * 40
    sh += struct.pack('<IIIIIIIIII', 0, 2, 0, 0, st_off, len(symtab), 2, 1, 4, 16)
    sh += struct.pack('<IIIIIIIIII', 0, 3, 0, 0, str_off, len(strtab), 0, 0, 1, 0)
    elf = hdr + ph + text + rodata + symtab + strtab + sh
    want = text + b'\0' * (0x1000 - len(text)) + rodata[:0x20]
    return elf, want

def main():
    rng = random.Random(1203)
    cases = [[], [0], [0xFFFFFFFF], [rng.getrandbits(32) for _ in range(1000)], [rng.getrandbits(32) for _ in range(7)]]
    got = cpp_hashes(cases)
    want = [f'{bi.code_hash(struct.pack(f"<{len(c)}I", *c)):016x}' for c in cases]
    assert got == want, (got, want)
    elf, image = synthetic_elf()
    assert bi.image(elf) == image, 'ELF image differs'
    assert bi.code_hash(image) == bi.code_hash(bi.image(elf))
    print(f'build identity: {len(cases)} word arrays equal in C++ and Python; ELF image reader exact')

if __name__ == '__main__':
    main()
