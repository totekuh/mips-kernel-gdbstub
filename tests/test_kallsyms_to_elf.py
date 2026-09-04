from __future__ import annotations

import shutil
import stat
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from tools.kallsyms_to_elf import _atomic_write, build_elf, parse_kallsyms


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


class SymbolElfTests(unittest.TestCase):
    def setUp(self) -> None:
        self.symbols = parse_kallsyms(SAMPLE).symbols
        self.elf = build_elf(self.symbols)

    def test_emits_elf32_little_endian_mips32r2(self) -> None:
        self.assertEqual(self.elf[:7], b"\x7fELF\x01\x01\x01")
        self.assertEqual(struct.unpack_from("<H", self.elf, 18)[0], 8)
        self.assertEqual(struct.unpack_from("<I", self.elf, 36)[0], 0x70001001)

    def test_generated_artifacts_are_world_readable(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "symbols.elf"
            _atomic_write(path, self.elf)
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o644)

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
