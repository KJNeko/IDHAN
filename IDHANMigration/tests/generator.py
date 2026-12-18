import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from generate import migrations


class MigrationTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / "0001.sql").write_text("SELECT 1;")

    def test_order_and_parts(self):
        group = self.root / "0002.0002"
        group.mkdir()
        (group / "02-next.sql").write_text("SELECT 4;")
        (group / "01-first.sql").write_text("SELECT '--  literal';")
        (self.root / "0002.0001.sql").write_text("SELECT 2;")
        entries = list(migrations(self.root))
        self.assertEqual([item[:2] for item in entries], [(1, None), (2, 1), (2, 2)])
        self.assertEqual(entries[-1][2], "SELECT '--  literal';\nSELECT 4;")

    def test_consolidation(self):
        step = self.root / "0002.0001.sql"
        step.write_text("SELECT 2;")
        (self.root / "0002.sql").write_text(step.read_text())
        with self.assertRaisesRegex(ValueError, "Remove development"):
            list(migrations(self.root))
        step.unlink()
        (self.root / "0003.0001.sql").write_text("SELECT 3;")
        self.assertEqual([v[:2] for v in migrations(self.root)], [(1, None), (2, None), (3, 1)])

    def test_invalid_versions(self):
        for name in ("0002.0000.sql", "0002.1.sql", "0003.0001.sql", "0002.txt", "0000.sql"):
            with self.subTest(name=name):
                path = self.root / name
                path.write_text("SELECT 2;")
                with self.assertRaises(ValueError):
                    list(migrations(self.root))
                path.unlink()

    def test_duplicate_version(self):
        (self.root / "0001").mkdir()
        with self.assertRaisesRegex(ValueError, "duplicate"):
            list(migrations(self.root))


if __name__ == "__main__":
    unittest.main()
