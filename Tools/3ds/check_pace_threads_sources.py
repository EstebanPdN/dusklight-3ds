#!/usr/bin/env python3
"""Source gate of the pace and thread invariants (docs/INVARIANTS.md, protocol item P22).

Each check names its row. It fails when a statement the invariant rests on is
gone, moved out of order, or a new site of a guarded kind appears that is not
in the judged lists below (add it there with the reason after reading it).

  I-PACE-7   fpcM_Management paints only on the painting tick with the paint's
             presentation frames, advances the fader on the other ticks, and
             enters the lists only on the drawing tick with the draw frames;
             the picture loop sets the roles in the order the host test runs.
  I-PACE-8   every logic tick runs the play scene's draw-phase logic once
             (dScnPly_Draw on the drawing tick, dScnPly_LogicOnlyDraw on the
             others), after deletions, creations and executes; deletion
             removes the actor's colliders first.
  I-PACE-9   the only depth peeks are the painting tick's (dComIfGd_peekZdata).
  I-PACE-10  the curtain freezes the fader only while warming; the release
             asks for the timing reset; the reset precedes the tick choice.
  I-LOAD-12  the hold's decision is CurtainLoadHold (host-tested); the overlap
             asks only in its fade-out wait.
  I-THR-4    the heap's mutators, process deletion and creation and vertex
             rewrites sync the worker, or (Alpha 33 heappublish, archiveretire,
             markretire) leave the memory untouched until the worker cannot
             read it; the picture's close syncs always. Negative controls:
             THR4_MUTANTS.
  I-THR-14   no wait or join result is judged with R_SUCCEEDED/R_FAILED (the
             kernel's timeout 0x09401BFE passes them); no join through
             libctru's finished flag before a threadFree.
  I-THR-16   the mixer leaves core 2 only for a core whose thread ran beside
             the caller.
  I-THR-17   DVD completion is an atomic release store after the result is
             taken; sync() is an acquire load.
  I-THR-19   a thread's kernel handle is taken before the signal that lets it end.
  I-THR-20   session_record.hpp: the first final record claims the session and
             publishes its text before a bounded wait for the lock; the writer
             checks the flag under the lock and writes a final record published
             during its own write again; the GPU guard uses it for every record.
"""
import functools
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'
failures = []
passed = []


@functools.lru_cache(maxsize=None)
def read(rel):
    return (SRC / rel).read_text(errors='replace')


def check(row, ok, what):
    (passed if ok else failures).append(f'{row}: {what}')


def body(text, signature):
    """The function after the first match of `signature` (regex), up to its closing brace
    in column 0 (the sources close every function there; brace counting fails on the
    #if/#else branches and IF_DUSK_BLOCK macros of the game code)."""
    m = re.search(signature, text)
    if not m:
        return None
    end = text.find('\n}', m.end())
    return None if end < 0 else text[m.end() - 1:end + 2]


def ordered(text, needles):
    """True when each needle occurs, in this order (first occurrence after the previous)."""
    at = 0
    for needle in needles:
        found = text.find(needle, at)
        if found < 0:
            return False
        at = found + len(needle)
    return True


@functools.lru_cache(maxsize=None)
def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


@functools.lru_cache(maxsize=None)
def runtime_paths():
    """Every 3DS runtime, game and JSystem source outside the host tests, relative to Source/."""
    files = [p for p in (SRC / 'platforms/3ds').rglob('*') if p.suffix in ('.cpp', '.hpp', '.h', '.c') and 'tests' not in p.parts]
    files += [p for base in ('src', 'libs/JSystem/src', 'libs/JSystem/include', 'include') for p in (SRC / base).rglob('*')
              if p.suffix in ('.cpp', '.h', '.hpp')]
    return tuple(sorted({str(p.relative_to(SRC)) for p in files}))


@functools.lru_cache(maxsize=None)
def matches(pattern, text):
    return len(re.findall(pattern, strip_comments(text)))


def sites(read_rel, pattern):
    """Relative paths (one entry per match) of `pattern` in the runtime sources, comments stripped."""
    found = []
    for rel in runtime_paths():
        found += [rel] * matches(pattern, read_rel(rel))
    return found


def thr4_checks(read_rel):
    """I-THR-4 (docs/INVARIANTS.md): the GX worker never reads memory the game thread is changing.

    Since Alpha 33 a site either syncs the worker first (as before), or, behind a
    More switch, leaves the memory untouched until a point where the worker
    provably reads nothing of it: a fresh child heap joins the tree under the
    tree lock the worker's walk takes; archive blocks and due ground marks are
    released at the next picture's start, after the previous picture's close
    drained the queue and before the next painter can begin an overlap."""
    out = []

    def check(ok, what):
        out.append((bool(ok), what))

    heap = read_rel('libs/JSystem/src/JKernel/JKRHeap.cpp')
    overlap_hpp = read_rel('platforms/3ds/runtime/gx_heap_overlap.hpp')
    worker = read_rel('platforms/3ds/runtime/gx_worker_ctru.cpp')
    worker_hpp = read_rel('platforms/3ds/runtime/gx_worker.hpp')
    startup = read_rel('platforms/3ds/runtime/game_startup.cpp')
    exp_heap = read_rel('libs/JSystem/src/JKernel/JKRExpHeap.cpp')
    archive = read_rel('libs/JSystem/src/JKernel/JKRArchivePub.cpp')
    manager = read_rel('src/f_pc/f_pc_manager.cpp')
    deletor = read_rel('src/f_pc/f_pc_deletor.cpp')
    model = read_rel('libs/JSystem/src/J3DGraphAnimator/J3DModel.cpp')
    management = body(manager, r'void fpcM_Management\(fpcM_ManagementFunc i_preExecuteFn, fpcM_ManagementFunc i_postExecuteFn\) \{')

    # The heap's sync: every DUSK_HEAP_MUTATION reaches gxOverlapSync(1) (the worker's hook, traced or not) or
    # syncGxOverlap(1) (no hook: the same call the macro made before Alpha 33).
    check(re.search(r'#define DUSK_HEAP_MUTATION\(operation, block\) do \{ \(void\)__atomic_fetch_add\(&duskNativeHeapEpoch, 1, __ATOMIC_RELAXED\); \\\n'
                    r'\s*dusk::native::syncGxHeapOverlap\(\{dusk::native::HeapMutation::operation, this, block, __builtin_return_address\(0\)\}\); \} while \(0\)', heap)
          is not None, 'DUSK_HEAP_MUTATION(operation, block) ends the array proofs (epoch) and syncs through syncGxHeapOverlap')
    sync_heap = body(overlap_hpp, r'inline void syncGxHeapOverlap\(const HeapOverlapSite& site\)\{')
    check(sync_heap is not None and re.fullmatch(r'\{\s*if\(const auto hook=gxHeapOverlapHook\)hook\(site\);\s*else syncGxOverlap\(1\);\s*\}',
                                                 strip_comments(sync_heap)) is not None,
          'syncGxHeapOverlap calls the heap hook, else syncGxOverlap(1)')
    report = body(worker, r'void reportHeapOverlap\(const HeapOverlapSite& site\)\{')
    report_code = strip_comments(report or '')
    check(report is not None and 'if(!trace){gxOverlapSync(1);return;}' in report_code and report_code.count('gxOverlapSync(1);') == 2
          and report_code.count('return') == 1 and ordered(report_code, ['if(!trace){gxOverlapSync(1);return;}', 'gxOverlapSync(1);', 'OSReport(']),
          'the heap hook (reportHeapOverlap) syncs with reason 1 on its traced and untraced paths')
    check(sites(read_rel, r'\bgxHeapOverlapHook\s*=(?!=)') == ['platforms/3ds/runtime/gx_worker_ctru.cpp']
          and 'gxHeapOverlapHook=reportHeapOverlap;' in worker, 'the heap hook is set only to reportHeapOverlap')

    # The mutators.
    for sig, name, op, first in ((r'void JKRHeap::free\(void\* ptr\) \{', 'free', 'free, ptr', 'do_free(ptr);'),
                                 (r'void JKRHeap::freeTail\(\) \{', 'freeTail', 'freeTail, nullptr', 'do_freeTail();'),
                                 (r's32 JKRHeap::resize\(void\* ptr, u32 size\) \{', 'resize', 'resize, ptr', 'do_resize(ptr, size);'),
                                 (r'void JKRHeap::destroy\(\) \{', 'destroy', 'destroy, nullptr', 'do_destroy();')):
        b = strip_comments(body(heap, sig) or '')
        mark = f'DUSK_HEAP_MUTATION({op});'
        check(b.count(mark) == 1 and b.count('do_') == 1 and ordered(b, [mark, first]),
              f'JKRHeap::{name} syncs the worker before the memory changes')
    b = strip_comments(body(heap, r'void JKRHeap::freeAll\(\) \{') or '')
    check(re.search(r'#if defined\(DUSK_TARGET_3DS\)\s*if \(this == duskNativeWorkerBlindHeap\) \{\s*'
                    r'\(void\)__atomic_fetch_add\(&duskNativeHeapEpoch, 1, __ATOMIC_RELAXED\);\s*do_freeAll\(\);\s*return;\s*\}\s*#endif\s*'
                    r'DUSK_HEAP_MUTATION\(freeAll, nullptr\);\s*do_freeAll\(\);\s*\}$', b) is not None,
          'JKRHeap::freeAll syncs the worker before the memory changes (except the named worker-blind heap, by design)')
    dtor = strip_comments(body(heap, r'JKRHeap::~JKRHeap\(\) \{') or '')
    check(ordered(dtor, ['syncGxHeapOverlap({dusk::native::HeapMutation::detach, this, nullptr, __builtin_return_address(0)});',
                         'HeapTreeLock tree;', 'mChildTree.getParent()->removeChild(&mChildTree);']),
          'JKRHeap::~JKRHeap syncs the worker, then leaves the tree under the tree lock')

    # A heap joins the tree: after a sync, or (heappublish) fully built, under the tree lock the worker's walk takes.
    ctor = strip_comments(body(heap, r'JKRHeap::JKRHeap\(void\* data, u32 size, JKRHeap\* parent, bool errorFlag, bool deferPublication\)[^{]*\{') or '')
    check(re.search(r'#if defined\(DUSK_TARGET_3DS\)\s*if \(!deferPublication\) \{\s*dusk::native::syncGxHeapOverlap\(\{dusk::native::HeapMutation::attach, this, data, '
                    r'__builtin_return_address\(0\)\}\);\s*publishChildHeap\(parent\);\s*\}\s*#else', ctor) is not None
          and 'appendChild(' not in ctor and ctor.count('publishChildHeap(parent);') == 2,
          'a heap joins the tree after a sync unless its publication is deferred')
    publish = strip_comments(body(heap, r'void JKRHeap::publishChildHeap\(JKRHeap\* parent\) \{') or '')
    check(ordered(publish, ['#if defined(DUSK_TARGET_3DS)', 'HeapTreeLock tree;', '#endif', 'parent->mChildTree.appendChild(&mChildTree);']),
          'publishChildHeap appends the heap under the tree lock')
    check(sites(read_rel, r'\bappendChild\(&mChildTree\)') == ['libs/JSystem/src/JKernel/JKRHeap.cpp'],
          'publishChildHeap is the only place a heap joins the tree')
    readers_locked = all(re.search(r'^\{\s*#if defined\(DUSK_TARGET_3DS\)\s*HeapTreeLock tree;\s*#endif', strip_comments(body(heap, sig) or '')) is not None
                         for sig in (r'JKRHeap\* JKRHeap::findFromRoot\(void\* ptr\) \{', r'JKRHeap\* JKRHeap::find\(void\* memory\) const \{',
                                     r'JKRHeap\* JKRHeap::findAllHeap\(void\* ptr\) const \{'))
    recursion = strip_comments(body(heap, r'JKRHeap\* JKRHeap::findInHeapTree\(void\* memory\) const \{') or '') + \
        strip_comments(body(heap, r'JKRHeap\* JKRHeap::findInAllHeaps\(void\* ptr\) const \{') or '')
    check(readers_locked and recursion and 'HeapTreeLock' not in recursion and not re.search(r'->find(?:AllHeap)?\(', recursion),
          'the tree walks (findFromRoot, find, findAllHeap: the worker\'s array proofs) hold the tree lock for the whole walk')
    create = strip_comments(body(exp_heap, r'JKRExpHeap\* JKRExpHeap::create\(u32 size, JKRHeap\* parent, bool errorFlag\) \{') or '')
    check(ordered(create, ['u8* memory = (u8*)JKRAllocFromHeap(parent, alignedSize, 0x10);',
                           'const bool deferPublication = dusk::native::publishFreshHeapWithoutGxDrain();',
                           'JKRExpHeap(dataPtr, alignedSize - expHeapSize, parent, errorFlag, deferPublication);',
                           'newHeap->field_0x6e = false;', 'if (deferPublication) newHeap->publishChildHeap(parent);', 'return newHeap;'])
          and sites(read_rel, r'publishFreshHeapWithoutGxDrain\(\)') == ['libs/JSystem/src/JKernel/JKRExpHeap.cpp', 'platforms/3ds/runtime/gx_heap_overlap.hpp']
          and sites(read_rel, r'errorFlag, deferPublication\)') == ['libs/JSystem/src/JKernel/JKRExpHeap.cpp'] * 2
          and sites(read_rel, r'\bpublishChildHeap\(') == ['libs/JSystem/include/JSystem/JKernel/JKRHeap.h', 'libs/JSystem/src/JKernel/JKRExpHeap.cpp']
          + ['libs/JSystem/src/JKernel/JKRHeap.cpp'] * 3,
          'a deferred heap is published only by JKRExpHeap::create, from a fresh block, once its allocator is built')
    admit = strip_comments(body(worker, r'bool admitFreshHeapPublication\(\)\{') or '')
    check(admit.startswith('{\n    if(!onOverlappingGameThread()||!features::on(features::More::heapPublish))return false;')
          and sites(read_rel, r'\bgxFreshHeapPublicationHook\s*=(?!=)') == ['platforms/3ds/runtime/gx_worker_ctru.cpp']
          and 'gxFreshHeapPublicationHook=admitFreshHeapPublication;' in worker,
          'publication without a sync only on the overlapping game thread, behind heappublish')

    # Archive blocks (archiveretire): a cleared entry is either freed (JKRHeap::free syncs) or kept alive, unchanged,
    # until collectGxArchiveRetirements frees it through JKRHeap::free.
    check(re.search(r'#if defined\(DUSK_TARGET_3DS\)\s*if \(!dusk::native::retireArchiveBlock\(mHeap, JKAR_DATA\(fileEntry\)\)\)\s*#endif\s*'
                    r'JKRFreeToHeap\(mHeap, JKAR_DATA\(fileEntry\)\);', archive) is not None
          and sites(read_rel, r'\bretireArchiveBlock\(') == ['libs/JSystem/src/JKernel/JKRArchivePub.cpp', 'platforms/3ds/runtime/gx_heap_overlap.hpp'],
          'an archive block is freed unless it is retired (removeResourceAll, the only retirement site)')
    queue_retire = strip_comments(body(startup, r'bool queueArchiveRetirement\(JKRHeap\* heap,void\* block\)\{') or '')
    collect = strip_comments(body(startup, r'void collectGxArchiveRetirements\(\)\{') or '')
    check(queue_retire.startswith('{\n    if(!gxGameThreadOverlap()||!features::on(features::More::archiveRetire)||!heap||!block)return false;')
          and 'free(' not in queue_retire and 'retiredArchiveBlocks[retiredArchiveCount++]={heap,block};' in queue_retire
          and sites(read_rel, r'\bgxArchiveRetirementHook\s*=(?!=)') == ['platforms/3ds/runtime/game_startup.cpp']
          and 'gxArchiveRetirementHook=queueArchiveRetirement;' in startup
          and 'heap->free(block);' in collect and collect.count('free(') == 1,
          'a retired archive block is only recorded, and released later through JKRHeap::free')

    # Process deletion and creation.
    check(management is not None
          and re.search(r'#if defined\(DUSK_TARGET_3DS\)\s*fpcDt_HandleWithNativeGx\(\);\s*#else\s*fpcDt_Handler\(\);\s*#endif', management) is not None
          and re.search(r'if \(g_fpcCtTg_Queue\.mSize != 0\) dusk::native::syncGxOverlap\(3\);\s*#endif\s*if \(!fpcCt_Handler\(\)\)', management) is not None,
          'process deletion goes through fpcDt_HandleWithNativeGx; creation syncs first when one is pending')
    handle = strip_comments(body(deletor, r'void fpcDt_HandleWithNativeGx\(\)\{') or '')
    tail = re.search(r'\n    if\(g_fpcDtTg_Queue\.mSize\)dusk::native::syncGxOverlap\(2\);\n    fpcDt_Handler\(\);\n\}$', handle)
    early = handle[:tail.start()] if tail else ''
    check(tail is not None and early.startswith('{\n    using namespace dusk::native;\n    if(g_fpcDtTg_Queue.mSize&&features::on(features::More::markRetire)&&gxGameThreadOverlap()){')
          and not re.search(r'\b(?:fpcDt_Handler|fpcDtTg_Do|fpcDt_deleteMethod|fpcBs_Delete|JKRFree\w*|free|delete)\b', early)
          and early.count('return;') == 1 and 'while(node&&isMark(deleteTag(node)))node=node->mpNextNode;' in early
          and 'else {timer=gxRetiredMark;hasRetiredMarks=true;}' in early,
          'process deletion syncs first when one is pending; only a queue of ground marks is left undeleted (markretire)')
    check(sites(read_rel, r'(?<!void )\bfpcDt_Handler\(\)') == ['src/f_pc/f_pc_deletor.cpp', 'src/f_pc/f_pc_manager.cpp']
          and sites(read_rel, r'\bfpcDtTg_Do\b') == ['include/f_pc/f_pc_delete_tag.h', 'src/f_pc/f_pc_delete_tag.cpp', 'src/f_pc/f_pc_deletor.cpp',
                                                     'src/f_pc/f_pc_deletor.cpp'],
          'deletions run only in fpcDt_Handler and fpcDt_CollectMarksAfterGpu')

    # Released past the fence: the collectors run at the picture's start (after the previous close drained the
    # queue, before this picture's painter can begin an overlap) and at shutdown after the worker stopped.
    loop_order = ['previousTicks=ticks;', 'gxworker::queue().sync(gxworker::SyncCause::frameEnd,workerFinishBudget);']
    check(re.search(r'\n\s*gxworker::queue\(\)\.sync\(gxworker::SyncCause::frameEnd,workerFinishBudget\);', startup) is not None
          and ordered(startup, loop_order),
          "the picture's close syncs unconditionally after its ticks")
    sync_at = worker_hpp.find('    void sync(SyncCause cause=SyncCause::other,unsigned finishBudgetMicroseconds=0){')
    sync = strip_comments(worker_hpp[sync_at:worker_hpp.find('\n    }', sync_at) + 6]) if sync_at >= 0 else ''
    check(re.search(r'if\(owned_\.load\(std::memory_order_relaxed\)&&!consuming\(\)\)\[\[unlikely\]\]\{\s*'
                    r'if\(cause==SyncCause::frameEnd&&finishBudgetMicroseconds\)waitForPictureWorker\(finishBudgetMicroseconds\);\s*drain\(cause\);\s*\}', sync)
          is not None and sync.count('return') == 0,
          "the close's finish budget only waits for the worker before the drain (Queue::sync drains every time)")
    check(ordered(startup, ['const bool lockPicture=', 'if(!platformBeginGpuFrame(', 'collectGxArchiveRetirements();', 'fpcDt_CollectMarksAfterGpu();',
                            'for(unsigned tick=0;tick<ticks;++tick){', 'fapGm_Execute();', *loop_order])
          and ordered(startup, ['reportGxWorker(true);stopGxWorker();', 'platformCompleteGpu(', 'collectGxArchiveRetirements();', 'fpcDt_CollectMarksAfterGpu();'])
          and sites(read_rel, r'(?<!void )\bcollectGxArchiveRetirements\(\);') == ['platforms/3ds/runtime/game_startup.cpp'] * 2
          and sites(read_rel, r'(?<!void )\bfpcDt_CollectMarksAfterGpu\(\);') == ['platforms/3ds/runtime/game_startup.cpp'] * 2,
          'retired blocks and marks are released only at the picture start before its ticks, and at shutdown after the worker stopped')
    check(sites(read_rel, r'\.beginOverlap\(\)') == ['platforms/3ds/runtime/game_startup.cpp']
          and 'overlap=queue.beginOverlap();' in (body(startup, r'void painterDoneBody\(\)\{') or ''),
          'an overlap begins only at the painter\'s end (painterDoneBody, inside a tick)')

    # Vertex rewrites and the hook's pass-through rule (unchanged since Alpha 15).
    check(re.search(r'if \(calcWaitMode != dNativeLogic::On \|\| !first\) \{\s*dusk::native::syncGxOverlap\(4\);', model) is not None,
          'a model calc that rewrites vertex arrays syncs (except its first calc after the painter in calcwait=on: the other array of the pair)')
    check('if(!queue.overlapping()||!threadRunning||OSGetCurrentThread()!=gameRecord||gxworker::Queue::consuming())return;' in worker,
          'gxOverlapSync passes through only off the game thread, without overlap, or while drawing a queued shape')
    return out


# Negative controls: each mutant breaks one statement the I-THR-4 proof rests on and must fail a check.
THR4_MUTANTS = (
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    DUSK_HEAP_MUTATION(free, ptr);\n    do_free(ptr);', '    do_free(ptr);\n    DUSK_HEAP_MUTATION(free, ptr);'),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    DUSK_HEAP_MUTATION(freeTail, nullptr);\n', ''),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    DUSK_HEAP_MUTATION(freeAll, nullptr);\n', ''),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    if (this == duskNativeWorkerBlindHeap) {', '    if (this != nullptr) {'),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    DUSK_HEAP_MUTATION(resize, ptr);\n', ''),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    dusk::native::syncGxHeapOverlap({dusk::native::HeapMutation::operation', '    (void)({dusk::native::HeapMutation::operation'),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '            dusk::native::syncGxHeapOverlap({dusk::native::HeapMutation::attach, this, data, __builtin_return_address(0)});\n', ''),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', '    dusk::native::syncGxHeapOverlap({dusk::native::HeapMutation::detach, this, nullptr, __builtin_return_address(0)});\n', ''),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', 'void JKRHeap::publishChildHeap(JKRHeap* parent) {\n#if defined(DUSK_TARGET_3DS)\n    HeapTreeLock tree;\n',
     'void JKRHeap::publishChildHeap(JKRHeap* parent) {\n#if defined(DUSK_TARGET_3DS)\n'),
    ('libs/JSystem/src/JKernel/JKRHeap.cpp', 'JKRHeap* JKRHeap::find(void* memory) const {\n#if defined(DUSK_TARGET_3DS)\n    HeapTreeLock tree;\n',
     'JKRHeap* JKRHeap::find(void* memory) const {\n#if defined(DUSK_TARGET_3DS)\n'),
    ('libs/JSystem/src/JKernel/JKRExpHeap.cpp', '    newHeap->field_0x6e = false;\n#if defined(DUSK_TARGET_3DS)\n    if (deferPublication) newHeap->publishChildHeap(parent);\n#endif\n',
     '#if defined(DUSK_TARGET_3DS)\n    if (deferPublication) newHeap->publishChildHeap(parent);\n#endif\n    newHeap->field_0x6e = false;\n'),
    ('platforms/3ds/runtime/gx_heap_overlap.hpp', '    else syncGxOverlap(1);', ''),
    ('platforms/3ds/runtime/gx_worker_ctru.cpp', '    if(!trace){gxOverlapSync(1);return;}', '    if(!trace)return;'),
    ('platforms/3ds/runtime/gx_worker_ctru.cpp', '    if(!onOverlappingGameThread()||!features::on(features::More::heapPublish))return false;',
     '    if(!features::on(features::More::heapPublish))return false;'),
    ('libs/JSystem/src/JKernel/JKRArchivePub.cpp', '                if (!dusk::native::retireArchiveBlock(mHeap, JKAR_DATA(fileEntry)))\n',
     '                dusk::native::retireArchiveBlock(mHeap, JKAR_DATA(fileEntry));\n'),
    ('platforms/3ds/runtime/game_startup.cpp', '    retiredArchiveBlocks[retiredArchiveCount++]={heap,block};', '    heap->free(block);retiredArchiveBlocks[retiredArchiveCount++]={heap,block};'),
    ('src/f_pc/f_pc_deletor.cpp', '    if(g_fpcDtTg_Queue.mSize)dusk::native::syncGxOverlap(2);\n', ''),
    ('src/f_pc/f_pc_deletor.cpp', '                else {timer=gxRetiredMark;hasRetiredMarks=true;}', '                else {fpcDt_Handler();}'),
    ('src/f_pc/f_pc_deletor.cpp', '        while(node&&isMark(deleteTag(node)))node=node->mpNextNode;\n', ''),
    ('src/f_pc/f_pc_manager.cpp', '                fpcDt_HandleWithNativeGx();', '                fpcDt_Handler();'),
    ('src/f_pc/f_pc_manager.cpp', '            if (g_fpcCtTg_Queue.mSize != 0) dusk::native::syncGxOverlap(3);\n', ''),
    ('platforms/3ds/runtime/game_startup.cpp', '            collectGxArchiveRetirements();\n            fpcDt_CollectMarksAfterGpu();\n', ''),
    ('platforms/3ds/runtime/game_startup.cpp', '            previousTicks=ticks;\n', '            previousTicks=ticks;\n            fpcDt_CollectMarksAfterGpu();\n'),
    ('platforms/3ds/runtime/game_startup.cpp', '            gxworker::queue().sync(gxworker::SyncCause::frameEnd,workerFinishBudget);\n',
     '            if(workerFinishBudget)gxworker::queue().sync(gxworker::SyncCause::frameEnd,workerFinishBudget);\n'),
    ('platforms/3ds/runtime/gx_worker.hpp', 'waitForPictureWorker(finishBudgetMicroseconds);\n            drain(cause);',
     'waitForPictureWorker(finishBudgetMicroseconds);\n            else drain(cause);'),
)


def thr4_controls(read_rel):
    """The mutants of THR4_MUTANTS that pass every I-THR-4 check (empty: all caught)."""
    missed = []
    for n, (rel, before, after) in enumerate(THR4_MUTANTS):
        if read_rel(rel).count(before) != 1:
            missed.append(f'#{n} {rel}: anchor not found once')
            continue
        mutated = lambda r, rel=rel, before=before, after=after: read_rel(r).replace(before, after) if r == rel else read_rel(r)
        if all(ok for ok, _ in thr4_checks(mutated)):
            missed.append(f'#{n} {rel}')
    return missed


def main():
    manager = read('src/f_pc/f_pc_manager.cpp')
    management = body(manager, r'void fpcM_Management\(fpcM_ManagementFunc i_preExecuteFn, fpcM_ManagementFunc i_postExecuteFn\) \{')
    startup = read('platforms/3ds/runtime/game_startup.cpp')

    # ---- I-PACE-7 ----
    check('I-PACE-7', management is not None and ordered(management, [
        'if (nativeTickPaints()) {', 'set_presentation_frames(nativePaintTicks());', 'cAPIGph_Painter();',
        'set_presentation_frames(1.0f);', '} else if (JUTFader* fader = mDoGph_gInf_c::getFader()) {', 'fader->advance();']),
        'fpcM_Management paints only on the painting tick, with the paint frames; the other ticks advance the fader')
    check('I-PACE-7', management is not None and ordered(management, [
        'const bool drawTick = nativeTickDraws();', 'if (drawTick &&', 'set_presentation_frames(nativeDrawTicks());',
        'fpcDw_Handler(', 'set_presentation_frames(1.0f);']),
        'fpcM_Management enters the lists only on the drawing tick, with the draw frames')
    check('I-PACE-7', ordered(startup, [
        'const bool lockPicture=', 'if(resetTiming){', 'if(!lockPicture&&picturePace.anchored){', 'const unsigned ticks=lockPicture?',
        'duskNativePaintTicks=float(previousTicks);', 'for(unsigned tick=0;tick<ticks;++tick){', 'duskNativeTickPaint=tick==0;',
        'fapGm_Execute();', 'duskNativeTickPaint=duskNativeTickDraw=true;', 'previousTicks=ticks;']),
        'the picture loop: lock, reset, tick choice, frames, per-tick roles, previousTicks, in this order')

    # ---- I-PACE-8 ----
    check('I-PACE-8', management is not None and ordered(management, [
        'fpcDt_Handler();', 'fpcCt_Handler()', 'fpcEx_Handler(', 'fpcDw_Handler(', 'if (!drawTick && nativeTickLogic()) {',
        'fpcM_DrawIterater(dScnPly_LogicOnlyDraw);']),
        'deletion, creation, execute, then the draw or (ticks that do not draw) the scene logic alone')
    play = read('src/d/d_s_play.cpp')
    draw = body(play, r'static int dScnPly_Draw\(dScnPly_c\* i_this\) \{')
    logic_only = body(play, r'int dScnPly_LogicOnlyDraw\(void\* i_proc, void\*\) \{')
    before = body(play, r'static void dScnPly_DrawLogicBefore\(dScnPly_c\* i_this\) \{')
    for name, b in (('dScnPly_Draw', draw), ('dScnPly_LogicOnlyDraw', logic_only)):
        check('I-PACE-8', b is not None and b.count('dScnPly_DrawLogicBefore(') == 1 and b.count('dScnPly_DrawLogicAfter(') == 1
              and b.index('dScnPly_DrawLogicBefore(') < b.index('dScnPly_DrawLogicAfter('),
              f'{name} runs the draw-phase logic once (before, then after)')
    check('I-PACE-8', before is not None and 'dComIfG_Ccsp()->Move();' in before, 'the collision pass is in that logic')
    check('I-PACE-8', logic_only is not None and 'fpcPause_IsEnable(proc, 2)' in logic_only,
          'the logic-only pass keeps the draw pause test of fpcDw_Execute')
    actor = read('src/f_op/f_op_actor.cpp')
    delete = body(actor, r'static int fopAc_Delete\(void\* i_this\) \{')
    check('I-PACE-8', delete is not None and ordered(delete, ['nativeRemoveColliders(actor);', 'fpcMtd_Delete(']),
          "fopAc_Delete removes the actor's colliders before its delete method")

    # ---- I-PACE-9 ----
    check('I-PACE-9', management is not None and re.search(
        r'if \(!fapGm_HIO_c::isCaptureScreen\(\) && nativeTickPaints\(\)\) \{\s*dComIfGd_peekZdata\(\);', management) is not None,
        'the 3DS peek runs only on the painting tick')
    judged_peeks = {
        ('src/f_pc/f_pc_manager.cpp', 'dComIfGd_peekZdata'): 2,  # the 3DS branch (checked above) and the desktop #else
        ('src/d/d_com_inf_game.cpp', 'peekZdata'): 1,             # body of dComIfGd_peekZdata
        ('include/d/d_com_inf_game.h', 'peekZdata'): 1,           # inline body of dComIfGd_peekZdata
        ('include/d/d_drawlist.h', 'peekData'): 1,                # dDlst_list_c::peekZdata -> mPeekZ.peekData()
        ('src/d/d_drawlist.cpp', 'GXPeekZ'): 1,                   # inside dDlst_peekZ_c::peekData
    }
    seen = {}
    pattern = re.compile(r'(?<![\w:])(?:[\w.>-]*?\.|->)?(dComIfGd_peekZdata|peekZdata|peekData|GXPeekZ)\s*\(([^)]*)\)\s*;')
    for base in ('src', 'include', 'libs/JSystem'):
        for path in (SRC / base).rglob('*'):
            if path.suffix not in ('.cpp', '.h', '.hpp', '.c', '.inc'):
                continue
            text = strip_comments(path.read_text(errors='replace'))
            for m in pattern.finditer(text):
                line_start = text.rfind('\n', 0, m.start()) + 1
                prefix = text[line_start:m.start()]
                if re.search(r'\b(?:void|inline|DUSK_NOINLINE)\s+(?:[\w:]+::)?$', prefix):
                    continue  # a declaration
                key = (str(path.relative_to(SRC)), m.group(1))
                seen[key] = seen.get(key, 0) + 1
    unexpected = {k: v for k, v in seen.items() if judged_peeks.get(k) != v}
    missing = {k: v for k, v in judged_peeks.items() if seen.get(k) != v}
    check('I-PACE-9', not unexpected and not missing,
          'depth peek call sites are exactly the judged ones' + (f' (new or changed: {unexpected}, gone: {missing})' if unexpected or missing else ''))

    # ---- I-PACE-10 ----
    transition = read('platforms/3ds/runtime/scene_transition.cpp')
    check('I-PACE-10', 'if(warmup.pictures==1)return TransitionEvent::warmingStarted;' in transition
          and 'if(!warmup.ready()&&!warmup.expired(elapsed))return TransitionEvent::none;' in transition,
          'sceneTransitionPictureEnd: first warm picture starts, later ones end on ready() or expired()')
    check('I-PACE-10', re.search(r'if \(fader && fader->getStatus\(\) == JUTFader::None\) \{\s*state = State::warming;', transition) is not None,
          'warming only behind an opaque fader')
    check('I-PACE-10', 'return dusk::native::transitionWarming() && fader == mDoGph_gInf_c::getFader();' in transition,
          'the curtain holds only the screen fader, only while warming')
    fader = read('libs/JSystem/src/JUtility/JUTFader.cpp')
    advance = body(fader, r'void JUTFader::advance\(\) \{')
    check('I-PACE-10', advance is not None and re.search(r'^\{\s*#if defined\(DUSK_TARGET_3DS\)\s*if \(duskNativeCurtainHeld\(this\)\) \{\s*mColor\.a = 0xFF;\s*return;', advance) is not None,
          'JUTFader::advance stays opaque and frozen while the curtain holds')
    check('I-PACE-10', re.search(r'case TransitionEvent::released:[^;]*;[^}]*?resetTiming=true;break;', startup) is not None,
          'the release asks for the timing reset (game clock, logic pace, picture pace)')
    check('I-PACE-10', re.search(r'const bool lockPicture=[^;]*!transitionHeld\(\)&&!transitionWarming\(\);', startup) is not None
          and re.search(r'const unsigned ticks=lockPicture\?[^;]*transitionWarming\(\)\?1:', startup) is not None,
          'no picture lock while held; one tick while warming')

    # ---- I-LOAD-12 ----
    may_open = body(transition, r'extern "C" bool duskNativeTransitionMayOpen\(\) \{')
    check('I-LOAD-12', may_open is not None and ordered(may_open, [
        'hold.begin(t);', 'const auto release = hold.observe(t, creates, dvd, player);',
        'if (release == CurtainLoadHold::Release::hold) return false;']),
        'duskNativeTransitionMayOpen decides with CurtainLoadHold (scene_transition.hpp)')
    overlap = read('src/f_op/f_op_overlap_req.cpp')
    check('I-LOAD-12', 'if (i_overlapReq->base.flag2 == 2 && !i_overlapReq->peektime && duskNativeTransitionMayOpen()) {' in overlap,
          "the hold is asked only by the overlap's fade-out wait")

    # ---- I-THR-4 ----
    for ok, what in thr4_checks(read):
        check('I-THR-4', ok, what)
    missed = thr4_controls(read)
    check('I-THR-4', not missed, f'every I-THR-4 negative control ({len(THR4_MUTANTS)} mutants) fails a check' +
          (f' (missed: {missed})' if missed else ''))

    # ---- I-THR-14 and I-THR-19 ----
    runtime_files = [p for p in (SRC / 'platforms/3ds').rglob('*') if p.suffix in ('.cpp', '.hpp', '.h', '.c')
                     and 'tests' not in p.parts]
    runtime_files += [p for base in ('src', 'libs/JSystem/src', 'include') for p in (SRC / base).rglob('*') if p.suffix in ('.cpp', '.h', '.hpp')]
    bad_success = []
    flag_joins = []
    handles = []
    for path in runtime_files:
        text = strip_comments(path.read_text(errors='replace'))
        rel = str(path.relative_to(SRC))
        for m in re.finditer(r'R_(?:SUCCEEDED|FAILED)\s*\(\s*(threadJoin|svcWaitSynchronization\w*|OSJoinThread|platformJoinThread)\s*\(', text):
            bad_success.append(f'{rel}: {m.group(1)}')
        for m in re.finditer(r'(\w+)\s*=\s*(svcWaitSynchronization\w*|threadJoin)\s*\(', text):
            var = m.group(1)
            if re.search(r'R_(?:SUCCEEDED|FAILED)\s*\(\s*' + re.escape(var) + r'\s*\)', text[m.end():m.end() + 400]):
                bad_success.append(f'{rel}: {var} from {m.group(2)}')
        if re.search(r'\bthreadJoin\s*\(', text):
            flag_joins.append(rel)
        if re.search(r'svcWaitSynchronization\w*\s*\(\s*threadGetHandle\s*\(', text):
            flag_joins.append(rel + ' (handle taken at the wait)')
        for m in re.finditer(r'\bthreadGetHandle\s*\(', text):
            handles.append(rel)
    check('I-THR-14', not bad_success, 'no join or wait result judged with R_SUCCEEDED/R_FAILED' + (f': {bad_success}' if bad_success else ''))
    check('I-THR-14', not flag_joins, "no join through libctru's finished flag (threadJoin) or a handle taken after the thread may have ended"
          + (f': {flag_joins}' if flag_joins else ''))
    judged_handles = {
        'platforms/3ds/main.cpp': 1,                      # stopNativeSdWriter (ordered below)
        'platforms/3ds/runtime/pad_native.cpp': 1,        # stopBenchmarkInputSampler (ordered below)
        'platforms/3ds/runtime/thread_backend_ctru.cpp': 1,  # platformCreateThread, under OSCreateThread's lock before the start checkpoint
        'platforms/3ds/runtime/core_probe_ctru.cpp': 1,   # busyWindow (ordered below)
        'platforms/3ds/runtime/freeze_guard_ctru.cpp': 2, # freezeGuardStop (ordered below)
        'platforms/3ds/runtime/audio_ndsp.cpp': 1,        # checkCore (ordered below)
        'platforms/3ds/runtime/core_idle_ctru.cpp': 1,    # coreidle::stop, the idle counters of L29 (ordered below)
    }
    counted = {h: handles.count(h) for h in set(handles)}
    check('I-THR-19', counted == judged_handles, 'kernel handle sites are exactly the judged ones' +
          ('' if counted == judged_handles else f' (found {counted})'))
    main_cpp = read('platforms/3ds/main.cpp')
    pad = read('platforms/3ds/runtime/pad_native.cpp')
    guard = read('platforms/3ds/runtime/freeze_guard_ctru.cpp')
    probe = read('platforms/3ds/runtime/core_probe_ctru.cpp')
    audio = read('platforms/3ds/runtime/audio_ndsp.cpp')
    idle = read('platforms/3ds/runtime/core_idle_ctru.cpp')
    for row, name, text, sig, order in (
            ('I-THR-19', 'stopNativeSdWriter', main_cpp, r'void stopNativeSdWriter\(\)\{',
             ['threadGetHandle(sdWriter);', 'sdWriterStop.store(true', 'svcWaitSynchronization(kernel,U64_MAX);', 'threadFree(sdWriter);']),
            ('I-THR-19', 'stopBenchmarkInputSampler', pad, r'std::int32_t stopBenchmarkInputSampler\(\)\{',
             ['threadGetHandle(sampler);', 'samplerStopping=true;', 'svcWaitSynchronization(kernel,', 'if(joined!=0)return joined;', 'threadFree(sampler);']),
            ('I-THR-19', 'freezeGuardStop', guard, r'void freezeGuardStop\(\)\{',
             ['threadGetHandle(guard);', 'threadGetHandle(helper->thread)', 'LightEvent_Signal(&stopEvent);',
              'if(svcWaitSynchronization(guardKernel,U64_MAX)==0)threadFree(guard);', 'helpersStop=true;',
              'if(svcWaitSynchronization(kernel,U64_MAX)==0)threadFree(helper->thread);']),
            ('I-THR-14', 'busyWindow', probe, r'bool busyWindow\(int core,void\* memory,std::uint32_t& loops,Gsp& gsp,std::uint32_t& fpscr\)\{',
             ['threadGetHandle(thread);', 'task.stop.store(true', 'if(svcWaitSynchronization(kernel,2000000000ll)==0)threadFree(thread);']),
            ('I-THR-19', 'checkCore', audio, r'CoreCheck checkCore\(int core\)\{',
             ['checkRelease.load(std::memory_order_acquire)', 'threadGetHandle(thread);', 'checkRelease.store(true',
              'if(svcWaitSynchronization(kernel,100000000)==0)threadFree(thread);']),
            ('I-THR-19', 'coreidle::stop', idle, r'void stop\(\)\{',
             ['threadGetHandle(slot.thread);', 'slot.stopping.store(true', 'if(svcWaitSynchronization(kernel,2000000000ll)==0)threadFree(slot.thread);'])):
        b = body(text, sig)
        check(row, b is not None and ordered(strip_comments(b), order), f'{name}: handle before the stop signal, result 0 only before threadFree')

    # ---- I-THR-16 ----
    place = body(audio, r'Placement choosePlacement\(\)\{')
    ok = place is not None and 'struct Placement {int core{2};' in audio
    if place is not None:
        for m in re.finditer(r'placement\.core=(\d);', place):
            preceding = place[:m.start()].rstrip().splitlines()[-1]
            ok = ok and 'if(check.ran){' in preceding
    check('I-THR-16', ok, 'the mixer leaves core 2 only where checkCore saw its thread run beside the caller')

    # ---- I-THR-17 ----
    dvd = read('src/m_Do/m_Do_dvd_thread.cpp')
    check('I-THR-17', re.search(r'#if defined\(DUSK_TARGET_3DS\)\n(?://[^\n]*\n)*#define DUSK_DVD_COMPLETE\(\) __atomic_store_n\(&mIsDone, true, __ATOMIC_RELEASE\)\n', dvd) is not None,
          'completion is an atomic release store')
    check('I-THR-17', '#define DUSK_DVD_COMPLETE_RETURN(value) do { const s32 duskResult = (value); DUSK_DVD_COMPLETE(); return duskResult; } while (0)' in dvd,
          'the result is taken before completion is published')
    executes = re.findall(r's32 (mDoDvdThd_\w+)::execute\(\) \{', dvd)
    ok = len(executes) >= 6
    for name in executes:
        b = strip_comments(body(dvd, r's32 ' + name + r'::execute\(\) \{') or '')
        ok = ok and b.count('DUSK_DVD_COMPLETE_RETURN(') == 1 and 'return' not in b.replace('DUSK_DVD_COMPLETE_RETURN', '') \
            and 'mIsDone' not in b and re.search(r'DUSK_DVD_COMPLETE_RETURN\([^;]*\);\s*\}$', b) is not None
    check('I-THR-17', ok, f'every execute() ({len(executes)}) ends with one DUSK_DVD_COMPLETE_RETURN and touches nothing after it')
    plain = [m.start() for m in re.finditer(r'->mIsDone = true;', dvd)]
    ok = True
    for at in plain:
        fn = dvd.rfind('::create(', 0, at)
        ok = ok and fn > dvd.rfind('::execute()', 0, at)
    check('I-THR-17', ok, 'the other writes of mIsDone are in create() on the game thread (a command never queued)')
    header = read('include/m_Do/m_Do_dvd_thread.h')
    check('I-THR-17', 'inline s32 sync() { const s32 done = __atomic_load_n(&mIsDone, __ATOMIC_ACQUIRE); return done; }' in header,
          'sync() is an acquire load')

    # ---- I-THR-20 ----
    # The protocol is runtime/session_record.hpp (P39): the first final record claims
    # the session and publishes its text before a bounded wait; the writer writes the
    # final record again after a running write that the session became final during.
    records = strip_comments(read('platforms/3ds/runtime/session_record.hpp'))

    def method(text, signature):
        at = text.find(signature)
        end = text.find('\n    }\n', at)
        return None if at < 0 or end < 0 else text[at:end + 7]
    finish = method(records, 'bool finish(const char* record) {')
    check('I-THR-20', 'constexpr unsigned finalWaitTries = 300;' in records and finish is not None and
          ordered(finish, ['if (final_.exchange(true, std::memory_order_acq_rel)) {', 'return false;',
                           'ready_.store(true, std::memory_order_release);',
                           'k < finalWaitTries && !(locked = io_.tryLock())', 'io_.sleepMs();', 'io_.write(text_);',
                           'if (locked) {', 'io_.unlock();', 'return true;']),
          'a final record claims the session first (a later one is dropped), publishes its text, '
          'waits up to 300 x 1 ms for the lock, then writes')
    running = method(records, 'void writeRunning(char* pending) {')
    check('I-THR-20', running is not None and
          ordered(running, ['io_.lock();', 'if (pending[0] != 0 && !isFinal()) {', 'io_.write(pending);',
                            'if (ready_.load(std::memory_order_acquire)) {', 'io_.write(text_);', 'pending[0] = 0;',
                            'io_.unlock();']) and running.count('io_.write(') == 2,
          'the writer checks the final flag under the lock and writes a final record published during its write again')
    check('I-THR-20', records.count('final_.store(') == 0 and records.count('final_.exchange(') == 1,
          'the final flag is set only by the claim of finish()')
    canary = read('platforms/3ds/runtime/gpu_canary_ctru.cpp')
    stripped = strip_comments(canary)
    check('I-THR-20', 'bool finalSessionWrite(const char* record){return sessionRecords.finish(record);}' in stripped and
          'dusk::native::session_record::Records<SessionIo> sessionRecords;' in stripped and
          'bool tryLock()const{return LightLock_TryLock(&sessionLock)==0;}' in stripped and
          'void lock()const{LightLock_Lock(&sessionLock);}' in stripped and
          'void unlock()const{LightLock_Unlock(&sessionLock);}' in stripped and
          'void sleepMs()const{svcSleepThread(1000000);}' in stripped and
          'void write(const char* text)const{durableSlotWrite(sessionSlot,text);}' in stripped,
          'the GPU guard runs session_record.hpp with the session lock, 1 ms sleeps and the session slot')
    writer = body(canary, r'void gpuCanaryWriteSessionRecord\(\)\{')
    check('I-THR-20', writer is not None and 'sessionRecords.writeRunning(sessionPending);' in writer,
          'the SD writer writes the running record through Records::writeRunning')
    calls = [m.start() for m in re.finditer(r'(?<!bool )\bfinalSessionWrite\(', stripped)]
    check('I-THR-20', len(calls) >= 3 and 'sessionFinal' not in stripped and 'sessionRecords.finish(' in stripped
          and stripped.count('sessionRecords.finish(') == 1,
          f'every final record ({len(calls)}) goes through finalSessionWrite (no other final flag)')
    slot_writes = re.findall(r'durableSlotWrite\(sessionSlot,([^)]*)\)', stripped)
    check('I-THR-20', sorted(slot_writes) == sorted(['text', '"running frame=0 stage=boot\\n"']),
          f'the session slot is written only by SessionIo::write and the boot record (found {slot_writes})')

    for line in passed:
        print('ok', line)
    for line in failures:
        print('FAIL', line)
    print(f'pace-threads source gate: {len(passed)} checks passed, {len(failures)} failed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
