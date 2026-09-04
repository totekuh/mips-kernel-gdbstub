# Testing

The reproducible regression path is QEMU-only and does not contact a router.
It builds a target-specific Malta kernel, embeds the matching module in an
initramfs, inserts the real `.ko`, and drives the TCP stub as a black box.

```sh
make test
make qemu-test
make qemu-test TARGET=asus-rt-ax53u
make qemu-stress
make qemu-stress TARGET=asus-rt-ax53u
```

Each integration round starts from a cold guest and checks malformed RSP input,
checksum recovery, packet bounds, attach/detach/reconnect, registers, memory
read/write, disassembly, software breakpoints, continue, instruction-step, and
asynchronous Ctrl-C through stock `gdb-multiarch` plus the raw RSP client.
The ASUS guest runs with two emulated CPUs so the SMP guards and exception-hook
path are exercised.
For SMP profiles, `qemu-test` also starts a one-CPU guest and requires the
runtime target guard to reject module insertion. Successful runs are rejected
if the console contains a kernel oops, panic, warning trace, stub failure, or
missing target identity.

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

QEMU's `34Kf` model exposes no usable IRW bits in its CP0 Watch registers, so
the hardware-watchpoint case reports an explicit skip rather than a false pass.
The TP-Link watchpoint modes were verified on physical hardware. The ASUS
profile intentionally keeps watchpoints disabled until per-CPU installation is
tested on the actual MT7621.

Before using any new profile on hardware, verify the exact kernel release,
vermagic, ELF ABI flags, required exported symbols, exception-vector decoder,
cache coherency, CPU count, and every live debugging operation above. A QEMU
pass proves the generic kernel/API path; it is not a substitute for that final
hardware qualification.
