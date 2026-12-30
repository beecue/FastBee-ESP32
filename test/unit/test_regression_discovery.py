"""Protect unittest discovery across subsystems without importing device fixtures."""
import ast
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]


def check_module(source, required):
    """Text in a comment or a helper is not a runnable test method."""
    classes = [node for node in ast.parse(source).body if isinstance(node, ast.ClassDef)]
    methods = set()
    errors = []
    for name, count in Counter(cls.name for cls in classes).items():
        if count > 1:
            errors.append(f"duplicate class {name}")
    for cls in classes:
        names = set()
        for fn in cls.body:
            if not isinstance(fn, (ast.FunctionDef, ast.AsyncFunctionDef)) or not fn.name.startswith("test_"):
                continue
            if fn.name in names:
                errors.append(f"duplicate method {cls.name}.{fn.name}")
            names.add(fn.name)
            body = [stmt for stmt in fn.body if not isinstance(stmt, ast.Pass) and not
                    (isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Constant))]
            if not body or not cls.bases:
                continue
            methods.add(fn.name)
    errors.extend(f"missing test body {name}" for name in sorted(required - methods))
    return errors


class RegressionDiscoveryTests(unittest.TestCase):
    def test_registered_methods_and_no_shadowed_tests(self):
        # Read the same registry used by the static gate. No second list of
        # affected subsystems or hand-maintained test counts.
        cmd = "process.stdout.write(JSON.stringify(require('./scripts/validate-test-coverage').CRITICAL_REGRESSION_CONTRACTS))"
        contracts = json.loads(subprocess.check_output(["node", "-e", cmd], cwd=ROOT, timeout=30))
        required = defaultdict(set)
        for contract in contracts:
            for name, markers in contract["files"].items():
                if name.startswith("test/unit/") and name.endswith(".py"):
                    for marker in markers:
                        match = re.fullmatch(r"(?:def )?(test_\w+)", marker)
                        if match:
                            required[name].add(match.group(1))
        self.assertTrue(required, "No Python regression cases registered")
        for path in sorted((ROOT / "test/unit").glob("test_*.py")):
            relative = path.relative_to(ROOT).as_posix()
            with self.subTest(file=relative):
                self.assertEqual(check_module(path.read_bytes(), required.pop(relative, set())), [])
        self.assertFalse(required, f"Not collected by test:unit: {sorted(required)}")

    def test_shadowing_comments_and_stubs_are_detected(self):
        good = "class Panel(unittest.TestCase):\n    def test_save(self):\n        self.assertEqual(loaded, saved)\n"
        self.assertEqual(check_module(good, {"test_save"}), [])
        for suffix, error in (("    def test_save(self): pass", "duplicate method"),
                              ("class Panel(unittest.TestCase): pass", "duplicate class")):
            self.assertTrue(any(error in issue for issue in check_module(good + suffix, {"test_save"})))
        for broken in ("    # def test_save(self):", "    def test_save(self): pass",
                       "    def test_save(self): ...", "    def test_save(self): 'docstring only'"):
            source = "class Panel(unittest.TestCase):\n    pass\n" + broken
            self.assertEqual(check_module(source, {"test_save"}), ["missing test body test_save"])
