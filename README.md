# MIPS kernel GDB stub for the TP-Link Archer C20 V6

A loadable GDB Remote Serial Protocol stub for the Archer C20 V6 EU running
firmware `251031`. It provides register and kernel-memory access, software
breakpoints, instruction stepping, CP0 hardware watchpoints, asynchronous
interrupt, detach, and reconnect support over TCP.

This module targets exactly:

- MediaTek MT7628 / MIPS 24Kc
- little-endian MIPS32r2, soft-float
- Linux 2.6.36, single CPU, non-preemptible
- vermagic `2.6.36 mod_unload MIPS32_R2 32BIT `

Do not force-load it on another kernel build. Vendor kernels are brittle enough
without executing an ABI-mismatched exception handler in ring zero.

## Build

The build needs GNU Make and Docker; verification also uses `sha256sum`, `file`,
`modinfo`, and `readelf` on the host. The image builds the pinned GCC 4.6.4
cross-toolchain, binutils 2.22, Linux 2.6.36 module tree, and the stub:

```sh
git clone <repository-url>
cd mips-kernel-gdbstub
make
```

The finished module is:

```text
output/kgdbstub.ko
```

`make verify` checks its SHA-256 manifest, architecture, ELF class, and exact
vermagic. The first build is slow; Docker caches the toolchain afterward.

## Load on the router

This project deliberately does not deploy to the router. Copy
`output/kgdbstub.ko` to a writable target path using whatever root-shell and
transport you already have, then run this on the router:

```sh
insmod /path/to/kgdbstub.ko port=4447 selftest=0
dmesg | grep kgdbstub
```

A successful load reports that the Break/Watch vectors were hooked and that the
stub is listening. The module parameters are:

- `port`: TCP RSP port; default `4447`
- `selftest`: set to `1` to create breakpoint and watchpoint test targets
- `vector_table`: normally leave at `0` so the live vector table is derived

The module is volatile and does not modify flash.

## Connect GDB

```sh
gdb-multiarch -q --nx
```

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
set confirm off
target remote ROUTER_IP:4447
info registers
x/8i $pc
```

Load symbols from the exact running kernel or module build, then use ordinary
GDB commands such as `break`, `continue`, `stepi`, `watch`, `x`, and `set`.
Addresses inside loadable modules must be resolved again after each reload.

Detach GDB before removing the module:

```gdb
delete breakpoints
detach
```

Then, on the router:

```sh
rmmod kgdbstub
```

Do not remove the module while a task is stopped in the debugger. If an
exception-path failure wedges the router, power-cycle it instead of forcing an
unload.

The listener has no authentication or encryption. Keep it on an isolated lab
network.

See [HANDOFF.md](HANDOFF.md) for implementation details and [TESTING.md](TESTING.md)
for the optional live regression tests.
