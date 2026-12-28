// PS2SDK
#include <iopcontrol.h>
#include <kernel.h>
#include <sifrpc.h>

// Neutrino
#include "ee_debug.h"
#include "reset.h"

extern int _iop_reboot_count; // defined in libkernel (iopcontrol.c)

int (*Old_SifSetReg)(u32 register_num, int register_value);
u32 (*Old_SifSetDma)(SifDmaTransfer_t *sdd, s32 len);
u32 g_poff_armed = 0;
u32 g_poff_ksp = 0;

//---------------------------------------------------------------------------
// Reset IOP. This function replaces SifIopReset from the PS2SDK
int Reset_Iop(const char *arg, int mode, int stop_sif0)
{
    static SifCmdResetData_t reset_pkt __attribute__((aligned(64)));
    struct t_SifDmaTransfer dmat;
    int arglen;

    _iop_reboot_count++; // increment reboot counter to allow RPC clients to detect unbinding!

    // Stopping SIF0 while a game still has IOP->EE transfers in flight leaves
    // SIF0 unusable after the reboot (OPL ee_core/src/iopmgr.c Reset_Iop), so
    // Reset_To_OSD leaves it running.
    if (stop_sif0)
        SifStopDma();

    for (arglen = 0; arg[arglen] != '\0'; arglen++)
        reset_pkt.arg[arglen] = arg[arglen];

    reset_pkt.header.psize = sizeof reset_pkt; // dsize is not initialized (and not processed, even on the IOP).
    reset_pkt.header.cid = SIF_CMD_RESET_CMD;
    reset_pkt.arglen = arglen;
    reset_pkt.mode = mode;

    dmat.src = &reset_pkt;
    dmat.dest = (void *)SifGetReg(SIF_SYSREG_SUBADDR);
    dmat.size = sizeof(reset_pkt);
    dmat.attr = SIF_DMA_ERT | SIF_DMA_INT_O;
    SifWriteBackDCache(&reset_pkt, sizeof(reset_pkt));

    DIntr();
    ee_kmode_enter();
    Old_SifSetReg(SIF_REG_SMFLAG, SIF_STAT_BOOTEND);

    if (!Old_SifSetDma(&dmat, 1)) {
        ee_kmode_exit();
        EIntr();
        return 0;
    }

    Old_SifSetReg(SIF_REG_SMFLAG, SIF_STAT_SIFINIT);
    Old_SifSetReg(SIF_REG_SMFLAG, SIF_STAT_CMDINIT);
    Old_SifSetReg(SIF_SYSREG_RPCINIT, 0);
    Old_SifSetReg(SIF_SYSREG_SUBADDR, (int)NULL);
    ee_kmode_exit();
    EIntr();

    return 1;
}

//---------------------------------------------------------------------------
// RESET button tapped in game: restart the console through OSDSYS.
//
// On a console with an expansion bay, a tap doesn't reset while DEV9 is
// powered. The mechacon raises a power-off request and leaves the rest to
// software. This follows OPL's in-game reset (padhook.c), then undoes our
// changes to the kernel, so OSDSYS boots as it does after a normal reset.
//
// Entered from _ResetTrap in the game's thread, on our own stack.
#define CDVD_R_POFF ((volatile u8 *)0xBF402008)
#define CDVD_R_SCMD ((volatile u8 *)0xBF402016)
#define CDVD_R_SDIN ((volatile u8 *)0xBF402017)
#define CDVD_R_SDOUT ((volatile u8 *)0xBF402018)
#define EE_D_CHCR(ch) (*(vu32 *)(ch))
#define EE_D_CTRL     (*(vu32 *)0x1000e000)
#define EE_D_STAT     (*(vu32 *)0x1000e010)
#define EE_D_ENABLER  (*(vu32 *)0x1000f520)
#define EE_D_ENABLEW  (*(vu32 *)0x1000f590)
#define EE_GS_CSR     (*(vu64 *)0x12001000)
void Reset_To_OSD(void)
{
    static const u32 dma_chcr[] = {0x10008000, 0x10009000, 0x1000a000, 0x1000b000, 0x1000b400, 0x1000d000, 0x1000d400};
    u32 dmaEnableR, perf;
    int i, self;

    g_poff_armed = 0;
    // The border color shows how far the restart got if it hangs:
    // light blue = stopping the game, magenta = starting SIF, yellow = IOP
    // reset request, green = restoring the kernel, white = waiting for the
    // IOP, red = cancelling the power-off, blue = reconnecting to the
    // rebooted IOP, black = ExecOSD.
    *GS_REG_BGCOLOR = COLOR_LBLUE;

    // Stop the game's threads before anything that can reschedule
    DIntr();
    self = GetThreadId();
    for (i = 1; i < 256; i++) {
        if (i != self)
            SuspendThread(i);
    }
    ChangeThreadPriority(self, 0);

    Reset_Restore_Syscalls();

    // Stop all DMA transfers except SIF0, SIF1 and SIF2 (channels 5, 6, 7)
    asm volatile("sync.l\n");
    dmaEnableR = EE_D_ENABLER;
    EE_D_ENABLEW = dmaEnableR | 0x10000;
    (void)EE_D_CTRL;
    (void)EE_D_STAT;
    for (i = 0; i < (int)(sizeof(dma_chcr) / sizeof(dma_chcr[0])); i++)
        EE_D_CHCR(dma_chcr[i]) = 0;
    EE_D_ENABLEW = dmaEnableR;
    asm volatile("sync.l\n");

    // Flush the GS by writing 0x100 (FLUSH, bit 8) to GS_CSR, as OPL's reset
    // does (RESET is bit 9). Then reset the EE peripherals.
    EE_GS_CSR = 0x100;
    asm volatile("sync.l\n");
    // This wait and the two below are bounded, so the restart goes on if the
    // hardware never answers. The bounds should never be hit on a working console.
    for (i = 0; (i < 0x100000) && (EE_GS_CSR & 0x100); i++) {}
    ResetEE(0x7F);
    EIntr();

    // Reboot the IOP without our modules
    *GS_REG_BGCOLOR = COLOR_MAGENTA;
    SifInitRpc(0);
    *GS_REG_BGCOLOR = COLOR_YELLOW;
    for (i = 0; (i < 0x100000) && !Reset_Iop("", 0, 0); i++) {}
    *GS_REG_BGCOLOR = COLOR_GREEN;

    Reset_Restore_Kernel();
    FlushCache(WRITEBACK_DCACHE);
    FlushCache(INVALIDATE_ICACHE);

    // Stop an active performance counter
    perf = GetCop0(25);
    if (perf & 0x80000000) {
        __asm__ __volatile__(
            " mfc0  $3, $25;"
            " lui   $2, 0x8000;"
            " or    $3, $3, $2;"
            " xor   $3, $3, $2;"
            " mtc0  $3, $25;"
            " sync.p;"
            ::: "$2", "$3");
    }

    *GS_REG_BGCOLOR = COLOR_WHITE;
    // Much higher bound: the IOP takes a while to boot and each check is quick
    for (i = 0; (i < 0x4000000) && !SifIopSync(); i++) {}
    *GS_REG_BGCOLOR = COLOR_RED;

    // Cancel the pending power-off (sceCdCancelPOffRdy: S-command 0x1B, no
    // parameters, one status byte). This is done after the reboot, so the
    // command can't run into one of the game's. Before the reboot, it hung
    // once on hardware, on the S-command registers. Same register sequence as
    // cdvdman_writeSCmd, with bounded waits. Then clear the latched flag.
    ee_kmode_enter();
    for (i = 0; (i < 0x100000) && (*CDVD_R_SDIN & 0x80); i++) {}
    for (i = 0; (i < 0x100) && !(*CDVD_R_SDIN & 0x40); i++)
        (void)*CDVD_R_SDOUT;
    *CDVD_R_SCMD = 0x1B;
    (void)*CDVD_R_SCMD;
    for (i = 0; (i < 0x100000) && (*CDVD_R_SDIN & 0x80); i++) {}
    for (i = 0; (i < 0x100) && !(*CDVD_R_SDIN & 0x40); i++)
        (void)*CDVD_R_SDOUT;
    if (*CDVD_R_POFF & 0x04)
        *CDVD_R_POFF = 0x04;
    ee_kmode_exit();

    // Reconnect to the rebooted IOP, as OPL's IGR does, then drop our SIF0
    // handler. EELOAD sets SIF up again for OSDSYS. If this hangs, EELOAD
    // would too.
    *GS_REG_BGCOLOR = COLOR_BLUE;
    SifInitRpc(0);
    SifExitRpc();
    *GS_REG_BGCOLOR = COLOR_BLACK;

    // Boot OSDSYS as after a reset. Exit() would ask for the browser.
    _ExecOSD(0, NULL);
    for (;;) {}
}
