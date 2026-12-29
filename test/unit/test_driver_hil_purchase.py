"""Check the published HIL procurement views without modifying the user's workbook."""
import contextlib
import csv
import io
from pathlib import Path
import re
import runpy
import unittest
from unittest.mock import patch


PROJECT = Path(__file__).resolve().parents[2]
ROOT = PROJECT / "docs/driver-reliability"
purchase = runpy.run_path(str(PROJECT / "scripts/driver-purchase.py"))
check_purchase = purchase["check_purchase"]


class ProcurementTests(unittest.TestCase):
    def setUp(self):
        with (ROOT / "purchase.csv").open(encoding="utf-8-sig", newline="") as stream:
            _, *rows = csv.reader(stream)
        self.items = {row[0]: row for row in rows}

    def test_three_views_agree(self):
        with contextlib.redirect_stdout(io.StringIO()) as output:
            check_purchase()
        self.assertEqual([line[:2] for line in output.getvalue().splitlines()], ["A:", "B:", "C:"])

    def reject(self, name, contents, reason):
        original = Path.open

        def read_fixture(path, *args, **kwargs):
            if path == ROOT / name:
                return io.StringIO(contents)
            return original(path, *args, **kwargs)

        with patch.object(Path, "open", read_fixture), contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(ValueError, reason):
                check_purchase()

    def test_catalog_errors_and_formula_injection(self):
        name = "purchase.csv"
        with (ROOT / name).open(encoding="utf-8-sig", newline="") as stream:
            rows = list(csv.reader(stream))
        for col, value, reason in (
            (0, rows[2][0], "Duplicate purchase ID"),
            (2, "\t=1+2", "Unsafe CSV"),
            (5, "UNREVIEWED", rows[1][0]),
            (8, str(int(float(rows[1][8])) + 1), "Subtotal"),
            (26, rows[1][0], "Accessory"),
        ):
            with self.subTest(column=col):
                copy = [row[:] for row in rows]
                copy[1][col] = value
                data = io.StringIO()
                csv.writer(data).writerows(copy)
                self.reject(name, data.getvalue(), reason)

    def test_stale_markdown_mapping_and_budget(self):
        name = "purchase.md"
        source = (ROOT / name).read_text(encoding="utf-8")
        for pattern, reason in (
            (r"(?m)^\| UART \| H\d+ \|", "Mapping UART"),
            (r"(?m)^\| A 基础 \| [1-9]\d* \|", "Budget A"),
            (r"(?m)^\| C 实验室 \| 0 \|", "Loan budget C"),
        ):
            with self.subTest(reason=reason):
                edited, count = re.subn(pattern, lambda m: re.sub(r"\d+", "9999", m[0]), source)
                self.assertEqual(count, 1)
                self.reject(name, edited, reason)

    def test_wiring_notes_and_local_references_must_match(self):
        source = (ROOT / "purchase.md").read_text(encoding="utf-8")
        for key, index, reason in (("H01", 13, "Markdown wiring H01"),
                                    ("H54", 19, "Markdown wiring H54"),
                                    ("H55", 24, "Markdown link H55")):
            with self.subTest(item=key):
                line = next(s for s in source.splitlines() if s.startswith(f"| {key} |"))
                stale = line.replace(self.items[key][index], "STALE")
                self.assertNotEqual(line, stale)
                self.reject("purchase.md", source.replace(line, stale), reason)

    def test_corrupted_linked_views(self):
        sheets = purchase["read_sheets"](ROOT / "purchase.xlsx")
        for name, field, reason in (("第一批采购", "J2", "Amount mismatch"),
                                    ("库存待确认", "K2", "Amount mismatch"),
                                    ("调试工具", "O2", "Text mismatch"),
                                    ("电源及通用配件", "N2", "Missing formula")):
            with self.subTest(sheet=name, field=field):
                sheet = {col + "2": sheets[name][col + "2"] for col in "AIJKMNO"}
                value, formula = sheet[field]
                sheet[field] = (value, "") if field == "N2" else ("99999", formula)
                key = sheet["A2"][0]
                with self.assertRaisesRegex(ValueError, f"{reason} {field}"):
                    purchase["check_view"](sheet, [self.items[key]])

    def test_partial_inventory_confirmed_and_pending_are_disjoint(self):
        pair = self.items["H26"]
        self.assertEqual(pair[4], "2")
        pair[28] = "1"
        with self.assertRaisesRegex(ValueError, "Missing reference"):
            purchase["net_units"](pair, self.items)
        pair[40] = "OBS-026"
        self.assertEqual(purchase["net_units"](pair, self.items), (0, 1))
        pair[5] = "缺少"
        self.assertEqual(purchase["net_units"](pair, self.items), (1, 0))
        pair[8:11] = ["3", "12", "1"]
        pair[31:40] = ["1", "0", "3", "12", "0", "0", "常规", "3", "12"]
        pair[41] = "缺少"
        purchase["check_costs"](pair, self.items)
        pair[35] = "3"
        with self.assertRaisesRegex(ValueError, "Split"):
            purchase["check_costs"](pair, self.items)
        pair[29] = "1"
        with self.assertRaisesRegex(ValueError, "Inventory"):
            purchase["net_units"](pair, self.items)
        pair[5] = "已有"
        self.assertEqual(purchase["net_units"](pair, self.items), (0, 0))
        pair[29] = "2"
        with self.assertRaisesRegex(ValueError, "Excess credit"):
            purchase["net_units"](pair, self.items)

    def test_bundle_credit_is_unique_and_requires_parent(self):
        touch = self.items["H54"]
        touch[5], touch[30], touch[40] = "已有", "1", "QUOTE-054"
        self.assertEqual(purchase["net_units"](touch, self.items), (0, 0))
        touch[29] = "1"
        with self.assertRaisesRegex(ValueError, "Excess credit"):
            purchase["net_units"](touch, self.items)
        touch[29] = "0"
        self.items["H53"][25] = "暂缓"
        with self.assertRaisesRegex(ValueError, "Bundle"):
            purchase["net_units"](touch, self.items)
        panel = self.items["H51"]
        self.assertEqual(set(panel[17].split()), {"ST7796", "XPT2046"})
        self.assertEqual(purchase["net_units"](panel, self.items), (0, 1))
        panel[30] = "1"
        with self.assertRaisesRegex(ValueError, "Bundle"):
            purchase["net_units"](panel, self.items)

    def test_hypothetical_saving_does_not_change_inventory(self):
        instrument = self.items["H30"]
        self.assertEqual(instrument[37], "借用")
        self.assertEqual(purchase["net_units"](instrument, self.items), (0, 1))
        self.assertEqual(instrument[38:40], ["0", "0"])
        instrument[38] = instrument[8]
        with self.assertRaisesRegex(ValueError, "Loan"):
            purchase["check_costs"](instrument, self.items)
        for invalid in ("-1", "0.5", ""):
            instrument[29] = invalid
            with self.assertRaisesRegex(ValueError, "Units"):
                purchase["net_units"](instrument, self.items)
        deferred = self.items["H55"]
        self.assertEqual(purchase["net_units"](deferred, self.items), (0, 0))
        deferred[25] = "补齐"
        with self.assertRaisesRegex(ValueError, "Deferred"):
            purchase["net_units"](deferred, self.items)
