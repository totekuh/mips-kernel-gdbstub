# Engineering handoff

This tree builds one MIPS kernel GDB stub from target profiles kept under
`targets/`. The default `tplink-c20-v6` profile preserves the established
Linux 2.6.36 behavior. `asus-rt-ax53u` adds the Linux 4.4.198 SMP compatibility
path, verified on a four-CPU MT7621 router as well as QEMU.

## Implemented debugger surface

- Initial SIGINT stop and 72-register MIPS target description
- Register and kernel-memory read/write
- Up to 64 persistent software breakpoints
- Branch-aware MIPS software instruction-step
- Continue, asynchronous Ctrl-C, detach, and reconnect
- CP0 write/read/access watchpoints where enabled by the profile and CPU
- Optional self-test breakpoint and data addresses (`selftest=1`)
- Runtime-symbol ELF/JSON generation from a captured `/proc/kallsyms`

The RSP surface includes `g`, `G`, `p`, `P`, `m`, `M`, `c`, `s`, `vCont`,
`Z0`/`z0`, `Z2`-`Z4`/`z2`-`z4`, target XML transfer, thread queries, detach,
checksums, retransmission, and bounded packet parsing.

## Target differences

| Profile | Kernel | CPU model | Topology | Cache maintenance | Watchpoints | Status |
| --- | --- | --- | --- | --- | --- | --- |
| `tplink-c20-v6` | 2.6.36 | MT7628 / 24Kc | UP | local MIPS cache ops | enabled | live verified |
| `asus-rt-ax53u` | 4.4.198 | MT7621 / 1004Kc | 4-way SMP | exported global `flush_icache_range` | enabled; two data slots | live verified |

Every profile pins its toolchain, kernel source, configuration scripts,
vermagic, ELF flags, expected undefined kernel exports, output path, and QEMU
topology. `src/target.c` refuses a mismatched kernel release or SMP shape before
any exception vector is modified. `tools/verify_module.py` independently checks
the built artifact and rejects dependency drift.

The ASUS profile uses a pinned public SWRT Linux 4.4.198 scaffold because an
exact vendor build tree is unavailable. Its module ABI, release, SMP config,
MIPS flags, and unresolved exports match the locally extracted firmware and
were accepted by the live vendor kernel.

## Exception and breakpoint design

`trap_entry.S` provides low-level Break and Watch entries and builds/restores
`pt_regs`. `trap_hook.c` derives `exception_handlers[]` by decoding the live
EBase+0x180 dispatcher, supporting the instruction patterns used by both kernel
families. It saves and restores every vector it owns. The exported
`set_except_vector()` is not used because it may live in discarded `__init`
storage on these vendor kernels.

Software breakpoints patch `BREAK 5` (`0x0005000d`) and maintain the appropriate
instruction cache. On SMP the ASUS path uses the kernel's global cache helper.
Breakpoint bookkeeping is retained when restoration fails, preventing an
untracked BREAK instruction from being abandoned in kernel text.

Only one synthetic GDB thread is exposed. On SMP, one CPU owns the debugger
frame; colliding traps are contained rather than allowed to overwrite it. Other
CPUs are not globally stopped, and all user software breakpoints are suspended
while the owner is parked. This makes ordinary debugging usable but is not a
full `stop_machine` debugger. Atomic/interrupt-context traps cannot sleep and
are automatically stepped onward with a rate-limited warning.

CP0 Watch registers are CPU-local. The SMP resume path snapshots the logical
watch table, programs every online CPU with `on_each_cpu()`, and clears all CPUs
again at a stop, removal, disconnect, or unload. Unsupported slot/type pairs are
probed rather than assumed. The deterministic selftest reserves a complete
eight-byte MIPS watch granule and uses per-CPU rendezvous controls to prove that
simultaneous exceptions cannot corrupt the single debugger frame.

## Build and verification

`make` selects TP-Link; pass `TARGET=asus-rt-ax53u` for ASUS. Artifacts contain
the module plus build, package, and SHA-256 manifests. `make verify` checks an
existing selected artifact. `make symbols` is independent of the module build
and creates a minimal ELF32 little-endian MIPS symbol companion plus normalized
JSON. Those companions contain names and runtime addresses, not DWARF types,
locals, source lines, or stable module relocation addresses.

The automated contract is documented in [TESTING.md](TESTING.md). Both profiles
must pass host unit tests, repeated cold QEMU boots, stock GDB operations, and
the real `pygdbmi-mcp` stdio client before release. Both profiles have physical
router coverage. ASUS was exercised across repeated loads, relocations, vector
restoration, cold reboot, parser abuse, breakpoint capacity, SMP collisions,
branch stepping, hardware-watch capacity and collisions, live-watch disconnect
recovery, and symbolized MCP.

The listener has no authentication or encryption. It is suitable only for an
isolated lab network, and a debugger must detach before the module is managed or
removed through the user's own deployment system.
