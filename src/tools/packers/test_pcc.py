import struct
import unittest

from pcc import assemble


class ProofTests(unittest.TestCase):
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
