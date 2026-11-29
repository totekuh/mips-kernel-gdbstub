from __future__ import annotations

import hashlib
import json
import shutil
import stat
import struct
import subprocess
import sys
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
REPOSITORY = Path(__file__).resolve().parents[1]
CONVERTER = REPOSITORY / "tools" / "kallsyms_to_elf.py"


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
        parsed = parse_kallsyms(b"80008400 T ret_from_exception\n80008400 T ret_from_exception\n")
        self.assertEqual(len(parsed.symbols), 1)
        self.assertEqual(parsed.duplicate_entries, 1)

    def test_enforces_input_and_symbol_limits(self) -> None:
        with (
            patch("tools.kallsyms_to_elf.MAX_INPUT_BYTES", 8),
            self.assertRaisesRegex(ValueError, "input exceeds"),
        ):
            parse_kallsyms(b"80008400 T symbol\n")
        with (
            patch("tools.kallsyms_to_elf.MAX_SYMBOLS", 2),
            self.assertRaisesRegex(ValueError, "exceeds 2 symbols"),
        ):
            parse_kallsyms(b"80000000 T a\n80000004 T b\n80000008 T c\n")


class SymbolElfTests(unittest.TestCase):
    def setUp(self) -> None:
        self.symbols = parse_kallsyms(SAMPLE).symbols
        self.elf = build_elf(self.symbols)

    def test_emits_elf32_little_endian_mips32r2(self) -> None:
        self.assertEqual(self.elf[:7], b"\x7fELF\x01\x01\x01")
        self.assertEqual(struct.unpack_from("<H", self.elf, 18)[0], 8)
        self.assertEqual(struct.unpack_from("<I", self.elf, 36)[0], 0x70001001)

    def test_emits_elf32_big_endian_mips32r2(self) -> None:
        elf = build_elf(self.symbols, endian="big")
        self.assertEqual(elf[:7], b"\x7fELF\x01\x02\x01")
        self.assertEqual(struct.unpack_from(">H", elf, 18)[0], 8)
        self.assertEqual(struct.unpack_from(">I", elf, 36)[0], 0x70001001)

    def test_output_is_deterministic_after_input_normalization(self) -> None:
        lines = SAMPLE.splitlines()
        reordered = parse_kallsyms(b"\n".join(reversed(lines))).symbols
        self.assertEqual(build_elf(reordered), self.elf)

    def test_rejects_empty_symbol_set_and_section_overflow(self) -> None:
        with self.assertRaisesRegex(ValueError, "without symbols"):
            build_elf([])
        with (
            patch("tools.kallsyms_to_elf.MAX_ELF_SECTIONS", 5),
            self.assertRaisesRegex(ValueError, "too many.*sections"),
        ):
            build_elf(self.symbols)

    def test_handles_elf32_address_boundaries(self) -> None:
        top = parse_kallsyms(b"ffffffff T top\n").symbols
        section = _runtime_sections(top, _symbol_sizes(top))[0]
        self.assertEqual((section.address, section.size), (0xFFFFFFFC, 4))
        build_elf(top)

        full_span = parse_kallsyms(b"00000001 T low\nffffffff T high\n").symbols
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


class CommandLineTests(unittest.TestCase):
    def test_cli_failure_is_concise_and_preserves_existing_bundle(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "zeroed-kallsyms"
            output = root / "symbols.elf"
            json_path = output.with_suffix(".json")
            manifest_path = output.with_name("symbols.manifest.json")
            source.write_bytes(b"00000000 T hidden\n")
            for path in (output, json_path, manifest_path):
                path.write_bytes(b"previous-good-artifact")

            result = subprocess.run(
                [sys.executable, str(CONVERTER), "--output", str(output), source],
                capture_output=True,
                text=True,
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("capture as root or check kptr_restrict", result.stderr)
            self.assertNotIn("Traceback", result.stderr)
            for path in (output, json_path, manifest_path):
                self.assertEqual(path.read_bytes(), b"previous-good-artifact")

    def test_stdin_writes_complete_bundle_and_copyable_gdb_command(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "directory with spaces" / "symbols.elf"
            result = subprocess.run(
                [
                    sys.executable,
                    str(CONVERTER),
                    "--output",
                    str(output),
                    "--",
                    "-",
                ],
                input=SAMPLE,
                check=True,
                capture_output=True,
            )
            normalized = output.with_suffix(".json")
            manifest_path = output.with_name("symbols.manifest.json")
            manifest = json.loads(manifest_path.read_text())

            self.assertTrue(output.is_file())
            self.assertEqual(len(json.loads(normalized.read_text())), 5)
            self.assertEqual(manifest["source"], "stdin")
            self.assertEqual(
                manifest["elf_sha256"], hashlib.sha256(output.read_bytes()).hexdigest()
            )
            expected_command = f"GDB: add-symbol-file {json.dumps(str(output.resolve()))}"
            self.assertIn(expected_command.encode(), result.stdout)

    @unittest.skipUnless(shutil.which("make"), "make is unavailable")
    def test_make_target_handles_snapshot_and_output_paths_with_spaces(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "captured kallsyms table"
            output = root / "symbol bundle" / "kernel symbols.elf"
            source.write_bytes(SAMPLE)
            result = subprocess.run(
                [
                    "make",
                    "--no-print-directory",
                    "-s",
                    "symbols",
                    f"KALLSYMS={source}",
                    f"SYMBOL_OUTPUT={output}",
                ],
                cwd=REPOSITORY,
                check=True,
                capture_output=True,
                text=True,
            )

            self.assertTrue(output.is_file())
            self.assertTrue(output.with_suffix(".json").is_file())
            self.assertTrue(output.with_name("kernel symbols.manifest.json").is_file())
            self.assertIn("wrote 5 symbols", result.stdout)

    @unittest.skipUnless(shutil.which("make"), "make is unavailable")
    def test_make_target_explains_a_missing_snapshot(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            missing = Path(directory) / "not-there"
            result = subprocess.run(
                [
                    "make",
                    "--no-print-directory",
                    "-s",
                    "symbols",
                    f"KALLSYMS={missing}",
                ],
                cwd=REPOSITORY,
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("No readable kallsyms snapshot", result.stderr)
            self.assertIn("KALLSYMS=/path/to/snapshot", result.stderr)

    @unittest.skipUnless(shutil.which("gdb-multiarch"), "gdb-multiarch is unavailable")
    def test_printed_gdb_command_accepts_a_path_with_spaces(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "symbols with spaces.elf"
            converted = subprocess.run(
                [sys.executable, str(CONVERTER), "--output", str(output), "-"],
                input=SAMPLE,
                check=True,
                capture_output=True,
                text=False,
            )
            command = next(
                line.removeprefix("GDB: ")
                for line in converted.stdout.decode().splitlines()
                if line.startswith("GDB: ")
            )
            loaded = subprocess.run(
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
                    command,
                    "-ex",
                    "info address ret_from_exception",
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn("0x80008400", loaded.stdout)


if __name__ == "__main__":
    unittest.main()
