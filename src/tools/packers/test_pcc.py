import struct
import unittest

from pcc import assemble


class ProofTests(unittest.TestCase):
    def test_contract(self):
        source = ("short 14 deny\neq 12 8 low\ndeny: drop\nlow: eq 13 0 pass\n"
                  "eq 13 6 pass\ndrop\npass: accept")
        proof = assemble(source, ipv4_arp=True)
        self.assertEqual(proof[:4], b"PCC\x02")
        self.assertEqual(proof[12::9], bytes([63, 63, 63, 7, 6, 4, 3]))
        for invalid in (
            "accept",
            "short 14 deny\neq 12 8 pass\ndeny: drop\npass: accept",
            "short 14 deny\neq 13 0 pass\ndeny: drop\npass: accept",
            source.replace("eq 12 8", "eq 12 7"),
            source.replace("eq 13 6", "eq 13 1"),
            source.replace("short 14 deny", "short 14 pass"),
            source.replace("eq 12 8 low", "eq 11 8 pass\neq 12 8 low"),
        ):
            with self.subTest(source=invalid), self.assertRaises(ValueError):
                assemble(invalid, ipv4_arp=True)

    def test_bad_programs(self):
        for source in [
            "", "eq 0 1 end\nend: drop", "again: short 1 again\naccept",
            "short 1 missing\naccept", "accept\ndrop", "short 1 end\nend:",
            "a: accept\na: drop", "short 65536 end\nend: accept",
            "short 1 end\neq 0 256 end\nend: drop",
            "short 1 end\n" * 128 + "end: drop",
            # One predecessor of 'read' only guarantees a single byte.
            "short 1 deny\neq 0 1 read\nshort 2 deny\nread: eq 1 1 deny\ndeny: drop",
        ]:
            with self.subTest(source=source), self.assertRaises(ValueError):
                assemble(source)

    def test_backward_edge_without_cycle(self):
        image = assemble("short 14 deny\neq 13 0 pass\ndeny: drop\n"
                         "pass: eq 12 0 deny\naccept")
        records = list(struct.iter_unpack("<BBHBBH", image[4:]))
        self.assertEqual([r[4] for r in records], [4, 3, 1, 2, 1])
        self.assertEqual([r[5] for r in records], [0, 14, 0, 14, 14])

    def test_full_program(self):
        image = assemble("short 1 end\n" * 127 + "end: accept")
        self.assertEqual(image[9], 128)
        self.assertEqual(len(image), 1028)


if __name__ == "__main__":
    unittest.main()
