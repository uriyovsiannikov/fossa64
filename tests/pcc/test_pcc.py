import struct
import unittest

from packers.pcc import assemble, assemble_syscalls, native_object


class ProofTests(unittest.TestCase):
    def test_require_lowering(self):
        source = ("short 49 deny\nsyscall openat r\naccept\n"
                  "r: require 2 0x643 0 deny\nrequire 5 0xff00000000000000 "
                  "0x8100000000000000 deny\naccept\ndeny: drop")
        proof = assemble_syscalls(source)
        self.assertEqual(proof[:4], b"PSC\x02")
        code = list(struct.iter_unpack("<BBHBBH", proof[4:]))
        self.assertEqual([r[:4] for r in code[3:7]],
                         [(4, 0x43, 17, 8), (4, 6, 18, 8),
                          (4, 0x7e, 48, 8), (5, 0x81, 48, 8)])
        self.assertEqual(code[0][4], 7)
        self.assertEqual(code[8][5], 0)
        with self.assertRaises(ValueError):
            assemble(source)
        with self.assertRaises(ValueError):
            native_object(proof)

    def test_require_rejections(self):
        template = "short 49 deny\nsyscall openat r\npass: accept\nr: require {}\naccept\ndeny: drop"
        for args in ("0 0 0 deny", "0 1 2 deny", "6 1 0 deny", "-1 1 0 deny",
                     "0 1 -1 deny", "0 -1 0 deny", "0 0x10000000000000000 0 deny",
                     "0 1 0 pass", "1 2 2 bad", "1 2 deny"):
            with self.subTest(args=args), self.assertRaises(ValueError):
                assemble_syscalls(template.format(args))
        valid = template.format("5 0xff00000000000000 0 deny")
        for invalid in (valid.replace("short 49", "short 48"),
                        valid.replace("syscall openat", "eq 1 5"),
                        *(valid.replace("openat", n) for n in ("exit", "exit_group", "sigreturn"))):
            with self.subTest(source=invalid), self.assertRaises(ValueError):
                assemble_syscalls(invalid)

    def test_guard_limit(self):
        def guarded(count):
            return ("short 49 deny\n" +
                    "".join(f"eq 0 {n} check\n" for n in range(32, 32 + count)) +
                    "accept\ncheck: require 0 1 0 deny\naccept\ndeny: drop")
        self.assertEqual(assemble_syscalls(guarded(16))[:4], b"PSC\x02")
        with self.assertRaises(ValueError):
            assemble_syscalls(guarded(17))

    def test_syscall_names_and_domain(self):
        source = ("short 1 deny\ncheck: syscall MkDir deny # comment\n"
                  "syscall SOCKET deny\naccept\ndeny: drop")
        proof = assemble_syscalls(source)
        reference = assemble("short 1 deny\neq 0 80 deny\neq 0 113 deny\naccept\ndeny: drop")
        self.assertEqual(proof, b"PSC\x01" + reference[4:])
        with self.assertRaises(ValueError):
            native_object(proof)
        with self.assertRaises(ValueError):
            assemble(source)

    def test_syscall_rejection(self):
        template = "short 1 deny\nsyscall {} deny\naccept\ndeny: drop"
        for name in ("exit", "exit_group", "sigreturn", "no_such_call", "80", "mkdir extra", ""):
            with self.subTest(name=name), self.assertRaises(ValueError):
                assemble_syscalls(template.format(name))
        for source in ("drop", "short 2 deny\naccept\ndeny: drop",
                       "short 1 deny\neq 0 1 deny\naccept\ndeny: drop"):
            with self.subTest(source=source), self.assertRaises(ValueError):
                assemble_syscalls(source)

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
