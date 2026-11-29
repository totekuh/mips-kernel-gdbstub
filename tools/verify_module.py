#!/usr/bin/env python3
"""Verify a built target artifact without trusting shell pipelines."""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
from pathlib import Path


def command(*argv: str) -> str:
    result = subprocess.run(argv, check=True, capture_output=True, text=True)
    return result.stdout


def verify_hashes(directory: Path) -> None:
    manifest = directory / "SHA256SUMS"
    if not manifest.is_file():
        raise ValueError(f"missing checksum manifest: {manifest}")
    checked: set[str] = set()
    for line_number, raw_line in enumerate(
        manifest.read_text(encoding="ascii").splitlines(), start=1
    ):
        fields = raw_line.split(maxsplit=1)
        if len(fields) != 2 or len(fields[0]) != 64:
            raise ValueError(f"malformed SHA256SUMS line {line_number}")
        relative = fields[1].lstrip("*")
        path = Path(relative)
        if path.is_absolute() or ".." in path.parts or len(path.parts) != 1:
            raise ValueError(f"unsafe checksum path on line {line_number}: {relative}")
        artifact = directory / path
        actual = hashlib.sha256(artifact.read_bytes()).hexdigest()
        if actual != fields[0].lower():
            raise ValueError(f"checksum mismatch: {artifact}")
        checked.add(relative)
    if "kgdbstub.ko" not in checked:
        raise ValueError(f"SHA256SUMS does not list kgdbstub.ko: {manifest}")


def buildinfo(directory: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in (directory / "BUILDINFO").read_text(encoding="utf-8").splitlines():
        key, separator, value = line.partition("=")
        if not separator or not key or key in result:
            raise ValueError(f"malformed BUILDINFO entry: {line!r}")
        result[key] = value
    return result


def parse_undefined_symbols(symbol_table: str) -> set[str]:
    symbols: set[str] = set()
    for line in symbol_table.splitlines():
        fields = line.split()
        if len(fields) >= 8 and fields[6] == "UND":
            symbols.add(fields[7])
    return symbols


def required_exports(path: Path) -> set[str]:
    symbols: set[str] = set()
    for line_number, raw_line in enumerate(
        path.read_text(encoding="ascii").splitlines(), start=1
    ):
        symbol = raw_line.strip()
        if not symbol or symbol.startswith("#"):
            continue
        if not re.fullmatch(r"[A-Za-z0-9_.]+", symbol):
            raise ValueError(
                f"malformed required export on line {line_number}: {symbol!r}"
            )
        if symbol in symbols:
            raise ValueError(f"duplicate required export: {symbol}")
        symbols.add(symbol)
    if not symbols:
        raise ValueError(f"empty required-export manifest: {path}")
    return symbols


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--directory", type=Path, required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--expected-vermagic", required=True)
    parser.add_argument("--expected-elf-flags", required=True)
    parser.add_argument("--expected-endian", choices=("little", "big"), default="little")
    parser.add_argument("--required-exports", type=Path, required=True)
    args = parser.parse_args()

    directory = args.directory.resolve()
    module = directory / "kgdbstub.ko"
    verify_hashes(directory)
    info = buildinfo(directory)
    if info.get("target_profile") != args.target:
        raise ValueError(
            f"artifact target is {info.get('target_profile')!r}, expected {args.target!r}"
        )

    file_output = command("file", str(module)).strip()
    elf_header = command("readelf", "-h", str(module))
    symbol_table = command("readelf", "-Ws", str(module))
    vermagic = command("modinfo", "-F", "vermagic", str(module)).strip()
    elf_class = "LSB" if args.expected_endian == "little" else "MSB"
    if f"ELF 32-bit {elf_class} relocatable" not in file_output or "MIPS" not in file_output:
        raise ValueError(f"wrong module format: {file_output}")
    for required in (
        "Class:                             ELF32",
        f"{args.expected_endian} endian",
        "MIPS",
    ):
        if required.lower() not in elf_header.lower():
            raise ValueError(f"ELF header lacks {required!r}")
    flags_match = re.search(r"Flags:\s+(0x[0-9a-fA-F]+)", elf_header)
    if not flags_match or flags_match.group(1).lower() != args.expected_elf_flags.lower():
        got = flags_match.group(1) if flags_match else "missing"
        raise ValueError(
            f"ELF flags mismatch: got {got}, expected {args.expected_elf_flags}"
        )
    if vermagic != args.expected_vermagic.rstrip():
        raise ValueError(
            f"vermagic mismatch: got {vermagic!r}, expected {args.expected_vermagic.rstrip()!r}"
        )
    actual_exports = parse_undefined_symbols(symbol_table)
    expected_exports = required_exports(args.required_exports)
    if actual_exports != expected_exports:
        raise ValueError(
            "kernel export dependency drift: "
            f"unexpected={sorted(actual_exports - expected_exports)}, "
            f"missing={sorted(expected_exports - actual_exports)}"
        )

    print(file_output)
    print(f"target={args.target} status={info.get('target_status', 'unknown')}")
    print(f"vermagic={vermagic}")
    print(f"kernel_exports={len(actual_exports)} elf_flags={flags_match.group(1)}")
    print("artifact verification: PASS")


if __name__ == "__main__":
    main()
