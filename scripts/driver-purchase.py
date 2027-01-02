"""Offline consistency check for the three published driver procurement views."""

import csv
import json
import re
from decimal import Decimal, InvalidOperation
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1] / "docs/driver-reliability"
COLS = tuple("ABCDEFGHIJKLMNOPQRSTUVWXYZ") + tuple("A" + c for c in "ABCDEFGHIJKLMNOP")
STOCK_COLUMNS = ["自有数", "借入数", "套件抵扣数", "净补件数", "待确认件数", "确认缺口低/元",
                 "确认缺口高/元", "待确认低/元", "待确认高/元", "借用假设", "借用后低/元",
                 "借用后高/元", "盘点依据编号", "盘点结果"]
DEFERRED = {"H31", "H55", "H56", "H57", "H58", "H59"}


def check(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    try:
        result = Decimal(value)
    except (InvalidOperation, TypeError) as exc:
        raise ValueError("Invalid amount") from exc
    check(result.is_finite() and result >= 0, "Invalid amount")
    return result


def net_units(row, items):
    """Separate observed availability from hypothetical loan savings."""
    key, status = row[0], row[5]
    check(row[37] in ("常规", "借用"), f"Scenario {key}")
    check(all(re.fullmatch(r"[0-9]{1,3}", row[j]) for j in (4, 28, 29, 30)), f"Units {key}")
    need, owned, loaned, bundled = (int(row[j]) for j in (4, 28, 29, 30))
    credit = owned + loaned + bundled
    check(0 < need and credit <= need, f"Excess credit {key}")
    if bundled:
        check(key == "H54" and "H53" in items and "H53" in row[26].split()
              and items["H53"][25] == "补齐" and bundled <= int(items["H53"][4]), f"Bundle {key}")
    check((not credit and status == "待确认") or row[40].strip(), f"Missing reference {key}")
    check((key in DEFERRED) == (row[25] == "暂缓"), f"Deferred {key}")
    if row[25] == "暂缓":
        check(not credit and status == "待确认" and row[37] == "常规", f"Deferred {key}")
        return 0, 0
    remaining = need - credit
    check(status == "待确认" or (status == "缺少" and remaining > 0)
          or (status == "已有" and remaining == 0), f"Inventory {key}")
    return (remaining, 0) if status == "缺少" else (0, remaining)


def check_costs(row, items):
    key = row[0]
    confirmed, pending = net_units(row, items)
    net = confirmed + pending
    check([number(row[i]) for i in (10, 31, 32)] == [confirmed, net, pending], f"Net quantity {key}")
    check(row[41] == (row[5] if row[25] == "补齐" else "暂缓"), f"Status {key}")
    for offset in (0, 1):
        rate = number(row[6 + offset]) if row[25] == "补齐" else 0
        amount = number(row[8 + offset])
        check(amount == net * rate, f"Subtotal {key}")
        check(number(row[33 + offset]) == confirmed * rate
              and number(row[35 + offset]) == pending * rate, f"Split {key}")
        check(number(row[38 + offset]) == (0 if row[37] == "借用" else amount), f"Loan {key}")


def read_sheets(filename):
    """Read cached values without executing macros, links or Excel formulas."""
    with ZipFile(filename) as book:
        def xml(name):
            return ET.fromstring(book.read(name))

        strings = ["".join(si.itertext()) for si in xml("xl/sharedStrings.xml")]
        tables = [xml(path) for path in book.namelist() if re.fullmatch(r"xl/tables/table\d+\.xml", path)]
        check(len(tables) == 11 and all(t.find("{*}autoFilter") is not None for t in tables), "Table filters")
        names = xml("xl/workbook.xml").findall(".//{*}sheet")
        result = {}
        for i, info in enumerate(names, 1):
            name = info.get("name")
            sheet = xml(f"xl/worksheets/sheet{i}.xml")
            panes = sheet.findall(".//{*}pane")
            check(len(panes) == 1 and panes[0].get("state") == "frozen"
                  and panes[0].get("ySplit") == "1", f"Missing frozen header in {name}")
            records = {}
            for cell in sheet.findall(".//{*}c"):
                ref = cell.get("r")
                kind = cell.get("t")
                check(kind != "e", f"Excel error in {name}!{ref}")
                value = cell.findtext("{*}v", default="")
                formula = cell.findtext("{*}f", default="")
                if kind == "s":
                    value = strings[int(value)]
                if formula.startswith("HYPERLINK("):
                    check(name == "采购总览" and ref[0] in ("X", "Y"), f"Unexpected link in {ref}")
                    value = formula.split('"')[1]
                records[ref] = (value, formula)
            result[name] = records
        check(len(result) == 11, "Missing worksheets")
        return result


def compare(sheet, pos, expected, formula=False):
    actual, expression = sheet.get(pos, ("", ""))
    if formula:
        check(expression, f"Missing formula {pos}")
    if isinstance(expected, (int, Decimal)):
        check(actual and abs(number(actual) - expected) < Decimal("1e-12"), f"Amount mismatch {pos}")
    else:
        check(actual == expected, f"Text mismatch {pos}")


def check_ids(sheet, expected):
    actual = [s[0] for key, s in sheet.items() if re.fullmatch(r"A\d+", key)
              and key != "A1" and s[0]]
    check(len(actual) == len(expected) and set(actual) == set(expected), "Worksheet rows")


def check_view(sheet, rows):
    """Compare the linked budget and inventory fields against each item's own ID."""
    items = {r[0]: r for r in rows}
    check_ids(sheet, items)
    for i in range(2, len(items) + 2):
        key = sheet.get(f"A{i}", ("", ""))[0]
        check(key in items, f"Missing item A{i}")
        row = items[key]
        for col, index in (("I", 8), ("J", 9), ("K", 10), ("M", 31), ("N", 32)):
            compare(sheet, col + str(i), number(row[index]), True)
        compare(sheet, f"O{i}", row[41], True)


def span(lo, hi):
    def amount(value):
        return str(int(value)) if value == int(value) else f"{value:.2f}"
    return amount(lo) if lo == hi else f"{amount(lo)}–{amount(hi)}"


def check_purchase(root=ROOT):
    source = json.loads((root / "inventory.json").read_text(encoding="utf-8"))["drivers"]
    docs = (root / "purchase.md").read_text(encoding="utf-8")
    tables = [[cell.strip() for cell in line[1:-1].split("|")]
              for line in docs.splitlines() if line.startswith("| ") and line.endswith("|")]
    with (root / "purchase.csv").open(encoding="utf-8-sig", newline="") as stream:
        header, *rows = csv.reader(stream, strict=True)
    check(len(header) == len(COLS) and len(set(header)) == len(header)
          and header[28:] == STOCK_COLUMNS and all(len(r) == len(header) for r in rows), "CSV columns")
    check(all(not re.match(r"^[\s\ufeff]*[=+@-]", field) and not re.search(r"[\t\r\n]", field)
              for row in [header, *rows] for field in row), "Unsafe CSV field")
    check(len(rows) == len({r[0] for r in rows}), "Duplicate purchase ID")
    sheets = read_sheets(root / "purchase.xlsx")
    main = sheets["采购总览"]
    items = {r[0]: r for r in rows}
    check_ids(main, items)
    primary = {}
    for col, name in zip(COLS, header):
        compare(main, col + "1", name)
    for i, r in enumerate(rows, 2):
        check(len(r) == len(header) and re.fullmatch(r"H\d+", r[0]), "Invalid item")
        key = r[0]
        check(r[1] in ("P0", "P1", "P2") and r[5] in ("已有", "缺少", "待确认")
              and r[25] in ("补齐", "暂缓"), key)
        check(r[4].isdigit() and int(r[4]) > 0, key)
        include = r[25] == "补齐"
        if include:
            check(number(r[7]) >= number(r[6]), key)
            check(r[11] in ("人民币网页标价", "估算，待询价"), key)
            if r[11] == "人民币网页标价":
                check(r[23].startswith("https://") and re.match(r"\d{4}-\d{2}-\d{2} ", r[27]),
                      f"Price source {key}")
        else:
            check(not r[6] and not r[7] and r[11] == "未定价", key)
        check_costs(r, items)
        deps = set(r[26].split()) - {"—"}
        check(key not in deps and deps <= items.keys() and len(deps) == len(r[26].split()) - (r[26] == "—"),
              f"Accessory {key}")
        if key == "H54":
            check("H53" in deps, "Missing accessory H54")
        if key == "H51":
            check(set(r[17].split()) == {"ST7796", "XPT2046"} and "H22" in deps, "Shared assembly H51")
        if include:
            check(all(items[d][25] == "补齐" and items[d][1] <= r[1] for d in deps), f"Missing accessory {key}")
        for driver in r[17].split():
            if driver != "—":
                check(driver not in primary, f"Duplicate driver {driver}")
                primary[driver] = key
        for j, value in enumerate(r):
            numeric = value and (j in (4, 6, 7, 8, 9, 10, 38, 39) or 28 <= j <= 36)
            compare(main, COLS[j] + str(i), number(value) if numeric else value,
                    j in (8, 9, 10, 38, 39, 41) or 31 <= j <= 36)
        line, = [line for line in tables if line[0] == key]
        check(line[1] == r[12] + " " + r[2] and line[2:4] == r[3:5] and line[8:10] == [r[17], r[26]], key)
        check(line[4] == (span(number(r[6]), number(r[7])) if include else "未定价")
              and line[5] == (span(number(r[8]), number(r[9])) if include else "不计"),
              f"Markdown price {key}")
        check(line[6:8] == [r[13] + " / " + r[14], r[15]]
              and line[10:13] == [r[18] + "。" + r[19], r[20], r[21]], f"Markdown wiring {key}")
        check(all(f"]({url})" in line[-1] for url in r[23:25] if url.startswith(("https://", "../"))),
              f"Markdown link {key}")
    check(len(rows) == sum(1 for l in tables if re.fullmatch(r"H\d+", l[0])), "Item count")
    check_view(sheets["库存待确认"], rows)
    check_view(sheets["调试工具"], [r for r in rows if r[12] == "调试"])
    check_view(sheets["电源及通用配件"], [r for r in rows if r[12] in ("电源", "配件")])
    check(primary.keys() == {d["id"] for d in source}, "Missing or unknown drivers")
    check_ids(sheets["驱动覆盖矩阵"], primary)
    for i, driver in enumerate(source, 2):
        key = driver["id"]
        r = items[primary[key]]
        check(driver["purchaseItem"] == r[0], f"{key} stale inventory, regenerate driver-inventory.js")
        bits = [int(r[25] == "补齐" and r[1] <= f"P{k}") for k in range(3)]
        expected = [key, r[0], r[2], *bits, r[26]]
        line, = [line for line in tables if line[0] == key]
        check(line[:7] == list(map(str, expected)), f"Mapping {key}")
        for col, value in zip(COLS, expected):
            compare(sheets["驱动覆盖矩阵"], col + str(i), value)

    for k, batch in enumerate(["第一批采购", "第二批采购", "第三批采购"]):
        group = [r for r in rows if r[25] == "补齐" and r[1] <= f"P{k}"]
        check_view(sheets[batch], [r for r in group if r[1] == f"P{k}"])
        qty, low, high, missing = (sum(number(r[j]) for r in group) for j in (4, 8, 9, 10))
        covered = {name for r in group for name in r[17].split()} - {"—"}
        buses = {bus for r in group if r[17] != "—" for bus in r[15].split()}
        count = len(covered)
        ratio = Decimal(count) / len(source)
        expected = [len(group), qty, low, high, count, len(source), ratio, len(buses),
                    sum(number(r[32]) > 0 for r in group),
                    sum(r[11] != "人民币网页标价" and number(r[31]) > 0 for r in group), missing]
        for col, value in zip(COLS[1:], expected):
            compare(sheets["预算汇总"], col + str(k+2), value, col != "I")
        label = "ABC"[k]
        line, scenario = [line for line in tables if line[0].startswith(label + " ")]
        check(list(map(number, line[1:3])) == expected[:2] and line[3] == span(low, high)
              and line[4] == f"{count}/{len(source)}（{ratio:.1%}）"
              and int(line[5]) == len(buses) and int(line[6]) == expected[9], f"Budget {label}")
        pending, cl, ch, pl, ph, sl, sh = [sum(number(r[j]) for r in group)
                                           for j in (32, 33, 34, 35, 36, 38, 39)]
        reduced = sum(int(r[31]) for r in group if r[37] == "常规")
        check((cl + pl, ch + ph) == (low, high), f"Budget split {label}")
        totals = [missing, cl, ch, pending, pl, ph, reduced, sl, sh, low - sl, high - sh]
        for col, value in zip(COLS[1:], totals):
            compare(sheets["预算汇总"], col + str(k+11), value, True)
        check(scenario[1:] == [str(missing), span(cl, ch), str(pending), span(pl, ph),
                               str(reduced), span(sl, sh), span(low - sl, high - sh)], f"Loan budget {label}")
        print(f"{label}: {len(group)} items, {qty} units, CNY {low}-{high}, {count}/{len(source)} drivers")


if __name__ == "__main__":
    check_purchase()

