from __future__ import annotations

import unittest

from rsp_smoke import RSP, expect


class RSPFrameTests(unittest.TestCase):
    def test_simple_payload(self) -> None:
        self.assertEqual(RSP.frame(b"g"), b"$g#67")

    def test_custom_checksum_zero(self) -> None:
        self.assertEqual(RSP.frame(b"g", checksum=0), b"$g#00")

    def test_custom_checksum_ff(self) -> None:
        self.assertEqual(RSP.frame(b"g", checksum=0xFF), b"$g#ff")

    def test_empty_payload(self) -> None:
        self.assertEqual(RSP.frame(b""), b"$#00")

    def test_empty_payload_auto_checksum(self) -> None:
        result = RSP.frame(b"")
        self.assertEqual(result[-2:], b"00")

    def test_long_payload_checksum(self) -> None:
        payload = b"q" * 4096
        expected_sum = sum(payload) & 0xFF
        result = RSP.frame(payload)
        self.assertTrue(result.startswith(b"$"))
        self.assertEqual(result[1:4097], payload)
        trailer = result[4097:]
        self.assertEqual(trailer[0:1], b"#")
        wire_sum = int(trailer[1:3], 16)
        self.assertEqual(wire_sum, expected_sum)

    def test_checksum_hex_is_lowercase(self) -> None:
        for byte_val in range(256):
            payload = bytes([byte_val])
            result = RSP.frame(payload)
            checksum_part = result.split(b"#")[1]
            self.assertEqual(checksum_part.decode(), checksum_part.decode().lower())

    def test_qsupported_framing(self) -> None:
        payload = b"qSupported"
        result = RSP.frame(payload)
        expected_sum = sum(payload) & 0xFF
        self.assertEqual(result, b"$qSupported#" + f"{expected_sum:02x}".encode())

    def test_multichar_payload_checksum(self) -> None:
        payload = b"OK"
        expected_sum = (ord("O") + ord("K")) & 0xFF
        result = RSP.frame(payload)
        self.assertTrue(result.endswith(f"#{expected_sum:02x}".encode()))


class ExpectTests(unittest.TestCase):
    def test_matching_strings_no_exception(self) -> None:
        expect("OK", "OK", "test label")

    def test_mismatching_strings_raises(self) -> None:
        with self.assertRaises(AssertionError) as ctx:
            expect("E01", "OK", "register write")
        msg = str(ctx.exception)
        self.assertIn("register write", msg)
        self.assertIn("E01", msg)
        self.assertIn("OK", msg)

    def test_empty_vs_nonempty_raises(self) -> None:
        with self.assertRaises(AssertionError):
            expect("", "OK", "empty reply")

    def test_empty_match_succeeds(self) -> None:
        expect("", "", "both empty")


if __name__ == "__main__":
    unittest.main()
