/*
 * pgif-iop-window-probe v1.3
 *
 * Tests whether the EE -> IOP RAM window (0xBC000000 / 0x1C000000)
 * still works after the IOP is reset into PS1 (PGIF) mode.
 *
 * This is the untested question from wisi's SBUS measurements:
 * in PS1 mode the SBUS becomes IOP-mastered, SIF DMA stops, and
 * EE access to IOP RAM "may even not be possible - untested".
 *
 * Output goes to the debug screen (480i NTSC / 576i PAL) for all
 * phases, and ALSO to a log file on the USB stick (probe_log.txt,
 * mass:/mass0:/mass1: tried in order) - but ONLY for the header and
 * P0. The fileXio server runs on the IOP, so asserting the PS1
 * reset in P1 kills it; the file is closed before P1 and from then
 * on the screen is the only record. A header is printed BEFORE
 * every window access, so if the EE hangs on a bus error you can
 * see exactly which phase died.
 *
 * Phases (a header is printed BEFORE every window access):
 *
 *   P0  PS2 mode, read-only sanity of the window.
 *   P1  Assert SBUS_CTRL_PS1_RESET (SIF_CTRL 0x1000F240, bit 19)
 *       and wait ~0x1000000 ticks (as PS1DRV does). NO window
 *       access while held: v1.2 proved a write there hangs the EE.
 *   P2  Deassert the reset, wait, poll for the TBIN kernel copy
 *       at IOP RAM offset 0x500 (PS1 BIOS kernel relocated from ROM).
 *   P3  After deassert: read back the P1 pattern (did it survive
 *       TBIN boot?), then write a new pattern and read it back.
 *       <-- the decisive test.
 *
 * WARNING: PS1 reset is one-way. Once P1 asserts the reset line,
 * the console only returns to PS2 mode with a power-cycle reset.
 * Run this last, on a console you can power-cycle. Writes are
 * only attempted while the IOP is held (P1) or after deassert
 * (P3), never while the PS2-mode IOP kernel is running.
 */

#include <debug.h>
#include <ee_regs.h>
#include <kernel.h>
#include <ps2_reg_defs.h>
#include <sifrpc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <tamtypes.h>

#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>

/* PS2 IOP (iox) open flags - see iop/include/sys/fcntl.h */
#define FX_O_WRONLY 0x0002
#define FX_O_CREAT  0x0200
#define FX_O_TRUNC  0x0400

#define IOP_WIN_BASE   0xBC000000u
#define TEST_OFF       0x1F0000u /* 64 bytes near the top of 2 MB IOP RAM */
#define KERNEL_OFF     0x000500u /* PS1 BIOS kernel, relocated from ROM */
#define PATTERN_LEN    64u
#define PS1_WAIT_TICKS 0x1000000u /* PS1DRV waits 0x1000000 ticks */

/* ------------------------------------------------------------------ */
/* Dual output: debug screen + USB log file                            */
/* ------------------------------------------------------------------ */

static int log_fd = -1;
static int log_enabled = 1;
static const char *log_path = NULL;

static void log_flush(void)
{
    if (log_fd >= 0)
        fileXioSync("mass:", 0);
}

static void log_printf(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n >= (int)sizeof(buf))
        n = (int)sizeof(buf) - 1;

    scr_printf("%s", buf);
    if (log_fd >= 0 && log_enabled)
        fileXioWrite(log_fd, buf, n);
}

static void log_open(void)
{
    static const char *paths[] = {
        "mass:/probe_log.txt",
        "mass0:/probe_log.txt",
        "mass1:/probe_log.txt",
    };
    int i;

    if (fileXioInit() < 0)
        return;

    for (i = 0; i < 3; i++) {
        log_fd = fileXioOpen(paths[i], FX_O_WRONLY | FX_O_CREAT | FX_O_TRUNC, 0666);
        if (log_fd >= 0) {
            log_path = paths[i];
            return;
        }
    }
    log_fd = -1;
}

static void log_close(void)
{
    if (log_fd >= 0) {
        log_flush();
        fileXioClose(log_fd);
        log_fd = -1;
    }
}

/* ------------------------------------------------------------------ */
/* Probe helpers                                                       */
/* ------------------------------------------------------------------ */

static void wait_ticks(u32 ticks)
{
    volatile u32 dummy = 0;
    u32 i;
    for (i = 0; i < ticks; i++)
        dummy += i;
    (void)dummy;
}

static void set_ps1_reset(int on)
{
    DI();
    ee_kmode_enter();
    if (on)
        *R_EE_SBUS_REG40 |= SBUS_CTRL_PS1_RESET;
    else
        *R_EE_SBUS_REG40 &= ~SBUS_CTRL_PS1_RESET;
    ee_kmode_exit();
    EI();
}

static u32 win_read(u32 off, void *buf, u32 len)
{
    DI();
    ee_kmode_enter();
    memcpy(buf, (void *)(IOP_WIN_BASE + off), len);
    ee_kmode_exit();
    EI();
    return len;
}

static u32 win_write(u32 off, const void *buf, u32 len)
{
    SyncDCache((void *)buf, (void *)((u8 *)buf + len));
    DI();
    ee_kmode_enter();
    memcpy((void *)(IOP_WIN_BASE + off), buf, len);
    ee_kmode_exit();
    EI();
    return len;
}

static void fill_pattern(u8 *buf, const char *tag)
{
    u32 i;
    for (i = 0; i < PATTERN_LEN; i++)
        buf[i] = (u8)(i ^ 0xA5u);
    memcpy(buf, tag, 4);
}

static int pattern_ok(const u8 *got, const u8 *want)
{
    return memcmp(got, want, PATTERN_LEN) == 0;
}

static void dump8(const char *label, const u8 *buf)
{
    log_printf("%s %02X %02X %02X %02X %02X %02X %02X %02X\n",
                label, buf[0], buf[1], buf[2], buf[3],
                buf[4], buf[5], buf[6], buf[7]);
}

int main(int argc, char *argv[])
{
    u8 buf[PATTERN_LEN], want[PATTERN_LEN], baseline[PATTERN_LEN];
    u8 kern[PATTERN_LEN], kern_base[PATTERN_LEN];
    int i, tbinsaw = 0;

    (void)argc;
    (void)argv;

    sceSifInitRpc(0);
    init_scr();
    log_open();

    log_printf("PGIF IOP WINDOW PROBE v1.3\n");
    log_printf("LOG: %s\n", log_path ? log_path : "NONE (screen only)");
    log_printf("WARNING: PS1 reset is one-way. Power-cycle to recover.\n");
    log_flush();

    /* ---- P0: PS2 mode, read-only sanity --------------------------- */
    log_printf("\n[P0] PS2 mode read-only window test...\n");
    win_read(TEST_OFF, buf, PATTERN_LEN);
    memcpy(baseline, buf, PATTERN_LEN);
    dump8("P0 TEST_OFF read:", buf);
    log_printf("P0: window read completed (no write attempted).\n");
    win_read(KERNEL_OFF, kern_base, PATTERN_LEN);
    dump8("P0 KERNEL_OFF read:", kern_base);
    log_flush();
    /* Close the log NOW: P1 resets the IOP, which kills the fileXio
     * server. From P1 on, screen output only. */
    log_close();
    log_enabled = 0;

    /* ---- P1: assert PS1 reset, write while held ------------------- */
    log_printf("\n[P1] Asserting PS1_RESET (SIF_CTRL bit 19)...\n");
    set_ps1_reset(1);
    log_printf("P1: reset asserted, waiting 0x1000000 ticks...\n");
    wait_ticks(PS1_WAIT_TICKS);
    log_printf("P1: held window access SKIPPED (v1.2: write hangs).\n");

    /* ---- P2: deassert, watch for TBIN kernel copy ----------------- */
    log_printf("\n[P2] Deasserting PS1_RESET...\n");
    set_ps1_reset(0);
    log_printf("P2: reset deasserted, waiting 0x1000000 ticks...\n");
    wait_ticks(PS1_WAIT_TICKS);

    log_printf("P2: polling KERNEL_OFF for TBIN kernel copy...\n");
    for (i = 0; i < 2000; i++) {
        win_read(KERNEL_OFF, kern, PATTERN_LEN);
        if (memcmp(kern, kern_base, PATTERN_LEN) != 0) {
            tbinsaw = 1;
            break;
        }
        wait_ticks(1000);
    }
    dump8("P2 KERNEL_OFF now:", kern);
    log_printf("P2: TBIN kernel copy %s (poll %d)\n",
               tbinsaw ? "SEEN" : "NOT SEEN", i);
    log_flush();

    /* ---- P3: decisive test after deassert ------------------------- */
    log_printf("\n[P3] Reading TEST_OFF after deassert...\n");
    win_read(TEST_OFF, buf, PATTERN_LEN);
    dump8("P3 TEST_OFF readback:", buf);
    log_printf("P3: TEST_OFF unchanged since P0: %s\n",
               memcmp(buf, baseline, PATTERN_LEN) == 0 ? "YES" : "NO");

    fill_pattern(want, "PAFT");
    log_printf("P3: writing new pattern after deassert...\n");
    win_write(TEST_OFF, want, PATTERN_LEN);
    log_printf("P3: write returned. Reading back...\n");
    win_read(TEST_OFF, buf, PATTERN_LEN);
    dump8("P3 PAFT readback:", buf);
    log_printf("P3: after-deassert write/readback: %s\n",
               pattern_ok(buf, want) ? "PASS" : "FAIL");

    log_printf("\n=== SUMMARY ===\n");
    log_printf("P0 window read (PS2 mode): done\n");
    log_printf("P1 held window access: SKIPPED (v1.2: write hangs)\n");
    log_printf("P2 TBIN kernel copy: %s\n", tbinsaw ? "SEEN" : "NOT SEEN");
    log_printf("P3 after-deassert write/readback: see above\n");
    log_printf("DONE. Power-cycle the console to return to PS2 mode.\n");
    log_close();

    for (;;)
        wait_ticks(0x100000);
    return 0;
}
