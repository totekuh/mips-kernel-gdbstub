# mips-kernel-gdbstub

A kernel-mode GDB Remote Serial Protocol stub for little-endian MIPS32r2
routers. It builds a target-specific `.ko`; how that module reaches or is
managed on the device is deliberately outside this project.

Supported profiles:

- `tplink-c20-v6` — TP-Link Archer C20 V6 EU, Linux 2.6.36, live verified
- `asus-rt-ax53u` — ASUS RT-AX53U, Linux 4.4.198 SMP, live verified

Build with Docker and GNU Make:

```sh
make
make TARGET=asus-rt-ax53u
```

The modules are written to `output/kgdbstub.ko` and
`output/asus-rt-ax53u/kgdbstub.ko`. Use only the profile matching the exact
router kernel. After arranging deployment yourself, load the module through
your normal privileged module-management mechanism; its parameters are
`port=4447`, `selftest=0`, and optional `vector_table=0`.

Connect with ordinary GDB:

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
target remote ROUTER_IP:4447
```

Registers, memory, software breakpoints, instruction stepping, Ctrl-C, detach,
and reconnect are supported. CP0 write/read/access watchpoints are live verified
on both routers. The ASUS path synchronizes the per-CPU Watch registers across
all four MT7621 CPUs; that CPU exposes two usable data-watch slots. MIPS hardware
watchpoints operate on an eight-byte minimum address granule.

For runtime symbols, save the target's `/proc/kallsyms` locally and run
`make symbols KALLSYMS=/path/to/kallsyms`. This creates an ELF for ordinary
GDB and JSON for `pygdbmi-mcp` under the selected output directory.

Run `make test`, `make qemu-test`, or `make qemu-mcp-test` for regression
coverage. See [TESTING.md](TESTING.md) and [HANDOFF.md](HANDOFF.md) for the full
test contract and implementation limits.
