# mips-kernel-gdbstub

A kernel-mode GDB Remote Serial Protocol stub for MIPS32r2
routers. It builds a target-specific `.ko`; how that module reaches or is
managed on the device is deliberately outside this project.

Supported profiles:

- `tplink-c20-v6` — TP-Link Archer C20 V6 EU, Linux 2.6.36, live verified
- `asus-rt-ax53u` — ASUS RT-AX53U, Linux 4.4.198 SMP, live verified
- `fritzbox-7590` — AVM Fritz!Box 7590 GRX5, Linux 4.9.337 big-endian SMP, live module load verified

Build with Docker and GNU Make:

```sh
make
make TARGET=asus-rt-ax53u
make TARGET=fritzbox-7590
```

The module is written to the selected profile directory, such as
`output/tplink-c20-v6/kgdbstub.ko` or `output/fritzbox-7590/kgdbstub.ko`. Use only the profile matching the exact
router kernel. After arranging deployment yourself, load the module through
your normal privileged module-management mechanism; its parameters are
`port=4447`, `selftest=0`, optional `vector_table=0`, and optional
`stop_timeout_ms=0`. `allow_atomic=0` preserves the default atomic-context
auto-continue behavior; set it to `1` only when the debugger path is
independent of the code being stopped.

For a hot path which cannot safely park in GDB, arm a one-shot tracepoint at
module load instead:

```sh
insmod kgdbstub.ko trace_addr=0x813d34b8 trace_once=1
cat /proc/kgdbstub_trace
```

The first matching BREAK captures CPU, EPC, Cause, Status, `a0`-`a3`, `sp`,
and `ra`, restores the displaced instruction, and returns without waiting for
the TCP debugger. The record remains readable until module unload. Tracepoint
ownership is separate from GDB `Z0` breakpoints; GDB cannot claim the same
address while the trace record owns it. The address must be aligned. Ordinary
non-control instructions and conditional BEQ/BNE/BLEZ/BGTZ branches with a NOP
delay slot are supported; unsupported control transfers are rejected at load.
Restoration is deferred for 100 ms by default so the interrupted hot path can
leave its driver lock domain; `trace_restore_delay_ms` can tune that interval up
to 60000 ms.

For ordinary debugger stops, an optional trap-local dead-client belt prevents a
lost TCP peer from parking a kernel task forever:

```sh
insmod kgdbstub.ko stop_timeout_ms=5000
cat /proc/kgdbstub_timeout
```

Zero preserves the unlimited-wait default. A nonzero value, up to 600000 ms,
applies to software-breakpoint, instruction-step, and asynchronous-interrupt
stops. At expiry the trap owner wins a single-owner race against GDB, removes a
triggering software breakpoint, resumes execution, and publishes the stop frame
and cleanup result through `/proc/kgdbstub_timeout`. Hardware-watchpoint stops
retain their existing unlimited policy because their per-CPU fan-out requires
server-side cleanup. The timeout is a recovery mechanism; use trace mode for RX
and other paths which must never park.

Connect with ordinary GDB:

```gdb
set architecture mips:isa32r2
set endian little  # use big for fritzbox-7590
set mipsfpu none
target remote ROUTER_IP:4447
```

Registers, memory, software breakpoints, instruction stepping, Ctrl-C, detach,
and reconnect are supported. CP0 write/read/access watchpoints are live verified
on both routers. The ASUS path synchronizes the per-CPU Watch registers across
all four MT7621 CPUs; that CPU exposes two usable data-watch slots. MIPS hardware
watchpoints operate on an eight-byte minimum address granule.

For runtime symbols, save the target's `/proc/kallsyms` locally and run
`make symbols KALLSYMS=/path/to/kallsyms`. This creates an ELF with the
selected profile's byte order for ordinary GDB and JSON for `pygdbmi-mcp`
under the selected output directory.

Run `make test`, `make qemu-test`, or `make qemu-mcp-test` for regression
coverage. See [TESTING.md](TESTING.md) and [HANDOFF.md](HANDOFF.md) for the full
test contract and implementation limits.
