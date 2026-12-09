"""The forge.test close order on a healthy game leaves through the game's own shutdown.

2026-12-09, job 840b0635: a close order sent while the game ran made the last resort reboot
through ptm:sysm with the GX worker, the GPU and the DSP live; the ARM11 kernel panicked in
ptm's context (Luma crash_dump_00000001). The checks below pin the order of the fix.
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
GUARD = ROOT / 'Source/platforms/3ds/runtime/freeze_guard_ctru.cpp'
LOOP = ROOT / 'Source/platforms/3ds/runtime/game_startup.cpp'
MAIN = ROOT / 'Source/platforms/3ds/main.cpp'


def body(text, start):
    at = text.index(start)
    depth = 0
    for i in range(text.index('{', at), len(text)):
        depth += {'{': 1, '}': -1}.get(text[i], 0)
        if depth == 0:
            return text[at:i + 1]
    raise AssertionError(start)


class CloseOrder(unittest.TestCase):
    def test_stuck_game_still_leaves_at_once(self):
        b = body(GUARD.read_text(), 'void freezeGuardCloseOrder(const char* reason){')
        stuck = b.index('freezeGuardLeaveNow(reason);')
        self.assertLess(b.index('staleFor(healthy,lastResortNowMs(),closeHealthyMs)'), stuck)
        self.assertIn('FreezeLoopStage::exiting', b[:stuck])
        self.assertIn('FreezeLoopStage::outside', b[:stuck])

    def test_healthy_game_arms_the_reboot_then_never_returns(self):
        b = body(GUARD.read_text(), 'void freezeGuardCloseOrder(const char* reason){')
        arm = b.index('armLastResort(last_resort::causeNow,closeExitSeconds,text);')
        flag = b.index('__atomic_store_n(&closeOrdered,1u,__ATOMIC_RELEASE);')
        self.assertLess(arm, flag)
        self.assertTrue(b.rstrip('}').rstrip().endswith('for(;;)svcSleepThread(3600LL*1000000000LL);'))

    def test_frame_loop_breaks_and_keeps_the_port_anchor(self):
        text = LOOP.read_text()
        self.assertEqual(text.count('            if(devConsoleExitRequested())break;\n            // The automatic test'), 1)
        self.assertLess(text.index('if(freezeGuardCloseRequested()){'), text.index('            if(devConsoleExitRequested())break;\n            // The automatic test'))
        self.assertIn('if(devConsoleExitRequested()||freezeGuardCloseRequested())break;', text)

    def test_port_exit_only_after_the_hardware_stopped(self):
        text = MAIN.read_text()
        self.assertEqual(text.count('return gameResult;'), 1)
        order = ['C3D_Fini();', 'gfxExit();', 'gpuCanarySessionEnd();',
                 'freezeGuardClosedReason()', 'if(ft_abort)ft_abort(closed);', 'return gameResult;']
        at = [text.index(o, text.index('const int gameResult=runOriginalGame();')) for o in order]
        self.assertEqual(at, sorted(at))
        self.assertIn('extern "C" void ft_abort(const char* detail) __attribute__((weak));', text)


if __name__ == '__main__':
    unittest.main()
