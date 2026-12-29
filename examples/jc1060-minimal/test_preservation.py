"""Run via offline.ps1 -VerifyAgainst with the exact T03 build and two local reads."""
import unittest
from hashlib import sha256

from preservation import (END, SECTOR, SLOT_SIZE, START, bounds, check_identity, check_table,
                          image_info, jc, rehearse, restore_and_compare)


def cases(first, second, table, app, elf_sha, identity, stage="T03"):
    class Preservation(unittest.TestCase):
        def test_valid_board_and_exact_slot(self):
            check_identity(identity)
            self.assertEqual(bounds(START, SLOT_SIZE), (END, END))
            self.assertEqual(bounds(START, SECTOR), (START + SECTOR, START + SECTOR))

        def test_reject_other_revision(self):
            for revision in (100, 301, 303, 399):
                with self.assertRaises(ValueError):
                    check_identity(dict(identity, revision=revision))

        def test_reject_other_target(self):
            for field, value in (("chip", "ESP32-C6"), ("port", "COM11"), ("capacity", 32 << 20),
                                 ("macMatchesParent", False), ("sameHandle", False), ("jedec", None)):
                with self.assertRaises(ValueError):
                    check_identity({**identity, field: value})

        def test_reject_unverified_state(self):
            for field in ("secureBoot", "encrypted", "secureDownload", "written", "erased"):
                with self.assertRaises(ValueError):
                    check_identity({**identity, field: True})
            with self.assertRaises(ValueError):
                check_identity(dict(identity, boot=dict(identity["boot"], psram32=False)))

        def test_reject_other_offsets_including_c5(self):
            for address in (0, 0x2000, 0x8000, jc.TABLE, 0x11000, START+1, END, 0x800000, 0xf20000):
                with self.assertRaises(ValueError):
                    bounds(address, len(app))

        def test_reject_overflow_or_empty(self):
            for size in (-1, 0, SLOT_SIZE + 1):
                with self.assertRaises(ValueError):
                    bounds(START, size)

        def test_last_sector_rounding(self):
            self.assertEqual(bounds(START, SECTOR+1), (START+SECTOR+1, START+2*SECTOR))
            self.assertEqual(bounds(START, SLOT_SIZE-1), (END-1, END))

        def test_reject_table_damage(self):
            bad = bytearray(first)
            bad[jc.TABLE + 8] ^= 1
            with self.assertRaises(ValueError):
                check_table(bad, table)
            bad = bytearray(first)
            bad[jc.TABLE + SECTOR - 1] ^= 1
            with self.assertRaises(ValueError):
                check_table(bad, table)

        def test_reject_other_generated_table(self):
            with self.assertRaises(ValueError):
                check_table(first, bytes(len(table)))

        def test_reject_inconsistent_reads(self):
            bad = bytearray(second)
            bad[-1] ^= 1
            with self.assertRaises(ValueError):
                rehearse(first, bad, table, app, elf_sha, stage)
            with self.assertRaises(ValueError):
                rehearse(first, second[:-1], table, app, elf_sha, stage)

        def test_reject_other_stage(self):
            for other in ("T03", "T04", "T05", "T06", "T07", "T08", "T09"):
                if other != stage:
                    with self.assertRaises(ValueError):
                        image_info(app, elf_sha, other)

        def test_reject_bad_digest_and_wrong_elf(self):
            with self.assertRaises(ValueError):
                image_info(app[:-1], elf_sha, stage)
            with self.assertRaises(ValueError):
                image_info(app, "0" * 64, stage)

        def test_reject_rehashed_foreign_header(self):
            for offset in (2, 3, 12, 15, 17):
                bad = bytearray(app)
                bad[offset] ^= 1
                bad[-32:] = sha256(bad[:-32]).digest()
                with self.assertRaises(ValueError):
                    image_info(bad, elf_sha, stage)

        def test_detect_changes_beyond_erase(self):
            _, erase_end = bounds(START, len(app))
            for index in (0x2000, jc.TABLE, 0x11000, 0x17000, 0x18000, START-1,
                          erase_end, END, 0xf1ffff, jc.CAPACITY-1):
                candidate = bytearray(first)
                candidate[index] ^= 1
                with self.assertRaises(ValueError):
                    restore_and_compare(candidate, first, second, erase_end)

        def test_restore_includes_padding(self):
            candidate = bytearray(first)
            candidate[START:START+SECTOR] = b"\xff" * SECTOR
            restore_and_compare(candidate, first, second, START+SECTOR)
            self.assertTrue(candidate == first)
            bad = bytearray(second)
            bad[START+SECTOR-1] ^= 1
            with self.assertRaises(ValueError):
                restore_and_compare(candidate, first, bad, START+SECTOR)

    return unittest.defaultTestLoader.loadTestsFromTestCase(Preservation)
