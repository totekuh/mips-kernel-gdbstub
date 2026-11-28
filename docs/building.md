# Building

Requires Docker.

## Module build

```sh
make                           # default: tplink-c20-v6
make TARGET=asus-rt-ax53u
make TARGET=fritzbox-7590
make list-targets              # show all profiles
```

Output lands in `output/` (TP-Link) or `output/<profile>/` (others).
Each build produces:

- `kgdbstub.ko` — the loadable kernel module
- `BUILDINFO` — toolchain, kernel, and target metadata
- `DEBIAN_PACKAGES` — exact Debian package versions used
- `SHA256SUMS` — integrity manifest

## Artifact verification

```sh
make verify                    # verify default target
make verify TARGET=asus-rt-ax53u
```

Checks SHA-256 hashes, vermagic, ELF flags, endianness, and the exact set of
undefined kernel symbols against `targets/<profile>/required_exports.txt`.

## Runtime symbols

Save the target's `/proc/kallsyms` locally and run:

```sh
make symbols KALLSYMS=/path/to/kallsyms
make symbols KALLSYMS=/path/to/kallsyms TARGET=asus-rt-ax53u
```

This creates an ELF with the selected profile's byte order for GDB and
normalized JSON for `pygdbmi-mcp` under the output directory.

## Target profiles

Each target under `targets/<name>/` pins:

| File | Purpose |
|------|---------|
| `target.mk` | Toolchain URLs/hashes, kernel source, QEMU topology |
| `target_config.h` | Compile-time defines (name, release, SMP, cache, watchpoints) |
| `configure-kernel.sh` | Kernel defconfig for the real module |
| `configure-qemu-kernel.sh` | Kernel defconfig for QEMU Malta guest |
| `required_exports.txt` | Exact undefined kernel symbols the `.ko` must have |

## Adding a new target

1. Create `targets/<name>/` with all five files above
2. Match the exact kernel release, vermagic, and ELF flags from the device
3. Pin toolchain versions and source hashes
4. `make TARGET=<name>` and `make verify TARGET=<name>`
5. `make qemu-test TARGET=<name>` before touching hardware
6. Qualify on the physical device before marking `live-verified`
