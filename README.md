# mips-kernel-gdbstub

A kernel-mode GDB Remote Serial Protocol stub for MIPS32r2 routers. It builds
a target-specific `.ko`; how that module reaches or is managed on the device is
deliberately outside this project.

## Supported targets

| Profile | Device | Kernel | Endian | SMP | Status |
|---------|--------|--------|--------|-----|--------|
| `tplink-c20-v6` | TP-Link Archer C20 V6 EU | 2.6.36 | little | UP | live verified |
| `asus-rt-ax53u` | ASUS RT-AX53U | 4.4.198 | little | 4-way | live verified |
| `fritzbox-7590` | AVM Fritz!Box 7590 GRX5 | 4.9.337 | big | 4-way | live load verified |

## Quick start

```sh
make                           # build default (tplink-c20-v6)
make TARGET=asus-rt-ax53u      # build ASUS profile
make TARGET=fritzbox-7590      # build Fritz!Box profile
```

Load on the target router:

```sh
insmod kgdbstub.ko port=4447
```

Connect with GDB:

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
target remote ROUTER_IP:4447
```

## Documentation

| Guide | Description |
|-------|-------------|
| [Building](docs/building.md) | Docker build, artifact verification, runtime symbols, adding new targets |
| [Module Parameters](docs/module-params.md) | All `insmod` parameters, proc interfaces |
| [Connecting](docs/connecting.md) | GDB setup, pygdbmi-mcp, per-target endianness, limitations |
| [Trace Mode](docs/trace-mode.md) | Non-blocking tracepoint for hot paths, multi-shot ring, memory capture |
| [Design](docs/design.md) | Exception hooking, breakpoints, single-step, SMP collision, hardware watchpoints |
| [Testing](docs/testing.md) | Test contract, QEMU regression, MCP validation, live hardware qualification |

## License

GPL v2 — see [LICENSE](LICENSE).
