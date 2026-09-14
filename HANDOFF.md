# Engineering handoff

This tree builds one MIPS kernel GDB stub from target profiles kept under
`targets/`. The default `tplink-c20-v6` profile preserves the established
Linux 2.6.36 behavior. `asus-rt-ax53u` adds the Linux 4.4.198 SMP compatibility
path, verified on a four-CPU MT7621 router as well as QEMU. `fritzbox-7590`
adds the AVM GPL 08.25 GRX5/Linux 4.9.337 big-endian SMP build profile; its
module load and parameter ABI are verified on hardware, while the atomic WiFi
breakpoint path still needs a traffic-triggered debugger test.

## Implemented debugger surface

- Initial SIGINT stop and 72-register MIPS target description
- Register and kernel-memory read/write
- Up to 64 persistent software breakpoints
- Branch-aware MIPS software instruction-step
- Continue, asynchronous Ctrl-C, detach, and reconnect
- CP0 write/read/access watchpoints where enabled by the profile and CPU
- One-shot, non-blocking software tracepoint with durable `/proc` capture
- Optional trap-local timeout for ordinary debugger stops
- Optional atomic-context breakpoint parking for isolated wired debugger paths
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
| `fritzbox-7590` | 4.9.337 | GRX550 / interAptiv | 4 VPE SMP | exported global `flush_icache_range` | enabled; atomic path untested | live load verified |

Every profile pins its toolchain, kernel source, configuration scripts,
vermagic, ELF flags, expected undefined kernel exports, output path, and QEMU
topology. `src/target.c` refuses a mismatched kernel release or SMP shape before
any exception vector is modified. `tools/verify_module.py` independently checks
the built artifact and rejects dependency drift.

The ASUS profile uses a pinned public SWRT Linux 4.4.198 scaffold because an
exact vendor build tree is unavailable. Its module ABI, release, SMP config,
MIPS flags, and unresolved exports match the locally extracted firmware and
were accepted by the live vendor kernel.

The Fritz!Box profile pins the AVM GPL 08.25 source bundle and SHA-256 digest,
plus GCC 8.4.0 and binutils 2.32. Its module loads on the matching physical
router; a WiFi traffic-triggered atomic stop remains the final acceptance test.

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
are automatically stepped onward with a rate-limited warning by default.
`allow_atomic=1` overrides that guard and parks the trapped CPU; use it only
when the debugger TCP path is independent of the trapped path, such as wired
Ethernet while auditing Fritz!Box WiFi RX, and combine it with
`stop_timeout_ms=5000` or similar.

CP0 Watch registers are CPU-local. The SMP resume path snapshots the logical
watch table, programs every online CPU with `on_each_cpu()`, and clears all CPUs
again at a stop, removal, disconnect, or unload. Unsupported slot/type pairs are
probed rather than assumed. The deterministic selftest reserves a complete
eight-byte MIPS watch granule and uses per-CPU rendezvous controls to prove that
simultaneous exceptions cannot corrupt the single debugger frame.

## Build and verification

`make` selects TP-Link; pass `TARGET=asus-rt-ax53u` for ASUS or
`TARGET=fritzbox-7590` for the AVM profile. Artifacts contain
the module plus build, package, and SHA-256 manifests. `make verify` checks an
existing selected artifact. `make symbols` is independent of the module build
and creates a minimal ELF32 MIPS symbol companion in the selected profile's
byte order plus normalized JSON. Those companions contain names and runtime addresses, not DWARF types,
locals, source lines, or stable module relocation addresses.

The automated contract is documented in [TESTING.md](TESTING.md). Live-verified profiles
must pass host unit tests, repeated cold QEMU boots, stock GDB operations, and
the real `pygdbmi-mcp` stdio client before release. Both live-verified profiles have physical
router coverage. ASUS was exercised across repeated loads, relocations, vector
restoration, cold reboot, parser abuse, breakpoint capacity, SMP collisions,
branch stepping, hardware-watch capacity and collisions, live-watch disconnect
recovery, and symbolized MCP.

The listener has no authentication or encryption. It is suitable only for an
isolated lab network, and a debugger must detach before the module is managed or
removed through the user's own deployment system.

## ASUS RX hot-path resolution (2026-09-05)

The MediaTek WiFi RX pipeline cannot be parked behind an ordinary GDB software
breakpoint: the stopped worker can hold resources required by the debugger's TCP
path. The original `mt_rx_pkt_process` reproduction stopped receive processing,
left GDB waiting forever, and required a relay power cycle. The completed fix is
a separate one-shot trace path plus an optional trap-local timeout for ordinary
stops.

Two low-level defects were found while qualifying trace mode on the physical
MT7621. First, trace dispatch ran before the kernel's standard `STI` exception
transition. Second, the private save frame rebuilt `$28` from the current stack;
that corrupts thread-info when a kernel exception arrives on an IRQ stack. Trace
dispatch now occurs after `STI`, and the interrupted kernel `$28` is preserved.
These changes are required for real SMP/IRQ traffic even though the Malta guest
can appear healthy without them.

### One-shot trace implementation

`trace_addr=ADDR trace_once=1` arms one module-owned BREAK. The trap-local path
claims the first hit atomically, captures CPU, EPC, Cause, Status, `a0`-`a3`,
`sp`, and `ra` in preallocated storage, redirects through a displaced-instruction
trampoline, and returns without touching the GDB stop machinery. A process-
context worker restores the instruction after a default 100 ms quiet interval
and performs global cache synchronization. Ownership remains published through
restoration, so stale SMP hits take the same safe redirect instead of chaining
into an unowned BREAK. `/proc/kgdbstub_trace` exposes the durable record, state,
collision count, saved/current words, and restoration result.

Trace ownership is independent of the RSP `Z0` table. Load rejects an unaligned
address, an existing BREAK, or an unsupported control transfer. Supported
control-flow instructions are conditional BEQ/BNE/BLEZ/BGTZ forms with a NOP
delay slot; ordinary non-control instructions use the trampoline. Trace mode is
inert unless both `trace_addr` and `trace_once=1` are supplied.

The deterministic QEMU target functions are enclosed in `.set noreorder`.
Without it, binutils 2.22 for the TP-Link profile moved the ordinary instruction
into a `jr` delay slot and correctly caused trace initialization to reject the
test address.

### Ordinary-stop timeout implementation

`stop_timeout_ms=N` enables a timeout for software-breakpoint, instruction-step,
and asynchronous-interrupt stops; zero keeps the historical unlimited wait and
600000 ms is the maximum. Each stop publishes a monotonically advancing epoch.
GDB and the trap timer race through one atomic resume-owner transition, so a
late continue/detach cannot mutate a frame which the timeout already released.

When the timer owns the epoch, the trap clears deferred resume state, removes a
triggering software breakpoint, restores the remaining breakpoint set, restores
the saved frame, releases the trap owner, and resumes. The durable record in
`/proc/kgdbstub_timeout` contains count, epoch, CPU, stop kind/address, signal,
register context, and cleanup status. Hardware-watchpoint stops deliberately
retain the unlimited policy because their CPU-wide Watch register fan-out needs
server-context cleanup. The timeout is a recovery belt, not permission to park
an RX path; trace mode is still the correct tool there.

### Physical ASUS acceptance results

The final design was exercised on the four-CPU ASUS RT-AX53U running vendor
Linux 4.4.198. Every listed RX trace was repeated three times, with exactly one
record, exact saved/current instruction equality, clean module unload, and live
WLAN traffic:

| Address | Symbol | Instruction | Result |
| --- | --- | --- | --- |
| `0x813d34b8` | `mt_rx_pkt_process` | `0x27bdffc0` | 3/3 |
| `0x813d32e8` | `rx_packet_process` | `0x3c0200c8` | 3/3 |
| `0x813d218c` | `dev_rx_802_11_data_frm` | `0x27bdffd8` | 3/3 |
| `0x812ea38c` | `ap_ieee_802_11_data_rx` | `0x27bdffa0` | 3/3 |
| `0x812e9e2c` | `ap_ieee_802_3_data_rx` | `0x27bdffa0` | 3/3 |
| `0x813ce824` | `de_fragment_data_pkt` | `0x27bdffa0` | 3/3 |

`de_fragment_data_pkt` required a station fragmentation threshold of 256 and a
1400-byte ICMP payload to produce real fragments. The host threshold was reset
to `off` afterward. A private four-CPU collision forced all CPUs through the
same trace BREAK and produced one owner plus three contained collisions.

The timeout acceptance test used `stop_timeout_ms=500`, withheld the RSP stop
ACK beyond the deadline, then sent a late continue and reconnected. It passed
three module relocations: each run recorded exactly one timeout, restored the
original instruction, accepted a fresh client, unloaded cleanly, and retained
working WLAN traffic. The router was left powered, healthy, and with the module
unloaded.

The upper `pci_rx_data_done_poll_func` and `pci_rx_data_done_func` symbols were
not needed once the requested RX chain through defragmentation passed. Their
captured addresses remain `0x815159c8` and `0x8151645c` for future work.

Final regression used 37 host unit tests and exact artifact/export verification
for both profiles. TP-Link and ASUS each passed three cold boots of the normal
RSP/GDB path, ordinary trace, branch trace, pre-hit unload, hostile timeout, and
the real 94-tool `pygdbmi-mcp` client. ASUS additionally passed three SMP
collision rounds and three one-CPU runtime-rejection rounds. No guest oops,
warning, panic, stale BREAK, failed unload, or export drift was accepted.

### Rig recovery

If future experimental code wedges the router, use `usbrelay BITFT_1=0`, wait
five seconds, then use `usbrelay BITFT_1=1`. Boot normally takes 75-90 seconds.
The module lives in `/tmp`, so upload it again after a reboot and never reuse a
GDB/MCP session across module relocation.
