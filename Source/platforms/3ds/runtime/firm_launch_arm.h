// forge.test 1.3.5: "after the next reboot, HOME starts and then opens the forge.test receiver".
//
// The same file lives in the DuskLight tree (Source/platforms/3ds/runtime/firm_launch_arm.h);
// keep both copies identical. Research and sources: DUSKLIGHT Build/pica/AUTOBOOT-RESEARCH.md.
//
// The FIRM launch parameters ("deliver argument", 0x1000 bytes) survive a normal reboot: the
// kernel keeps a copy (pm:app Get/SetFIRMLaunchParams) and ptm:sysm RebootAsync copies it to
// FCRAM+0 before its MCU reboot; NS keeps its own HOME argument (APT StoreSysMenuArg) for NS
// reboots. At +0x500 HOME Menu reads HMSysMenuArg; kind 3 is HOME's own "self-reboot, then launch
// this title" path, the one Luma3DS's autoboot uses (arm9/source/deliver_arg.c, sourceUid 0x98 on
// every region). A bad block fails the CRC and is discarded: the console boots to HOME as always.
// A cold boot (power off and on) clears everything. Nothing is written to NAND or config.
//
// The game arms it when its test starts (a freeze then reboots into the receiver, no hands); the
// receiver disarms it when it starts normally, so the owner's own reboots land at plain HOME.
// Proven on the console 2026-12-05 01:39-01:40: a ptm:sysm reboot came back into the receiver,
// which uploaded the result 86 s later with nobody at the console.
#ifndef FT_FIRM_LAUNCH_ARM_H
#define FT_FIRM_LAUNCH_ARM_H
#include <3ds.h>
#include <string.h>

#define FT_RECEIVER_TITLE 0x000400000F7E5100ULL

typedef struct {
    u32 kind, sourceUid;
    u64 targetTid;
    u32 targetMediaType;
    s32 parental3dPolicy;
} FtHomeArg;

static u32 ft_fla_crc32(const u8 *p, size_t n) {
    u32 c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// Pure: patch a deliver-argument copy (0x1000 bytes) to launch `title` from SD through HOME, or
// with title 0 to launch nothing (disarm). Keeps every other field as the kernel had it.
static void ft_fla_patch(u8 *p, u64 title) {
    memset(p + 0x440, 0, 0x30);          // no NS auto-launch without HOME (0x440..0x46F)
    memset(p + 0x500, 0, 0x40);
    if (title) {
        if (p[0x400] < 6) p[0x400] = 6;  // New 3DS application memory type, as Luma writes it
        FtHomeArg hm = {3, 0x98, title, 1, -1};
        memcpy(p + 0x500, &hm, sizeof hm);
    }
    u32 pattern = 0xFFFF, zero = 0;
    memcpy(p + 0x438, &pattern, 4);
    memcpy(p + 0x43C, &zero, 4);
    u32 crc = ft_fla_crc32(p + 0x400, 0x140);
    memcpy(p + 0x43C, &crc, 4);
}

// APT StoreSysMenuArg (0x37): NS's own copy of the HOME argument (0x40 bytes).
// The command lives in a local buffer: aptSendCommand opens its APT session through srv with the
// thread command buffer first and copies ours in after that. 1.3.5 passed the thread command
// buffer itself, so NS got srv's reply words as a command and the console crashed (2026-12-05).
static Result ft_fla_store_sysmenu_arg(const void *arg) {
    u32 cmd[16] = {0};
    cmd[0] = IPC_MakeHeader(0x37, 1, 2);
    cmd[1] = 0x40;
    cmd[2] = IPC_Desc_StaticBuffer(0x40, 0);
    cmd[3] = (u32)arg;
    Result r = aptSendCommand(cmd);
    return R_SUCCEEDED(r) ? (Result)cmd[1] : r;
}

// Arms (title != 0) or disarms (title 0) both copies. The buffer is static: 4 KB off the stack.
// Returns 0 when both writes worked, else the first failing result. Call from normal code (not
// from a stuck thread): pm:app's handler reads CFG. The caller must set srv's non-blocking
// policy around it (srvSetBlockingPolicy(true)): pm:app has 4 sessions, and with the default
// policy a full service makes the session request wait for ever (forge.test 1.3.5 never started).
static Result ft_fla_set(u64 title) {
    static u8 block[0x1000] __attribute__((aligned(8)));
    static u8 home[0x40] __attribute__((aligned(8)));
    Result first = 0;
    Result r = pmAppInit();
    if (R_SUCCEEDED(r)) {
        r = PMAPP_GetFIRMLaunchParams(block, sizeof block);
        if (R_SUCCEEDED(r)) {
            ft_fla_patch(block, title);
            r = PMAPP_SetFIRMLaunchParams(sizeof block, block);
        }
        pmAppExit();
    }
    if (R_FAILED(r)) first = r;
    memset(home, 0, sizeof home);
    if (title) { FtHomeArg hm = {3, 0x98, title, 1, -1}; memcpy(home, &hm, sizeof hm); }
    r = ft_fla_store_sysmenu_arg(home);
    if (R_FAILED(r) && !first) first = r;
    return first;
}
#endif
