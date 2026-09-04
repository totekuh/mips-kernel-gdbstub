from __future__ import annotations

import shutil
import stat
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools.kallsyms_to_elf import (
    Symbol,
    _atomic_write,
    _runtime_sections,
    _symbol_sizes,
    _validate_paths,
    build_elf,
    parse_kallsyms,
)


SAMPLE = b"""\
80008400 T ret_from_exception
80008420 t local_helper
80310414 D init_mm
c0656000 T get_apidx_by_addr [mt_wifi]
c0656040 t module_local [mt_wifi]
00000000 T hidden_by_kptr_restrict
shell prompt garbage
"""


class ParseKallsymsTests(unittest.TestCase):
    def test_parses_core_modules_and_skips_capture_noise(self) -> None:
        parsed = parse_kallsyms(SAMPLE)
        self.assertEqual(len(parsed.symbols), 5)
        self.assertEqual(parsed.ignored_lines, 1)
        self.assertEqual(parsed.zero_addresses, 1)
        self.assertEqual({item.image for item in parsed.symbols}, {"kernel", "mt_wifi"})

    def test_strict_mode_rejects_capture_noise(self) -> None:
        with self.assertRaisesRegex(ValueError, "invalid kallsyms line 7"):
            parse_kallsyms(SAMPLE, strict=True)

    def test_zero_only_dump_explains_kptr_restriction_symptom(self) -> None:
        with self.assertRaisesRegex(ValueError, "all addresses were zero"):
            parse_kallsyms(b"00000000 T hidden\n")

    def test_rejects_64_bit_addresses(self) -> None:
        with self.assertRaisesRegex(ValueError, "non-MIPS32 address"):
            parse_kallsyms(b"ffffffff81000000 T too_wide\n")

    def test_deduplicates_identical_entries(self) -> None:
        parsed = parse_kallsyms(
            b"80008400 T ret_from_exception\n80008400 T ret_from_exception\n"
        )
        self.assertEqual(len(parsed.symbols), 1)
        self.assertEqual(parsed.duplicate_entries, 1)

    def test_enforces_input_and_symbol_limits(self) -> None:
        with patch("tools.kallsyms_to_elf.MAX_INPUT_BYTES", 8):
            with self.assertRaisesRegex(ValueError, "input exceeds"):
                parse_kallsyms(b"80008400 T symbol\n")
        with patch("tools.kallsyms_to_elf.MAX_SYMBOLS", 2):
            with self.assertRaisesRegex(ValueError, "exceeds 2 symbols"):
                parse_kallsyms(b"80000000 T a\n80000004 T b\n80000008 T c\n")


class SymbolElfTests(unittest.TestCase):
    def setUp(self) -> None:
        self.symbols = parse_kallsyms(SAMPLE).symbols
        self.elf = build_elf(self.symbols)

    def test_emits_elf32_little_endian_mips32r2(self) -> None:
        self.assertEqual(self.elf[:7], b"\x7fELF\x01\x01\x01")
        self.assertEqual(struct.unpack_from("<H", self.elf, 18)[0], 8)
        self.assertEqual(struct.unpack_from("<I", self.elf, 36)[0], 0x70001001)

    def test_output_is_deterministic_after_input_normalization(self) -> None:
        lines = SAMPLE.splitlines()
        reordered = parse_kallsyms(b"\n".join(reversed(lines))).symbols
        self.assertEqual(build_elf(reordered), self.elf)

    def test_rejects_empty_symbol_set_and_section_overflow(self) -> None:
        with self.assertRaisesRegex(ValueError, "without symbols"):
            build_elf([])
        with patch("tools.kallsyms_to_elf.MAX_ELF_SECTIONS", 5):
            with self.assertRaisesRegex(ValueError, "too many.*sections"):
                build_elf(self.symbols)

    def test_handles_elf32_address_boundaries(self) -> None:
        top = parse_kallsyms(b"ffffffff T top\n").symbols
        section = _runtime_sections(top, _symbol_sizes(top))[0]
        self.assertEqual((section.address, section.size), (0xFFFFFFFC, 4))
        build_elf(top)

        full_span = parse_kallsyms(
            b"00000001 T low\nffffffff T high\n"
        ).symbols
        with self.assertRaisesRegex(ValueError, "span too much"):
            build_elf(full_span)

    def test_sanitized_module_section_names_remain_unique(self) -> None:
        symbols = [
            Symbol(0xC0000000, "T", "first", "foo/bar"),
            Symbol(0xC0010000, "T", "second", "foo_bar"),
        ]
        sections = _runtime_sections(symbols, _symbol_sizes(symbols))
        self.assertEqual(len({section.name for section in sections}), 2)

    def test_generated_artifacts_are_world_readable(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "symbols.elf"
            _atomic_write(path, self.elf)
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o644)

    def test_refuses_output_collisions_and_input_overwrite(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "kallsyms"
            elf = root / "symbols.elf"
            source.write_text("80008400 T symbol\n")
            with self.assertRaisesRegex(ValueError, "must be distinct"):
                _validate_paths(source, [elf, elf, root / "symbols.manifest.json"])
            with self.assertRaisesRegex(ValueError, "overwrite the kallsyms input"):
                _validate_paths(source, [source, root / "symbols.json", elf])

    @unittest.skipUnless(shutil.which("readelf"), "readelf is unavailable")
    def test_readelf_sees_functions_objects_and_module_sections(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "symbols.elf"
            path.write_bytes(self.elf)
            result = subprocess.run(
                ["readelf", "-Ws", str(path)],
                check=True,
                capture_output=True,
                text=True,
            )
        self.assertIn("FUNC", result.stdout)
        self.assertIn("OBJECT", result.stdout)
        self.assertIn("ret_from_exception", result.stdout)
        self.assertIn("get_apidx_by_addr", result.stdout)

    @unittest.skipUnless(shutil.which("gdb-multiarch"), "gdb-multiarch is unavailable")
    def test_gdb_resolves_core_and_module_addresses(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "symbols.elf"
            path.write_bytes(self.elf)
            result = subprocess.run(
                [
                    "gdb-multiarch",
                    "-q",
                    "-nx",
                    "-batch",
                    "-ex",
                    "set architecture mips:isa32r2",
                    "-ex",
                    "set endian little",
                    "-ex",
                    f"add-symbol-file {path}",
                    "-ex",
                    "info symbol 0x80008404",
                    "-ex",
                    "info symbol 0xc0656020",
                ],
                check=True,
                capture_output=True,
                text=True,
            )
        self.assertIn("ret_from_exception + 4", result.stdout)
        self.assertIn("get_apidx_by_addr + 32", result.stdout)


if __name__ == "__main__":
    unittest.main()
