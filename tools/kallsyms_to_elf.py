#!/usr/bin/env python3
"""Turn a Linux /proc/kallsyms snapshot into a GDB symbol companion."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path


ELF_HEADER_SIZE = 52
SECTION_HEADER_SIZE = 40
ELF_FLAGS_MIPS32R2_O32 = 0x70001001
SHN_ABS = 0xFFF1
MAX_INPUT_BYTES = 64 * 1024 * 1024
MAX_SYMBOLS = 100_000
MAX_ELF_SECTIONS = 0xFF00
ELF32_ADDRESS_LIMIT = 1 << 32

KALLSYMS_LINE = re.compile(
    r"^\s*([0-9a-fA-F]+)\s+(\S)\s+(\S+)(?:\s+\[([^\]]+)\])?\s*$"
)
TEXT_TYPES = frozenset("TtWw")
RODATA_TYPES = frozenset("Rr")
DATA_TYPES = frozenset("DdGgVv")
BSS_TYPES = frozenset("BbCcSs")
ABS_TYPES = frozenset("Aa")
OBJECT_TYPES = RODATA_TYPES | DATA_TYPES | BSS_TYPES | frozenset("Vv")
WEAK_TYPES = frozenset("WwVv")


@dataclass(frozen=True)
class Symbol:
    address: int
    type_code: str
    name: str
    owner: str | None

    @property
    def image(self) -> str:
        return self.owner or "kernel"

    @property
    def category(self) -> str:
        if self.type_code in TEXT_TYPES:
            return "text"
        if self.type_code in RODATA_TYPES:
            return "rodata"
        if self.type_code in DATA_TYPES:
            return "data"
        if self.type_code in BSS_TYPES:
            return "bss"
        if self.type_code in ABS_TYPES:
            return "absolute"
        return "other"

    @property
    def binding(self) -> int:
        if self.type_code in WEAK_TYPES:
            return 2  # STB_WEAK
        return 0 if self.type_code.islower() else 1  # STB_LOCAL/STB_GLOBAL

    @property
    def elf_type(self) -> int:
        if self.type_code in TEXT_TYPES:
            return 2  # STT_FUNC
        if self.type_code in OBJECT_TYPES:
            return 1  # STT_OBJECT
        return 0  # STT_NOTYPE


@dataclass
class ParseResult:
    symbols: list[Symbol]
    ignored_lines: int
    zero_addresses: int
    duplicate_entries: int


@dataclass(frozen=True)
class RuntimeSection:
    name: str
    image: str
    category: str
    address: int
    size: int
    flags: int


def parse_kallsyms(data: bytes, *, strict: bool = False) -> ParseResult:
    if len(data) > MAX_INPUT_BYTES:
        raise ValueError(f"kallsyms input exceeds {MAX_INPUT_BYTES // (1024 * 1024)} MiB")
    symbols: list[Symbol] = []
    seen: set[Symbol] = set()
    ignored = 0
    zeroes = 0
    duplicates = 0

    for line_number, raw_line in enumerate(data.decode("utf-8", "replace").splitlines(), 1):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        match = KALLSYMS_LINE.fullmatch(line)
        if match is None:
            if strict:
                raise ValueError(f"invalid kallsyms line {line_number}: {raw_line!r}")
            ignored += 1
            continue
        address = int(match.group(1), 16)
        if address == 0:
            zeroes += 1
            continue
        if address > 0xFFFFFFFF:
            raise ValueError(
                f"line {line_number} contains a non-MIPS32 address: {address:#x}"
            )
        symbol = Symbol(address, match.group(2), match.group(3), match.group(4))
        if symbol in seen:
            duplicates += 1
            continue
        seen.add(symbol)
        symbols.append(symbol)
        if len(symbols) > MAX_SYMBOLS:
            raise ValueError(f"kallsyms input exceeds {MAX_SYMBOLS} symbols")

    if not symbols:
        suffix = (
            "; all addresses were zero (capture as root or check kptr_restrict)"
            if zeroes
            else ""
        )
        raise ValueError(f"no usable symbols found{suffix}")
    symbols.sort(key=lambda item: (item.address, item.image, item.name, item.type_code))
    return ParseResult(symbols, ignored, zeroes, duplicates)


def _safe_section_component(value: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_.-]", "_", value).strip(".") or "unnamed"
    return cleaned[:80]


def _symbol_sizes(symbols: list[Symbol]) -> dict[tuple[str, str, int], int]:
    """Infer function extents within one image; object sizes remain unknown."""
    addresses: dict[tuple[str, str], list[int]] = defaultdict(list)
    for symbol in symbols:
        if symbol.category == "text":
            addresses[(symbol.image, symbol.category)].append(symbol.address)

    sizes: dict[tuple[str, str, int], int] = {}
    for (image, category), values in addresses.items():
        ordered = sorted(set(values))
        for current, following in zip(ordered, ordered[1:]):
            sizes[(image, category, current)] = following - current
    return sizes


def _runtime_sections(
    symbols: list[Symbol], sizes: dict[tuple[str, str, int], int]
) -> list[RuntimeSection]:
    grouped: dict[tuple[str, str], list[Symbol]] = defaultdict(list)
    for symbol in symbols:
        if symbol.category != "absolute":
            grouped[(symbol.image, symbol.category)].append(symbol)

    flags_by_category = {
        "text": 0x2 | 0x4,  # SHF_ALLOC | SHF_EXECINSTR
        "rodata": 0x2,
        "data": 0x2 | 0x1,  # SHF_ALLOC | SHF_WRITE
        "bss": 0x2 | 0x1,
        "other": 0x2,
    }
    sections: list[RuntimeSection] = []
    used_names: set[str] = set()
    for (image, category), entries in sorted(
        grouped.items(), key=lambda item: (min(sym.address for sym in item[1]), item[0])
    ):
        base_name = f".ks.{_safe_section_component(image)}.{category}"
        name = base_name
        if name in used_names:
            digest = hashlib.sha1(f"{image}\0{category}".encode()).hexdigest()[:8]
            name = f"{base_name}.{digest}"
        used_names.add(name)
        start = min(item.address for item in entries) & ~3
        end = min(
            ELF32_ADDRESS_LIMIT,
            max(
                item.address + max(4, sizes.get((image, category, item.address), 0))
                for item in entries
            ),
        )
        size = end - start
        if size > 0xFFFFFFFF:
            raise ValueError(
                f"{image} {category} symbols span too much of the ELF32 address space"
            )
        sections.append(
            RuntimeSection(
                name=name,
                image=image,
                category=category,
                address=start,
                size=size,
                flags=flags_by_category[category],
            )
        )
    return sections


def _string_table(values: list[str]) -> tuple[bytes, dict[str, int]]:
    data = bytearray(b"\0")
    offsets: dict[str, int] = {"": 0}
    for value in values:
        if value in offsets:
            continue
        offsets[value] = len(data)
        data.extend(value.encode("utf-8", "replace"))
        data.append(0)
    return bytes(data), offsets


def _align(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def build_elf(symbols: list[Symbol], *, endian: str = "little") -> bytes:
    if not symbols:
        raise ValueError("cannot build an ELF without symbols")
    if endian not in {"little", "big"}:
        raise ValueError(f"unsupported ELF endianness: {endian}")
    prefix = "<" if endian == "little" else ">"
    sizes = _symbol_sizes(symbols)
    runtime_sections = _runtime_sections(symbols, sizes)
    if len(runtime_sections) + 4 >= MAX_ELF_SECTIONS:
        raise ValueError("too many kernel/module sections for ELF32")
    section_index = {
        (section.image, section.category): index
        for index, section in enumerate(runtime_sections, 1)
    }

    local_symbols = [item for item in symbols if item.binding == 0]
    external_symbols = [item for item in symbols if item.binding != 0]
    ordered_symbols = local_symbols + external_symbols
    strtab, string_offsets = _string_table([item.name for item in ordered_symbols])

    symtab = bytearray(b"\0" * 16)  # STN_UNDEF
    for index, section in enumerate(runtime_sections, 1):
        symtab.extend(
            struct.pack(f"{prefix}IIIBBH", 0, section.address, 0, 3, 0, index)
        )  # STT_SECTION
    for symbol in ordered_symbols:
        shndx = (
            SHN_ABS
            if symbol.category == "absolute"
            else section_index[(symbol.image, symbol.category)]
        )
        size = sizes.get((symbol.image, symbol.category, symbol.address), 0)
        info = (symbol.binding << 4) | symbol.elf_type
        symtab.extend(
            struct.pack(
                f"{prefix}IIIBBH",
                string_offsets[symbol.name],
                symbol.address,
                size,
                info,
                0,
                shndx,
            )
        )

    metadata_names = [".symtab", ".strtab", ".shstrtab"]
    all_section_names = [section.name for section in runtime_sections] + metadata_names
    shstrtab, section_name_offsets = _string_table(all_section_names)

    runtime_count = len(runtime_sections)
    symtab_index = runtime_count + 1
    strtab_index = runtime_count + 2
    shstrtab_index = runtime_count + 3
    section_count = runtime_count + 4  # NULL plus the sections above

    symtab_offset = _align(ELF_HEADER_SIZE, 4)
    strtab_offset = symtab_offset + len(symtab)
    shstrtab_offset = strtab_offset + len(strtab)
    section_headers_offset = _align(shstrtab_offset + len(shstrtab), 4)

    output = bytearray(section_headers_offset + section_count * SECTION_HEADER_SIZE)
    output[symtab_offset : symtab_offset + len(symtab)] = symtab
    output[strtab_offset : strtab_offset + len(strtab)] = strtab
    output[shstrtab_offset : shstrtab_offset + len(shstrtab)] = shstrtab

    data_encoding = b"\x01" if endian == "little" else b"\x02"
    ident = b"\x7fELF\x01" + data_encoding + b"\x01" + b"\0" * 9
    output[:ELF_HEADER_SIZE] = struct.pack(
        f"{prefix}16sHHIIIIIHHHHHH",
        ident,
        2,  # ET_EXEC
        8,  # EM_MIPS
        1,
        0,
        0,
        section_headers_offset,
        ELF_FLAGS_MIPS32R2_O32,
        ELF_HEADER_SIZE,
        0,
        0,
        SECTION_HEADER_SIZE,
        section_count,
        shstrtab_index,
    )

    headers: list[bytes] = [b"\0" * SECTION_HEADER_SIZE]
    nobits_offset = shstrtab_offset + len(shstrtab)
    for section in runtime_sections:
        headers.append(
            struct.pack(
                f"{prefix}IIIIIIIIII",
                section_name_offsets[section.name],
                8,  # SHT_NOBITS: addresses exist on target, bytes do not live here
                section.flags,
                section.address,
                nobits_offset,
                section.size,
                0,
                0,
                4,
                0,
            )
        )
    first_external = 1 + runtime_count + len(local_symbols)
    headers.extend(
        [
            struct.pack(
                f"{prefix}IIIIIIIIII",
                section_name_offsets[".symtab"],
                2,
                0,
                0,
                symtab_offset,
                len(symtab),
                strtab_index,
                first_external,
                4,
                16,
            ),
            struct.pack(
                f"{prefix}IIIIIIIIII",
                section_name_offsets[".strtab"],
                3,
                0,
                0,
                strtab_offset,
                len(strtab),
                0,
                0,
                1,
                0,
            ),
            struct.pack(
                f"{prefix}IIIIIIIIII",
                section_name_offsets[".shstrtab"],
                3,
                0,
                0,
                shstrtab_offset,
                len(shstrtab),
                0,
                0,
                1,
                0,
            ),
        ]
    )
    for index, header in enumerate(headers):
        start = section_headers_offset + index * SECTION_HEADER_SIZE
        output[start : start + SECTION_HEADER_SIZE] = header
    return bytes(output)


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        os.fchmod(descriptor, 0o644)
        with os.fdopen(descriptor, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, path)
    except BaseException:
        Path(temporary).unlink(missing_ok=True)
        raise


def _json_symbols(
    symbols: list[Symbol], sizes: dict[tuple[str, str, int], int]
) -> list[dict[str, object]]:
    return [
        {
            "address": f"0x{symbol.address:08x}",
            "name": symbol.name,
            "type": symbol.type_code,
            "kind": (
                "function"
                if symbol.elf_type == 2
                else "object" if symbol.elf_type == 1 else "unknown"
            ),
            "binding": (
                "weak" if symbol.binding == 2 else "local" if symbol.binding == 0 else "global"
            ),
            "owner": symbol.image,
            "size": sizes.get((symbol.image, symbol.category, symbol.address), 0),
        }
        for symbol in symbols
    ]


def _default_sidecar(output: Path, suffix: str) -> Path:
    return output.with_suffix(suffix)


def _validate_paths(source: Path | None, outputs: list[Path]) -> None:
    resolved_outputs = [path.resolve() for path in outputs]
    if len(set(resolved_outputs)) != len(resolved_outputs):
        raise ValueError("ELF, JSON, and manifest output paths must be distinct")
    if source is not None and source.resolve() in resolved_outputs:
        raise ValueError("an output path would overwrite the kallsyms input")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", help="kallsyms snapshot, or - for standard input")
    parser.add_argument(
        "-o", "--output", default="output/kernel-symbols.elf", help="output ELF path"
    )
    parser.add_argument("--json", dest="json_path", help="normalized JSON output path")
    parser.add_argument("--manifest", help="manifest output path")
    parser.add_argument(
        "--strict", action="store_true", help="reject rather than ignore non-kallsyms lines"
    )
    parser.add_argument("--endian", choices=("little", "big"), default="little")
    args = parser.parse_args()

    input_path = None if args.input == "-" else Path(args.input).expanduser()
    source_name = "stdin" if input_path is None else str(input_path.resolve())
    source = sys.stdin.buffer.read() if input_path is None else input_path.read_bytes()
    parsed = parse_kallsyms(source, strict=args.strict)
    sizes = _symbol_sizes(parsed.symbols)
    elf = build_elf(parsed.symbols, endian=args.endian)

    output = Path(args.output).expanduser()
    json_path = (
        Path(args.json_path).expanduser()
        if args.json_path
        else _default_sidecar(output, ".json")
    )
    manifest_path = (
        Path(args.manifest).expanduser()
        if args.manifest
        else output.with_name(f"{output.stem}.manifest.json")
    )
    _validate_paths(input_path, [output, json_path, manifest_path])
    json_data = (json.dumps(_json_symbols(parsed.symbols, sizes), indent=2) + "\n").encode()

    owners = Counter(symbol.image for symbol in parsed.symbols)
    manifest = {
        "schema": 1,
        "source": source_name,
        "source_sha256": hashlib.sha256(source).hexdigest(),
        "architecture": "mips:isa32r2",
        "bits": 32,
        "endian": args.endian,
        "symbols": len(parsed.symbols),
        "owners": dict(sorted(owners.items())),
        "ignored_lines": parsed.ignored_lines,
        "zero_addresses": parsed.zero_addresses,
        "duplicate_entries": parsed.duplicate_entries,
        "elf": output.name,
        "elf_sha256": hashlib.sha256(elf).hexdigest(),
        "json": json_path.name,
        "json_sha256": hashlib.sha256(json_data).hexdigest(),
    }
    manifest_data = (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode()

    _atomic_write(output, elf)
    _atomic_write(json_path, json_data)
    _atomic_write(manifest_path, manifest_data)
    print(
        f"wrote {len(parsed.symbols)} symbols from {len(owners)} images to {output}"
    )
    if parsed.ignored_lines or parsed.zero_addresses or parsed.duplicate_entries:
        print(
            "skipped "
            f"{parsed.ignored_lines} non-symbol lines, "
            f"{parsed.zero_addresses} zero addresses, "
            f"{parsed.duplicate_entries} duplicates"
        )
    print(f"MCP JSON: {json_path}")
    print(f"manifest: {manifest_path}")
    print(f"GDB: add-symbol-file {json.dumps(str(output.resolve()))}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as error:
        raise SystemExit(f"error: {error}") from error
