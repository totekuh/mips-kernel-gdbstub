# Testing

The reproducible regression path is QEMU-only and does not contact a router.
It builds a target-specific Malta kernel, embeds the matching module in an
initramfs, inserts the real `.ko`, and drives the TCP stub as a black box.

```sh
make test
make qemu-test
make qemu-test TARGET=asus-rt-ax53u
make qemu-test TARGET=fritzbox-7590
make qemu-stress
make qemu-stress TARGET=asus-rt-ax53u
```

Each integration round starts from a cold guest and checks malformed RSP input,
checksum recovery, packet bounds, attach/detach/reconnect, registers, memory
read/write, disassembly, software breakpoints, continue, instruction-step, and
asynchronous Ctrl-C through stock `gdb-multiarch` plus the raw RSP client.
The ASUS guest runs with two emulated CPUs so the SMP guards and exception-hook
path are exercised. Its deterministic selftest also forces both CPUs into the
same software breakpoint before allowing either trap to proceed.
The Fritz!Box profile selects big-endian `qemu-system-mips` and four emulated
CPUs; QEMU coverage is compatibility testing only and does not qualify the
physical GRX550 target.
For SMP profiles, `qemu-test` also starts a one-CPU guest and requires the
runtime target guard to reject module insertion. Successful runs are rejected
if the console contains a kernel oops, panic, warning trace, stub failure, or
missing target identity.

`make qemu-test` also performs four isolated cold boots: a fixed ordinary
tracepoint, a fixed conditional-branch tracepoint, unload while an unhit
tracepoint is armed, and an ordinary-stop timeout with an intentionally silent
RSP client. On SMP profiles the hit tests force every emulated CPU into the same
BREAK before any CPU may restore it. They require one captured record, the
expected stale-cache collision count, byte-for-byte instruction restoration,
`/proc/kgdbstub_trace` persistence, rejection of a colliding RSP `Z0`, and clean
unload both before and after a hit. The timeout test withholds the stop ACK past
the deadline, sends a deliberately late continue, reconnects, verifies the
original instruction, detaches, and validates `/proc/kgdbstub_timeout`.

The internal `trace_selftest` module parameter exists only to select those
deterministic assembly targets; real targets use `trace_addr` and
`trace_once=1`. To repeat any isolated path across three cold boots, invoke the
harness directly with `--rounds 3`, for example:

```sh
python3 tests/qemu_integration.py \
  --directory output/qemu/asus-rt-ax53u --cpu 34Kf --smp 2 \
  --trace-test timeout --rounds 3 \
  --expect-log 'target=ASUS RT-AX53U kernel=4.4.198'
```

To include the actual `pygdbmi-mcp` stdio server:

```sh
make qemu-mcp-test \
  MCP_PYTHON=/path/to/pygdbmi-mcp/.venv/bin/python \
  MCP_EXECUTABLE=/path/to/pygdbmi-mcp/.venv/bin/pygdbmi-mcp
```

This additionally validates the live MCP tool catalog, session state,
registers, disassembly, memory, break/continue/step, interrupt, and target-aware
detach. The standalone MCP test also accepts generated symbol JSON and ELF
files and then verifies import, named breakpoints, and symbolized stop context.

An already-loaded physical target can be exercised with the same clients. Read
the `point`, `watch`, and `memory` addresses from the module's `selftest=1` log:

```sh
python3 tests/live_integration.py \
  --host ROUTER_IP --point 0xPOINT --watch 0xWATCH --memory 0xMEMORY \
  --watchpoints enabled --capacity-test
```

For an SMP collision run, also pass the six `break_*` and `watch_*` addresses
printed on that selftest line plus `--expected-cpu-mask`; for the four-core ASUS
target the expected mask is `0xf`. This deterministically collides every online
CPU on one software breakpoint and each of Z2, Z3, and Z4. The live suite also
checks hardware-slot capacity/reuse and drops a connection while an armed
watchpoint is running to verify cleanup.

Add `--mcp-python`, `--mcp-executable`, `--symbols-json`, and `--symbols-elf`
to include the real MCP server and named-symbol workflow. The live harness does
not deploy or manage the module.

QEMU's `34Kf` model exposes no usable IRW bits in its CP0 Watch registers, so
the hardware-watchpoint case reports an explicit target/profile rejection skip
rather than a false pass.
All three watchpoint modes were verified on both physical targets. The ASUS
profile programs and clears every online CPU synchronously and was verified with
four-way simultaneous hits. Its MT7621 exposes two R/W-capable slots; the other
two slots accept instruction matches only and are skipped by the allocator.

Before using any new profile on hardware, verify the exact kernel release,
vermagic, ELF ABI flags, required exported symbols, exception-vector decoder,
cache coherency, CPU count, and every live debugging operation above. A QEMU
pass proves the generic kernel/API path; it is not a substitute for that final
hardware qualification.
