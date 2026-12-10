"""Report a gpu-hang-NN.bin written by the console GPU guard (gpu_canary_ctru.cpp).

usage: python3 -I gpu_hang_report.py gpu-hang-01.bin [--vertices N]

Chunks: ENTR the silent job's GSP words, REGS the shadow PICA registers (0x300
words), UNIF/UNIW the float uniforms, CMDS the silent command list (decode it
with pica_list_decode.py), JOBS the last GSP jobs (14 words each: eight GSP
words, submitted and completed ticks, event, counted-complete flag), INDX/VERT
the indices and vertices of the draw that ran alone, when one did.

PREG/PUNI/PUNW describe the start of a retained command span. PLST and PICT
hold its list addresses, sizes and bytes. For a non-list stop the span ends
at the last submitted P3D list before the silent job, if its arena survives.
GCTX identifies that list, the stopped job's sequence number and whether this
or the preceding picture used one-draw timing. CMDS is the context list;
CMDR is its RAM view after invalidation. PRAM holds the RAM view of the span
when any of the sampled ranges differ. MEMV records the comparison and each
invalidation's result. REGS/UNIF reflect the last list parsed by the CPU.

PROB records bounded hardware readback: a stopped GPU can leave some blocks
unavailable. Command-list probes can submit FINALIZE; transfer and fill
probes only read registers. Add --span-lists to list every retained P3D job.
"""
import struct, sys
def chunks(data):
    out, i = {}, 0
    while i + 8 <= len(data):
        tag = data[i:i+4].decode('ascii', 'replace'); n = struct.unpack('<I', data[i+4:i+8])[0]
        out[tag] = data[i+8:i+8+n]; i += 8 + n
    return out
def f24(x):
    s, e, m = x >> 23 & 1, x >> 16 & 0x7f, x & 0xffff
    if e == 0 and m == 0: return 0.0
    return (-1) ** s * (1 + m / 65536) * 2 ** (e - 63)
def main():
    c = chunks(open(sys.argv[1], 'rb').read())
    limit = int(sys.argv[sys.argv.index('--vertices') + 1]) if '--vertices' in sys.argv else 12
    print('job', ' '.join('%08x' % w for w in struct.unpack('<8I', c['ENTR'])))
    if 'GCTX' in c:
        single, prior, address, size, truncated, first_job, stopped = words(c['GCTX'])
        print(f'picture: one-draw={single} previous-one-draw={prior}')
        print(f'context: P3D list {address:08x} ({size} bytes); span list table overflow={truncated}; '
              f'first recorded job={first_job}; stopped job={stopped if stopped != 0xffffffff else "unknown"}')
    regs = struct.unpack('<%dI' % (len(c['REGS']) // 4), c['REGS'])
    if 'JOBS' in c:
        jobs = c['JOBS']; count = len(jobs) // 56
        print('last GPU jobs (oldest first; type 1 list, 2 fill, 3 display transfer, 4 texture copy):')
        first = words(c['GCTX'])[5] if 'GCTX' in c else None
        for i in range(count):
            w = struct.unpack_from('<14I', jobs, i * 56)
            submitted, completed = w[8] | w[9] << 32, w[10] | w[11] << 32
            took = '%.2f ms' % ((completed - submitted) / 268111.856) if completed else 'never signalled'
            label = f'  job {first+i} type' if first is not None else '  type'
            print(label + ' %d  %s  %s%s' % (w[0] & 0xff, ' '.join('%08x' % x for x in w[1:7]), took,
                                         '  (counted complete, no event)' if w[13] else ''))
    fmt, hi = regs[0x201], regs[0x202]
    count = (hi >> 28) + 1
    kinds = [((fmt if a < 8 else hi) >> (4 * (a % 8))) & 0xf for a in range(count)]
    sizes = {0: 1, 1: 1, 2: 2, 3: 4}; codes = {0: 'b', 1: 'B', 2: 'h', 3: 'f'}
    stride = regs[0x205] >> 16 & 0xff
    print('vertex format %08x/%08x: %d attributes, stride %d, indices %d' % (fmt, hi, count, stride, regs[0x228]))
    print('units %x  ' % (regs[0x80] & 7) + '  '.join('tex%d %dx%d type %d param %08x lod %08x' % (u, regs[d] >> 16, regs[d] & 0xffff, regs[t], regs[p], regs[l])
          for u, (d, p, l, t) in enumerate(((0x82, 0x83, 0x84, 0x8e), (0x92, 0x93, 0x94, 0x96), (0x9a, 0x9b, 0x9c, 0x9e))) if regs[0x80] >> u & 1))
    if 'UNIF' in c:
        uniform_words = struct.unpack('<384I', c['UNIF']); stored = c.get('UNIW', bytes(96))
        for i in range(96):
            if not stored[i]: continue
            w = uniform_words[4*i:4*i+4]
            if stored[i] == 4: v = [struct.unpack('<f', struct.pack('<I', x))[0] for x in reversed(w)]
            else:
                raw = (w[0] << 64) | (w[1] << 32) | w[2]; v = [f24((raw >> (24 * k)) & 0xffffff) for k in (0, 1, 2, 3)]
            print('  u[%2d] = %s' % (i, ' '.join('%12.5g' % x for x in v)))
    if 'INDX' in c:
        idx = struct.unpack('<%dH' % (len(c['INDX']) // 2), c['INDX'])
        print('indices %d, highest %d, first %s' % (len(idx), max(idx), idx[:12]))
    if 'VERT' in c and stride:
        v = c['VERT']; n = len(v) // stride; print('vertices', n)
        lo = [1e30] * 3; hi3 = [-1e30] * 3; bad = 0
        for i in range(n):
            at = i * stride; row = []
            for k in kinds:
                size, comps = sizes[k & 3], (k >> 2) + 1
                at = (at + size - 1) // size * size
                row.append(struct.unpack_from('<%d%s' % (comps, codes[k & 3]), v, at)); at += size * comps
            pos = row[0][:3]
            if any(x != x or abs(x) > 1e30 for x in pos): bad += 1
            else:
                for a in range(3): lo[a] = min(lo[a], pos[a]); hi3[a] = max(hi3[a], pos[a])
            if i < limit: print('  %4d %s' % (i, row))
        print('position bounds', lo, hi3, 'non-finite', bad)
def words(data):
    return list(struct.unpack('<%dI' % (len(data) // 4), data[:len(data) // 4 * 4]))
def replay(regs, lst, on_draw):
    i = 0
    while i + 1 < len(lst):
        p, h = lst[i], lst[i + 1]; reg, mask, extra = h & 0xffff, h >> 16 & 15, h >> 20 & 255
        if i + 2 + extra > len(lst): break
        bits = sum(0xff << (8 * b) for b in range(4) if mask >> b & 1)
        for k, value in enumerate([p] + lst[i + 2:i + 2 + extra]):
            at = reg + k if h >> 31 else reg
            if at < len(regs):
                regs[at] = regs[at] & ~bits | value & bits
                if at in (0x22e, 0x22f) and value & bits & 1: on_draw(regs, at)
        i += 2 + extra; i += i & 1
def span_report(c):
    if 'PREG' not in c or 'PLST' not in c: return None
    is_list = words(c['ENTR'])[0] & 255 == 1
    context = 'silent list' if is_list else 'last submitted P3D list before the silent job'
    regs = words(c['PREG']); table = words(c['PLST']); count = table[0]
    lists = [(table[2 + 2 * i], table[3 + 2 * i]) for i in range(count)]
    pict = c.get('PICT', b''); base = lists[0][0]
    print(f'span: {count} list(s) from {base:08x} through the {context}; start state in PREG')
    draws = []
    for n, (address, size) in enumerate(lists):
        chunk = pict[address - base:address - base + size]
        if len(chunk) != size: print('  list %d at %08x: words missing from PICT' % (n + 1, address)); continue
        list_draws = []
        def on_draw(r, trigger):
            list_draws.append((r[0x203], r[0x227], r[0x228], r[0x2ba] & 0xffff, r[0x2b0] & 0xffff, r[0x2b1], r[0x80],
                                     [(r[0x82] >> 16, r[0x82] & 0xffff, r[0x8e], r[0x85] << 3), (r[0x92] >> 16, r[0x92] & 0xffff, r[0x96], r[0x95] << 3),
                                      (r[0x9a] >> 16, r[0x9a] & 0xffff, r[0x9e], r[0x9d] << 3)]))
        replay(regs, words(chunk), on_draw)
        if '--span-lists' in sys.argv:
            print(f'  list {n+1}: {address:08x} {size:6d} bytes {len(list_draws):3d} draws')
        if n == count - 1:
            draws = list_draws
    print(f'draws of the {context} (registers they ran with):')
    for n, (vb, ib, count_, entry, bools, ints, units, tex) in enumerate(draws):
        print('  draw %d: attribute buffer 0 %08x index %08x count %d entry %d bools %04x i0 %06x units %x %s' % (
            n + 1, vb, ib, count_, entry, bools, ints & 0xffffff, units & 7,
            ' '.join('t%d %dx%d type %d @%08x' % (u, w, h, t, a) for u, (w, h, t, a) in enumerate(tex) if units >> u & 1)))
    return draws
def probe_report(c, draws):
    if 'PROB' not in c: return
    w = words(c['PROB']); flags, sent, waited, blocks = w[:4]
    kind = flags >> 8 or 1  # Older records only probed P3D.
    print(f'probe for GX type {kind}: tried=%d helper=%d registers-read=%d sent=%d answered=%d GSP result %d after %d ms' % (
        flags & 1, flags >> 1 & 1, flags >> 2 & 1, flags >> 3 & 1, flags >> 4 & 1, struct.unpack('<i', struct.pack('<I', sent))[0], waited))
    meta = [w[4 + 3 * b:7 + 3 * b] for b in range(blocks)]; data = w[4 + 3 * blocks:]; at = 0; regs = {}
    for offset, count, result in meta:
        block = data[at:at + count]; at += count
        print('  block %06x x%d result %d: %s' % (offset, count, struct.unpack('<i', struct.pack('<I', result))[0], ' '.join('%08x' % x for x in block)))
        if result >= 0x80000000:
            continue
        if offset == 0x400000 and count >= 14:
            busy = block[13]
            print(f'    busy: P3D={busy >> 31} PPF={busy >> 30 & 1} '
                  f'PSC0={busy >> 26 & 1} PSC1={busy >> 27 & 1}; '
                  f'fill controls={block[7]:08x}/{block[11]:08x}')
        if offset == 0x400c00 and count >= 7:
            print(f'    transfer {block[0] << 3:08x} -> {block[1] << 3:08x}; '
                  f'trigger={block[6] & 1} finished={block[6] >> 8 & 1}')
        if offset >= 0x401000:
            for k, x in enumerate(block): regs[(offset - 0x401000) // 4 + k] = x
    if draws and all(r in regs for r in (0x203, 0x227, 0x228)):
        match = [n + 1 for n, d in enumerate(draws) if (d[0], d[1], d[2]) == (regs[0x203], regs[0x227], regs[0x228])]
        print('  the PICA held attribute buffer 0 %08x index %08x count %d: %s' % (regs[0x203], regs[0x227], regs[0x228],
              'draw %s of the context list' % match if match else 'no matching draw of the context list'))
def memory_report(c):
    if 'MEMV' not in c: return
    w = words(c['MEMV']); n = w[0]; kinds = {0: 'list', 1: 'indices', 2: 'vertices', 3: 'prior lists'}
    print('memory, CPU view against RAM after an invalidate:')
    for i in range(n):
        address, size, kind, draw, before, after, result = w[1 + 7 * i:8 + 7 * i]
        result = struct.unpack('<i', struct.pack('<I', result))[0]
        comparison = 'unverified' if result < 0 else 'DIFFERS' if before != after else 'same'
        print('  %-11s draw %d %08x %6d bytes: %s (invalidate result %d)' % (
            kinds.get(kind, kind), draw, address, size, comparison, result))
    if 'CMDR' in c and 'CMDS' in c and c['CMDR'] != c['CMDS']:
        a, b = words(c['CMDS']), words(c['CMDR'])
        diff = [i for i in range(min(len(a), len(b))) if a[i] != b[i]]
        print('  list words that RAM held differently: %d, first at word %d (byte %#x): CPU %08x RAM %08x' % (len(diff), diff[0], diff[0] * 4, a[diff[0]], b[diff[0]]))
def report_new(path):
    c = chunks(open(path, 'rb').read())
    draws = span_report(c)
    probe_report(c, draws)
    memory_report(c)
if __name__ == '__main__':
    main()
    report_new(sys.argv[1])
