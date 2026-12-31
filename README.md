# pgif-iop-window-probe

A PS2SDK EE probe that tests whether the EE → IOP RAM window
(`0xBC000000` / `0x1C000000`) still works once the IOP is reset into
PS1 (PGIF) mode — the untested question behind wisi's SBUS
measurements.

## What it does

Launched as an app (RiptOPL **Apps**, `title.cfg` with
`REBOOTIOP=NO`, so the IOP's fileXio/USB drivers stay loaded), the
probe:

- **P0** — reads the window in normal PS2 mode (read-only sanity).
- **P1** — asserts the PS1 reset exactly as `PS1DRV` does
  (SIF_CTRL `0x1000F240`, bit 19, wait `0x1000000` ticks).
- **P2** — deasserts the reset and polls `0x500` for the `TBIN`
  kernel copy.
- **P3** — reads/writes a pattern after deassert (only in v1.3).

Output goes to the debug screen (480i NTSC / 576i PAL). The header
and P0 also go to `probe_log.txt` on the USB root, because the
fileXio server runs on the IOP and dies with the PS1 reset, so the
file is closed before P1.

## Results (PS2 Slim SCPH-70004, PGIF / real R3000A IOP, 2026-12-31)

| Condition | Read | Write |
|---|---|---|
| PS2 mode (before reset) | OK (`0x1F0000` → `FF FF…`, `0x500` → `B1 FC…`) | not tested |
| IOP held in PSX reset | not tested | **hangs the EE** (v1.2) |
| After deassert, `TBIN` running | **hangs the EE** (v1.3) | not reached |

The window is dead in PSX mode: the first write while the IOP is
held in reset, and the first read after deasserting it, both hang
the EE. EE-side injection of IOP code through the `0xBC000000`
window is not viable on PGIF models.

## Version history

- **v1.0** — screen output only.
- **v1.1** — added the USB `probe_log.txt` (fileXio) alongside the
  screen. The log came back 0 bytes: the IOP reset kills the
  fileXio server, so post-reset writes hung/lost.
- **v1.2** — log file closed before P1, screen-only from P1 on.
  Froze at the first write while the IOP was held in reset
  (`P1: writing pattern while IOP held...`).
- **v1.3** — skips all held access, only tests after deassert.
  Froze at the first read after deassert
  (`P2: polling KERNEL_OFF for TBIN kernel copy...`).

## Caveats

Single console, one run per probe version, results from on-screen
output and the pre-reset `probe_log.txt`. PS2-mode write and
post-deassert write were never attempted (read/write hangs came
first). PS1 reset is one-way: power-cycle to recover.

## Build

Needs the PS2DEV environment (`PS2SDK` set). The prebuilt Windows
v2.0.0 package omits its MinGW runtime DLLs
(`libwinpthread-1.dll`, `libiconv-2.dll`, `libgmp-10.dll`,
`libisl-23.dll`, `libmpc-3.dll`, `libmpfr-6.dll`, `libzstd.dll`,
`libgcc_s_dw2-1.dll`); fetch the i686 packages from
`repo.msys2.org/mingw/i686/` and drop the DLLs beside
`ee/bin/mips64r5900el-ps2-elf-gcc.exe` and
`ee/libexec/gcc/mips64r5900el-ps2-elf/15.2.0/cc1.exe`.

```
mingw32-make DIR_GUARD=
```
