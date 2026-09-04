# MIPS kernel GDB stub: engineering handoff

This tree builds a standalone GDB Remote Serial Protocol stub for the TP-Link
Archer C20 V6 EU, firmware 251031. It is a loadable module; the vendor kernel
does not provide KGDB, kprobes, ftrace, debugfs, or a usable UART.

The tested target is:

- MediaTek MT7628 / MIPS 24Kc, MIPS32r2, 32-bit little-endian, soft-float
- Linux 2.6.36, single CPU, non-preemptible
- exact vermagic: `2.6.36 mod_unload MIPS32_R2 32BIT `
- vendor kernel compiler GCC 4.6.3; module compiler GCC 4.6.4
- stub TCP port 4447 by default (configurable with the `port` parameter)

## What is implemented

- Normal GDB remote attach with a real initial SIGINT stop and valid registers
- 72-register MIPS target description accepted by current `gdb-multiarch`
- Register read/write and kernel memory read/write
- Up to 64 software breakpoints with D/I-cache maintenance
- MIPS software single-step, including branches and jump/call trampolining
- CP0 write/read/access watchpoints with runtime slot-capability fallback
- Continue, instruction-step, detach, reconnect, and asynchronous Ctrl-C
- Optional on-device self-test thread (`selftest=1`)
- Integration coverage through `pygdbmi-mcp`

The RSP surface includes `g`, `G`, `p`, `P`, `m`, `M`, `c`, `s`, `vCont`,
`Z0`/`z0`, `Z2`-`Z4`/`z2`-`z4`, target XML transfer, thread queries, detach,
checksums, ACK/retransmit, and bounded packet parsing.

## Architecture

`trap_entry.S` installs proper low-level Break and Watch exception entries and
builds/restores `pt_regs`. It enables interrupts while a non-atomic trapped task
waits, allowing the GDB TCP kthread to run on this single-core kernel. An
unclaimed exception is chained to the original handler with interrupts disabled.

`trap_hook.c` derives the live `exception_handlers[]` address by decoding the
EBase+0x180 dispatcher. It patches entries 9 (Break) and 23 (Watch), then restores
both on unload. `set_except_vector()` is `__init` storage and cannot safely be
called by a late-loaded module despite appearing in the vendor symbol map.

`breakpoints.c` patches instructions with `BREAK 5` (`0x0005000d`). A hit restores
the original instruction, steps it, and reinstalls the persistent breakpoint.
All user breakpoints are suspended while one task is parked: stopping one kernel
task does not stop the rest of the kernel, and leaving global BREAK instructions
armed would allow a second task to corrupt the single debugger frame.

Software breakpoints, temporary step breakpoints, and CP0 watch registers are
activated only by the stopped task on its exception-exit path, with interrupts
masked. The TCP kthread records the requested resume operation but never exposes
global debug state while the previous stop owner is still parked. Disconnect
waits for that owner to leave, and attach interrupts are coalesced and matched to
a fresh stop notification. These details are load-bearing; moving activation
back into the server thread recreates stale-frame and nested-trap races.

WatchLo/WatchHi capabilities are checked by write/readback. On the tested CPU,
slots 0 and 1 ignore the requested IRW bits; slot 2 works and slot 3 is available
for another request. The code falls through unusable slots instead of claiming a
watchpoint that can never fire.

`gdb_stub.c` owns the listener and accepted socket under a mutex, coordinates
startup before `insmod` succeeds, uses `SO_REUSEADDR` for immediate reloads, and
joins its kthread before freeing module state. Detach synchronizes with the
resumed exception owner before another client is accepted. The target-side
interrupt kthread implements both initial attach-stop and ordinary GDB/MI
interrupt without accumulating duplicate requests.

`selftest.c` provides these runtime symbols when `selftest=1`:

- `kgdbstub_selftest_point`: deterministic instruction-step target
- `kgdbstub_selftest_value`: repeatedly written data-watch target

Their relocated addresses are printed to `dmesg` on every load.

## Deliberate limits

- This is for the exact single-core kernel above, not a generic upstream module.
- Only kernel addresses at or above `0x80000000` are accepted.
- RSP exposes one synthetic thread ID. It does not enumerate all Linux tasks.
- A trap in atomic/interrupt context cannot sleep; it is stepped and continued
  automatically, with a rate-limited kernel log message.
- GDB implements MIPS instruction-step with temporary software breakpoints.
  The stub suspends other user breakpoints while stopped to contain cross-task
  collisions, but a breakpoint in a very hot/atomic kernel path may auto-continue.
- There is no authentication or transport encryption. Bind it only on the lab LAN.

## Build and artifacts

The Docker build pins the Debian image, snapshot repositories, binutils/GCC/Linux
source hashes, package versions, architecture, and vermagic-relevant config.

```bash
make extract
make verify
```

Artifacts are in `output/`: the module, build manifest, package manifest, and
SHA-256 manifest. Device procedure and recovery are in `TESTING.md`.

## Runtime symbols

`tools/kallsyms_to_elf.py` converts a captured `/proc/kallsyms` table into a
minimal ELF32 little-endian MIPS executable containing only runtime sections and
symbols. Core and module symbols remain separate sections inside the companion,
so address lookup works without pretending that every module shares one load
slide. It also writes normalized JSON for `pygdbmi-mcp` and a deterministic
manifest. The converter never contacts or modifies the target.

The companion provides minimal function/object symbols, not DWARF types, source
lines, or locals. It must be regenerated after target modules relocate.

## Known firmware addresses

- live exception table: `0x8034ab2c`
- entry 9: `0x8034ab50`; original `handle_bp`: `0x80008fc0`
- entry 23: `0x8034ab88`; original `handle_watch`: `0x800096e0`
- `set_except_vector`: `0x80324914` (do not call after boot)

Addresses inside loadable modules, including `mt_wifi` and `kgdbstub`, must be
rediscovered after every reboot/load.
