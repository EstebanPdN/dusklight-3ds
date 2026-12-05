#!/usr/bin/env python3
"""Source gate of I-THR-23: the JKR volume list and DVD file list are only used under their locks.

    python3 -I Tools/3ds/check_jkr_list_locks.py [--root TREE]

JKRFileLoader::sVolumeList and JKRDvdFile::sDvdList are JSUPtrLists that the game thread,
JASTaskThread (archive mounts) and the DVD thread change at the same time on the New 3DS.
An unguarded remove broke the list on the console (JSUPtrList::remove, Faron Woods,
2026-12-04). This gate reads every C++ file under Source/ (not extern/, not tests/) and fails
when any of these rules breaks:

  1. a use of sVolumeList (member access) sits on a line holding JKR_VOLUME_LIST_GUARD(), or
     right after a line that is only JKR_VOLUME_LIST_GUARD();
  2. a use of sDvdList (member access) sits inside DUSK_DVD_LIST(...);
  3. JKR_NOTE_VOLUME_LIST_CHANGE() sits inside the same guarded braces as the change it counts;
  4. a call of getVolumeList() / getDvdList() outside their header has its guard on the same
     or one of the next two lines (the caller walks the list it got);
  6. the volume list lock is a leaf lock: from JKR_VOLUME_LIST_GUARD() to the end of its
     block nothing calls into a loader or a heap (getResource, removeResource, detachResource,
     getNameResource, getGlbResource, alloc/free, new/delete, OSLockMutex), because a heap
     destroys loaders with its own lock held (JKRExpHeap::do_freeAll -> callAllDisposer ->
     a loader's destructor removes it from the list): the lock held across a loader call
     deadlocked case 93 on the console;
  5. the locks exist: lockVolumeList / lockDvdList take an OSMutex that OSInitMutex prepared,
     and JKR_VOLUME_LIST_GUARD() is the RAII guard on the 3DS build.

The tree before the fix (base, 3bfab7b) must fail rule 1 and 2: that is the negative control.
"""
import argparse
import re
import sys
from pathlib import Path

USE_VOLUME = re.compile(r'\bsVolumeList\s*\.')
USE_DVD = re.compile(r'\bsDvdList\s*\.')
GUARD = 'JKR_VOLUME_LIST_GUARD()'
GETTER = re.compile(r'\b(getVolumeList|getDvdList)\s*\(\s*\)')


def non_3ds_blanked(lines):
    """The lines with the #else branch of every `#if defined(DUSK_TARGET_3DS)` blanked: that code
    (the GameCube's walk) is not compiled on the 3DS, where the rules apply."""
    out, stack = [], []  # stack: for each open #if, whether it is a DUSK_TARGET_3DS test and we are in its #else
    for line in lines:
        s = line.strip()
        if s.startswith('#if'):
            stack.append(['DUSK_TARGET_3DS' in s and '!' not in s, False])
        elif s.startswith('#else') and stack:
            stack[-1][1] = True
        elif s.startswith('#endif') and stack:
            stack.pop()
        elif any(three and in_else for three, in_else in stack):
            out.append('')
            continue
        out.append(line)
    return out


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[2])
    o = a.parse_args()
    src = o.root / 'Source'
    files = [p for p in src.rglob('*') if p.suffix in ('.cpp', '.h', '.hpp', '.inc')
             and 'extern' not in p.relative_to(src).parts and 'tests' not in p.relative_to(src).parts]
    broken, checked = [], 0
    for path in sorted(files):
        text = path.read_text(errors='replace')
        if 'sVolumeList' not in text and 'sDvdList' not in text and 'VolumeList()' not in text and 'DvdList()' not in text:
            continue
        rel = path.relative_to(o.root)
        lines = non_3ds_blanked(text.split('\n'))
        header = path.name in ('JKRFileLoader.h', 'JKRDvdFile.h')
        for i, line in enumerate(lines):
            code = line.split('//')[0]
            where = f'{rel}:{i + 1}: {line.strip()}'
            previous = next((lines[k].strip() for k in range(i - 1, -1, -1) if lines[k].strip()), '')
            if USE_VOLUME.search(code):
                checked += 1
                if GUARD not in code and previous != GUARD + ';':
                    broken.append(f'rule 1, volume list used without JKR_VOLUME_LIST_GUARD: {where}')
            if USE_DVD.search(code):
                checked += 1
                if 'DUSK_DVD_LIST(' not in code:
                    broken.append(f'rule 2, DVD list used outside DUSK_DVD_LIST: {where}')
            if 'JKR_NOTE_VOLUME_LIST_CHANGE()' in code and '#define' not in code:
                checked += 1
                if not re.search(r'\{\s*JKR_VOLUME_LIST_GUARD\(\);[^}]*JKR_NOTE_VOLUME_LIST_CHANGE\(\);\s*\}', code):
                    broken.append(f'rule 3, list change counted outside its lock: {where}')
            if GETTER.search(code) and not header:
                checked += 1
                window = ' '.join(lines[i:i + 3])
                if GUARD not in window and 'lockDvdList' not in window:
                    broken.append(f'rule 4, list taken by getter and walked without its lock: {where}')
    # Rule 6: nothing but list operations and comparisons while the volume list lock is held.
    callout = re.compile(r'\b(getResource|removeResource|detachResource|getNameResource|getGlbResource|JKRAlloc\w*|JKRFree\w*|alloc|free|OSLockMutex|OSDisableInterrupts)\s*\(|\bnew\b|\bdelete\b')
    for path in sorted(files):
        text = path.read_text(errors='replace')
        if GUARD not in text:
            continue
        rel = path.relative_to(o.root)
        lines = non_3ds_blanked(text.split('\n'))
        for i, line in enumerate(lines):
            code = line.split('//')[0]
            if GUARD + ';' not in code or '#define' in code:
                continue
            checked += 1
            # The guard's block: from the guard to the brace that closes the block it is in.
            depth, j = 0, i
            rest = code[code.index(GUARD) + len(GUARD) + 1:]
            body = []
            while True:
                piece = rest if j == i else lines[j].split('//')[0]
                end = None
                for k, ch in enumerate(piece):
                    depth += (ch == '{') - (ch == '}')
                    if depth < 0:
                        end = k
                        break
                body.append((j, piece if end is None else piece[:end]))
                if end is not None or j + 1 >= len(lines):
                    break
                j += 1
            for k, piece in body:
                m = callout.search(piece)
                if m:
                    broken.append(f'rule 6, {m.group(0).strip()} called while the volume list lock is held: '
                                  f'{rel}:{k + 1}: {lines[k].strip()}')
    # Rule 5: the locks themselves.
    jk = src / 'libs/JSystem/src/JKernel'
    need = {
        jk / 'JKRFileLoader.cpp': [r'OSInitMutex\(&sVolumeListMutex\)', r'lockVolumeList\(\)\s*\{\s*OSLockMutex\(&sVolumeListMutex\)',
                                   r'unlockVolumeList\(\)\s*\{\s*OSUnlockMutex\(&sVolumeListMutex\)'],
        jk / 'JKRDvdFile.cpp': [r'OSInitMutex\(&sDvdListMutex\)', r'lockDvdList\(\)\s*\{\s*OSLockMutex\(&sDvdListMutex\)',
                                r'unlockDvdList\(\)\s*\{\s*OSUnlockMutex\(&sDvdListMutex\)',
                                r'#define DUSK_DVD_LIST\(statement\) do \{ lockDvdList\(\); statement; unlockDvdList\(\); \} while \(0\)'],
        src / 'libs/JSystem/include/JSystem/JKernel/JKRFileLoader.h': [
            r'JKRVolumeListGuard\(\)\s*\{\s*JKRFileLoader::lockVolumeList\(\);\s*\}',
            r'~JKRVolumeListGuard\(\)\s*\{\s*JKRFileLoader::unlockVolumeList\(\);\s*\}',
            r'#define JKR_VOLUME_LIST_GUARD\(\) JKRVolumeListGuard duskVolumeListGuard'],
    }
    for path, patterns in need.items():
        text = path.read_text(errors='replace') if path.exists() else ''
        for pattern in patterns:
            checked += 1
            if not re.search(pattern, text):
                broken.append(f'rule 5, lock missing in {path.relative_to(o.root)}: /{pattern}/')
    for line in broken:
        print('BROKEN ' + line)
    print(f'JKR list locks (I-THR-23): {checked} checks, {len(broken)} broken')
    return 1 if broken or not checked else 0


if __name__ == '__main__':
    sys.exit(main())
