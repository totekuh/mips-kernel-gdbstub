from __future__ import annotations

import hashlib
import tempfile
import unittest
from pathlib import Path

from tools.verify_module import (
    buildinfo,
    parse_undefined_symbols,
    required_exports,
    verify_hashes,
)


class VerifyModuleTests(unittest.TestCase):
    def test_hash_manifest_accepts_matching_flat_artifact(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            data = b"boring artifact"
            (root / "module.ko").write_bytes(data)
            digest = hashlib.sha256(data).hexdigest()
            (root / "SHA256SUMS").write_text(
                f"{digest}  module.ko\n", encoding="ascii"
            )
            verify_hashes(root)

    def test_hash_manifest_rejects_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "SHA256SUMS").write_text(
                f"{'0' * 64}  ../module.ko\n", encoding="ascii"
            )
            with self.assertRaisesRegex(ValueError, "unsafe checksum path"):
                verify_hashes(root)

    def test_buildinfo_rejects_duplicate_keys(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "BUILDINFO").write_text("target=a\ntarget=b\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "malformed BUILDINFO"):
                buildinfo(root)

    def test_parses_only_undefined_symbols(self) -> None:
        table = """
Num: Value Size Type Bind Vis Ndx Name
  1: 00000000 0 NOTYPE GLOBAL DEFAULT UND printk
  2: 00000010 4 FUNC GLOBAL DEFAULT 1 local_function
  3: 00000000 0 NOTYPE GLOBAL DEFAULT UND probe_kernel_read
"""
        self.assertEqual(
            parse_undefined_symbols(table), {"printk", "probe_kernel_read"}
        )

    def test_required_exports_rejects_duplicates(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exports.txt"
            path.write_text("printk\n# comment\nprintk\n", encoding="ascii")
            with self.assertRaisesRegex(ValueError, "duplicate required export"):
                required_exports(path)


if __name__ == "__main__":
    unittest.main()
