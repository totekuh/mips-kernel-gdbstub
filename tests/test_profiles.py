from __future__ import annotations

import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ROOT / "targets"
REQUIRED_KEYS = {
    "TARGET_NAME",
    "TARGET_STATUS",
    "TARGET_OUTDIR",
    "IMAGE_TAG",
    "TARGET_TRIPLE",
    "TARGET_ARCH",
    "TARGET_ENDIAN",
    "GCC_VER",
    "BINUTILS_VER",
    "KERNEL_SOURCE_KIND",
    "LINUX_VER",
    "EXPECTED_VERMAGIC",
    "EXPECTED_ELF_FLAGS",
    "MODULE_PORT",
    "QEMU_CPU",
    "QEMU_SMP",
}


def read_make_assignments(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r"([A-Z0-9_]+)\s*:=\s*(.*?)\s*", line)
        if match:
            values[match.group(1)] = match.group(2)
    return values


def read_define(path: Path, name: str) -> str:
    text = path.read_text(encoding="utf-8")
    match = re.search(rf"^#define\s+{re.escape(name)}\s+(.+?)\s*$", text, re.MULTILINE)
    if not match:
        raise AssertionError(f"{path}: missing {name}")
    return match.group(1).strip().strip('"')


class TargetProfileTests(unittest.TestCase):
    def profiles(self) -> list[Path]:
        return sorted(path for path in PROFILES.iterdir() if path.is_dir())

    def test_expected_profiles_exist(self) -> None:
        self.assertEqual(
            [path.name for path in self.profiles()],
            ["asus-rt-ax53u", "fritzbox-7590", "tplink-c20-v6"],
        )

    def test_profiles_are_internally_consistent(self) -> None:
        for profile in self.profiles():
            with self.subTest(profile=profile.name):
                required_files = {
                    "target.mk",
                    "target_config.h",
                    "configure-kernel.sh",
                    "configure-qemu-kernel.sh",
                    "required_exports.txt",
                }
                self.assertTrue(
                    required_files.issubset(path.name for path in profile.iterdir())
                )
                values = read_make_assignments(profile / "target.mk")
                self.assertFalse(REQUIRED_KEYS - values.keys())
                self.assertIn(values["KERNEL_SOURCE_KIND"], {"avm", "tar", "git"})
                self.assertEqual(values["EXPECTED_ELF_FLAGS"], "0x70001001")
                self.assertIn(values["TARGET_ENDIAN"], {"little", "big"})
                self.assertEqual(values["MODULE_PORT"], "4447")
                self.assertGreaterEqual(int(values["QEMU_SMP"]), 1)

                config = profile / "target_config.h"
                self.assertEqual(
                    read_define(config, "KGDBSTUB_TARGET_NAME"),
                    values["TARGET_NAME"],
                )
                self.assertEqual(
                    read_define(config, "KGDBSTUB_EXPECTED_RELEASE"),
                    values["LINUX_VER"],
                )
                target_smp = int(read_define(config, "KGDBSTUB_TARGET_SMP"))
                self.assertEqual(target_smp, int(" SMP " in values["EXPECTED_VERMAGIC"]))
                if target_smp:
                    self.assertGreaterEqual(int(values["QEMU_SMP"]), 2)

                exports = [
                    line
                    for line in (profile / "required_exports.txt")
                    .read_text(encoding="ascii")
                    .splitlines()
                    if line and not line.startswith("#")
                ]
                self.assertEqual(exports, sorted(set(exports)))

    def test_make_lists_profiles_and_rejects_unknown_target(self) -> None:
        listed = subprocess.run(
            ["make", "--no-print-directory", "list-targets"],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        ).stdout
        for profile in self.profiles():
            self.assertIn(profile.name, listed)

        rejected = subprocess.run(
            ["make", "--no-print-directory", "TARGET=not-a-router", "verify"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("Unknown TARGET 'not-a-router'", rejected.stderr)


if __name__ == "__main__":
    unittest.main()
