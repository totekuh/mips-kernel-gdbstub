from __future__ import annotations

import hashlib
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools.verify_module import (
    buildinfo,
    command,
    parse_undefined_symbols,
    required_exports,
    verify_hashes,
)


class VerifyModuleTests(unittest.TestCase):
    def test_hash_manifest_accepts_matching_flat_artifact(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            data = b"boring artifact"
            (root / "kgdbstub.ko").write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            (root / "SHA256SUMS").write_text(f"{digest}  kgdbstub.ko\n", encoding="ascii")
            verify_hashes(root)

    def test_hash_manifest_rejects_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SHA256SUMS").write_text(f"{'0' * 64}  ../module.ko\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "unsafe checksum path"):
                verify_hashes(root)

    def test_hash_manifest_rejects_missing_manifest(self) -> None:
        with (
            tempfile.TemporaryDirectory() as temporary,
            self.assertRaisesRegex(ValueError, "missing checksum manifest"),
        ):
            verify_hashes(Path(temporary))

    def test_hash_manifest_rejects_malformed_line(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SHA256SUMS").write_text("bad line\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "malformed SHA256SUMS"):
                verify_hashes(root)

    def test_hash_manifest_rejects_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "module.ko").write_bytes(b"real data")
            (root / "SHA256SUMS").write_text(f"{'a' * 64}  module.ko\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                verify_hashes(root)

    def test_hash_manifest_rejects_absolute_path(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SHA256SUMS").write_text(f"{'0' * 64}  /etc/passwd\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "unsafe checksum path"):
                verify_hashes(root)

    def test_hash_manifest_strips_star_prefix(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            data = b"binary artifact"
            (root / "kgdbstub.ko").write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            (root / "SHA256SUMS").write_text(f"{digest} *kgdbstub.ko\n", encoding="ascii")
            verify_hashes(root)

    def test_buildinfo_rejects_duplicate_keys(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "BUILDINFO").write_text("target=a\ntarget=b\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "malformed BUILDINFO"):
                buildinfo(root)

    def test_buildinfo_rejects_missing_separator(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "BUILDINFO").write_text("no-equals\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "malformed BUILDINFO"):
                buildinfo(root)

    def test_buildinfo_parses_valid_entries(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "BUILDINFO").write_text(
                "target_profile=tplink\nkernel=2.6.36\n", encoding="utf-8"
            )
            result = buildinfo(root)
            self.assertEqual(result, {"target_profile": "tplink", "kernel": "2.6.36"})

    def test_parses_only_undefined_symbols(self) -> None:
        table = """
Num: Value Size Type Bind Vis Ndx Name
  1: 00000000 0 NOTYPE GLOBAL DEFAULT UND printk
  2: 00000010 4 FUNC GLOBAL DEFAULT 1 local_function
  3: 00000000 0 NOTYPE GLOBAL DEFAULT UND probe_kernel_read
"""
        self.assertEqual(parse_undefined_symbols(table), {"printk", "probe_kernel_read"})

    def test_parse_undefined_symbols_empty(self) -> None:
        self.assertEqual(parse_undefined_symbols(""), set())

    def test_required_exports_rejects_duplicates(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exports.txt"
            path.write_text("printk\n# comment\nprintk\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "duplicate required export"):
                required_exports(path)

    def test_required_exports_rejects_empty(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exports.txt"
            path.write_text("# only comments\n\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "empty required-export"):
                required_exports(path)

    def test_required_exports_rejects_malformed_symbol(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exports.txt"
            path.write_text("printk\nbad symbol!\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "malformed required export"):
                required_exports(path)

    def test_required_exports_valid(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exports.txt"
            path.write_text("printk\n# comment\nprobe_kernel_read\n", encoding="ascii")
            self.assertEqual(required_exports(path), {"printk", "probe_kernel_read"})

    def test_hash_manifest_rejects_empty_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SHA256SUMS").write_text("", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "does not list kgdbstub.ko"):
                verify_hashes(root)

    def test_hash_manifest_rejects_missing_module(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            data = b"some buildinfo"
            (root / "BUILDINFO").write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            (root / "SHA256SUMS").write_text(f"{digest}  BUILDINFO\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "does not list kgdbstub.ko"):
                verify_hashes(root)

    def test_command_runs_subprocess(self) -> None:
        output = command("echo", "hello")
        self.assertEqual(output.strip(), "hello")

    def _make_valid_directory(self, root: Path, target: str = "tplink-c20-v6") -> Path:
        data = b"fake module"
        (root / "kgdbstub.ko").write_bytes(data)
        digest = hashlib.sha256(data).hexdigest()
        (root / "SHA256SUMS").write_text(f"{digest}  kgdbstub.ko\n", encoding="ascii")
        (root / "BUILDINFO").write_text(
            f"target_profile={target}\ntarget_status=live\n",
            encoding="utf-8",
        )
        exports = root / "exports.txt"
        exports.write_text("printk\nprobe_kernel_read\n", encoding="ascii")
        return exports

    def test_main_target_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root, target="wrong-target")
            with patch(
                "sys.argv",
                [
                    "verify_module.py",
                    "--directory",
                    str(root),
                    "--target",
                    "tplink-c20-v6",
                    "--expected-vermagic",
                    "2.6.36",
                    "--expected-elf-flags",
                    "0x50001007",
                    "--required-exports",
                    str(exports),
                ],
            ):
                from tools.verify_module import main

                with self.assertRaisesRegex(ValueError, "artifact target"):
                    main()

    def test_main_full_pass(self) -> None:
        from tools.verify_module import main

        file_output = "kgdbstub.ko: ELF 32-bit LSB relocatable, MIPS, version 1"
        elf_header = (
            "Class:                             ELF32\n"
            "Data:                            2's complement, little endian\n"
            "Machine:                           MIPS R3000\n"
            "Flags:                             0x50001007\n"
        )
        symbol_table = (
            "  1: 00000000 0 NOTYPE GLOBAL DEFAULT UND printk\n"
            "  2: 00000000 0 NOTYPE GLOBAL DEFAULT UND probe_kernel_read\n"
        )

        def fake_command(*argv: str) -> str:
            prog = argv[0]
            if prog == "file":
                return file_output
            elif prog == "readelf":
                if "-h" in argv:
                    return elf_header
                return symbol_table
            elif prog == "modinfo":
                return "2.6.36 mod_unload MIPS32_R2 32BIT"
            return ""

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root)
            with (
                patch(
                    "sys.argv",
                    [
                        "verify_module.py",
                        "--directory",
                        str(root),
                        "--target",
                        "tplink-c20-v6",
                        "--expected-vermagic",
                        "2.6.36 mod_unload MIPS32_R2 32BIT",
                        "--expected-elf-flags",
                        "0x50001007",
                        "--required-exports",
                        str(exports),
                    ],
                ),
                patch("tools.verify_module.command", side_effect=fake_command),
            ):
                main()

    def test_main_wrong_format(self) -> None:
        from tools.verify_module import main

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root)
            with (
                patch(
                    "sys.argv",
                    [
                        "verify_module.py",
                        "--directory",
                        str(root),
                        "--target",
                        "tplink-c20-v6",
                        "--expected-vermagic",
                        "2.6.36",
                        "--expected-elf-flags",
                        "0x50001007",
                        "--required-exports",
                        str(exports),
                    ],
                ),
                patch(
                    "tools.verify_module.command",
                    return_value="kgdbstub.ko: data",
                ),
                self.assertRaisesRegex(ValueError, "wrong module format"),
            ):
                main()

    def test_main_elf_flags_mismatch(self) -> None:
        from tools.verify_module import main

        file_output = "kgdbstub.ko: ELF 32-bit LSB relocatable, MIPS, version 1"
        elf_header = (
            "Class:                             ELF32\n"
            "Data:                            2's complement, little endian\n"
            "Machine:                           MIPS R3000\n"
            "Flags:                             0xdeadbeef\n"
        )

        def fake_command(*argv: str) -> str:
            if argv[0] == "file":
                return file_output
            return elf_header

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root)
            with (
                patch(
                    "sys.argv",
                    [
                        "verify_module.py",
                        "--directory",
                        str(root),
                        "--target",
                        "tplink-c20-v6",
                        "--expected-vermagic",
                        "2.6.36",
                        "--expected-elf-flags",
                        "0x50001007",
                        "--required-exports",
                        str(exports),
                    ],
                ),
                patch("tools.verify_module.command", side_effect=fake_command),
                self.assertRaisesRegex(ValueError, "ELF flags mismatch"),
            ):
                main()

    def test_main_vermagic_mismatch(self) -> None:
        from tools.verify_module import main

        file_output = "kgdbstub.ko: ELF 32-bit LSB relocatable, MIPS, version 1"
        elf_header = (
            "Class:                             ELF32\n"
            "Data:                            2's complement, little endian\n"
            "Machine:                           MIPS R3000\n"
            "Flags:                             0x50001007\n"
        )

        def fake_command(*argv: str) -> str:
            if argv[0] == "file":
                return file_output
            elif argv[0] == "readelf":
                return elf_header
            elif argv[0] == "modinfo":
                return "4.4.198 SMP"
            return ""

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root)
            with (
                patch(
                    "sys.argv",
                    [
                        "verify_module.py",
                        "--directory",
                        str(root),
                        "--target",
                        "tplink-c20-v6",
                        "--expected-vermagic",
                        "2.6.36 mod_unload",
                        "--expected-elf-flags",
                        "0x50001007",
                        "--required-exports",
                        str(exports),
                    ],
                ),
                patch("tools.verify_module.command", side_effect=fake_command),
                self.assertRaisesRegex(ValueError, "vermagic mismatch"),
            ):
                main()

    def test_main_export_drift(self) -> None:
        from tools.verify_module import main

        file_output = "kgdbstub.ko: ELF 32-bit LSB relocatable, MIPS, version 1"
        elf_header = (
            "Class:                             ELF32\n"
            "Data:                            2's complement, little endian\n"
            "Machine:                           MIPS R3000\n"
            "Flags:                             0x50001007\n"
        )
        symbol_table = (
            "  1: 00000000 0 NOTYPE GLOBAL DEFAULT UND printk\n"
            "  2: 00000000 0 NOTYPE GLOBAL DEFAULT UND unexpected_symbol\n"
        )

        def fake_command(*argv: str) -> str:
            if argv[0] == "file":
                return file_output
            elif argv[0] == "readelf":
                if "-h" in argv:
                    return elf_header
                return symbol_table
            elif argv[0] == "modinfo":
                return "2.6.36 mod_unload MIPS32_R2 32BIT"
            return ""

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = self._make_valid_directory(root)
            with (
                patch(
                    "sys.argv",
                    [
                        "verify_module.py",
                        "--directory",
                        str(root),
                        "--target",
                        "tplink-c20-v6",
                        "--expected-vermagic",
                        "2.6.36 mod_unload MIPS32_R2 32BIT",
                        "--expected-elf-flags",
                        "0x50001007",
                        "--required-exports",
                        str(exports),
                    ],
                ),
                patch("tools.verify_module.command", side_effect=fake_command),
                self.assertRaisesRegex(ValueError, "export dependency drift"),
            ):
                main()


if __name__ == "__main__":
    unittest.main()
