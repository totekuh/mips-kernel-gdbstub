# mips-kernel-gdbstub

A standalone GDB Remote Serial Protocol stub for the TP-Link Archer C20 V6 EU.
It provides kernel register/memory access, software breakpoints, single-step,
CP0 hardware watchpoints, Ctrl-C, detach, and reconnect over TCP.

Tested target:

- firmware `251031`
- MediaTek MT7628 / MIPS 24Kc
- little-endian MIPS32r2, soft-float
- Linux 2.6.36, single-core and non-preemptible
- vermagic `2.6.36 mod_unload MIPS32_R2 32BIT `

This is tied to that vendor kernel. Do not force-load it elsewhere unless kernel
panic is the benchmark.

## Build

Requires Docker, GNU Make, `file`, `modinfo`, `readelf`, and `sha256sum`.

```sh
make
```

The verified module is written to `output/kgdbstub.ko`. The first build creates
the pinned GCC 4.6.4/MIPS toolchain; later builds use Docker's cache.

## Use

Deployment is intentionally left to the user. Copy `output/kgdbstub.ko` to any
writable path on a rooted router, then load it there:

```sh
insmod /path/to/kgdbstub.ko port=4447 selftest=0
dmesg | grep kgdbstub
```

Connect from the host:

```sh
gdb-multiarch -q --nx
```

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
set confirm off
target remote ROUTER_IP:4447
```

Normal GDB commands work: `break`, `continue`, `stepi`, `watch`, register and
memory reads/writes, Ctrl-C, and `detach`. Use symbols from the exact running
kernel/module build; loadable-module addresses can change after every reload.

## Import live kernel symbols

Capture `/proc/kallsyms` using your own target transport and save it as
`kallsyms` in this directory. Generation then takes one command:

```sh
make symbols
```

This produces `output/kernel-symbols.elf`, `output/kernel-symbols.json`, and a
manifest, then prints a copy-pasteable GDB command. A different snapshot path or
a transport-neutral stdin pipeline works too:

```sh
make symbols KALLSYMS=/path/to/snapshot
your-kallsyms-capture-command | make symbols KALLSYMS=-
```

Symbol generation needs only Python 3; it does not rebuild the module or contact
the router. Load the ELF in an attached, stopped GDB session:

```gdb
add-symbol-file output/kernel-symbols.elf
info address kmem_cache_alloc
```

The ELF works with ordinary GDB. For `pygdbmi-mcp`, call
`gdb_load_symbols_json` with `format="exports"`, the generated JSON as `file`,
and the generated ELF as `binary_path`. Its managed import index also repairs
function names in MI frames that GDB occasionally leaves as `??`.

The dump supplies names and runtime addresses, not C types or source-level
DWARF. Regenerate it after reloading target modules because their addresses move.

Detach before removing the module:

```gdb
delete breakpoints
detach
```

```sh
rmmod kgdbstub
```

Set `selftest=1` to expose test breakpoint/watchpoint addresses in `dmesg`.
Leave `vector_table=0` unless you know the live exception-table address.

The listener has no authentication or encryption. Keep it on an isolated lab
network, and never force-unload it while a task is stopped.

Implementation notes: [HANDOFF.md](HANDOFF.md). Live regression tests:
[TESTING.md](TESTING.md).
