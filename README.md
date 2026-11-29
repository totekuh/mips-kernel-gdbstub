# mips-kernel-gdbstub

[![CI](https://github.com/totekuh/mips-kernel-gdbstub/actions/workflows/ci.yml/badge.svg)](https://github.com/totekuh/mips-kernel-gdbstub/actions)
[![License](https://img.shields.io/github/license/totekuh/mips-kernel-gdbstub)](LICENSE)

Loadable MIPS32r2 kernel module implementing a GDB Remote Serial Protocol stub
over TCP. Builds per-target `.ko` artifacts inside Docker with pinned
toolchains. Runs on real consumer routers. No authentication — lab use only.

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

## Testing

```sh
make test                      # 101 host-side unit tests
make verify-formal             # 48 Spin + CBMC formal proofs
make e2e                       # 3-target QEMU regression (all kernels)
make qemu-test                 # QEMU regression for current TARGET
```

The test suite covers:

- **Unit tests** — RSP framing, trace report parsing, kernel failure detection, module verification
- **Formal verification** — Spin models for SMP concurrency (trap ownership, shutdown, non-owner step, allow_atomic, resume failure, watchpoint livelock, seqcount barriers) and CBMC harnesses for instruction decoding (branch decoder, control step, breakpoint table, EPC validation, trace init)
- **QEMU e2e** — cold-boot integration with real GDB, RSP protocol edge cases, software breakpoints, hardware watchpoints, SMP collision, single-step across all branch types, trace mode, timeout recovery, parameter validation
- **Live-stub RSP** — 40+ protocol assertions covering register, memory, breakpoint, watchpoint, resume, and error paths

## Documentation

| Guide | Description |
|-------|-------------|
| [Building](docs/building.md) | Docker build, artifact verification, runtime symbols, adding new targets |
| [Module Parameters](docs/module-params.md) | All `insmod` parameters, proc interfaces |
| [Connecting](docs/connecting.md) | GDB setup, pygdbmi-mcp, per-target endianness, limitations |
| [Trace Mode](docs/trace-mode.md) | Non-blocking tracepoint for hot paths, multi-shot ring, memory capture |
| [Design](docs/design.md) | Exception hooking, breakpoints, single-step, SMP collision, hardware watchpoints |
| [Testing](docs/testing.md) | Test contract, QEMU regression, MCP validation, live hardware qualification |

## CI

On every push: unit tests with 80% coverage gate, formal verification (Spin + CBMC), and Docker build matrix for all 3 targets. On tag push `v*`: GitHub release with `.ko` + SHA256SUMS + BUILDINFO for each target.

## License

GPL-2.0-only — see [LICENSE](LICENSE).
