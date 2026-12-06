"""Run with: python -m unittest discover -s tests -p test_parallel.py"""

from concurrent.futures import ThreadPoolExecutor
import csv
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
import fstframe


class ParallelExecutionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="fstframe-threads-")
        path = Path(cls.directory.name) / "input.csv"
        cls.rows = 200_003
        with path.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(["id", "value", "name"])
            for row in range(cls.rows):
                value = 9223372036854775807 if row == 0 else 1 if row == 1 else 0
                writer.writerow([row, value, "odd" if row % 2 else "even"])
        cls.frame = fstframe.read_csv(str(path))

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_concurrent_queries_share_an_immutable_frame(self):
        def execute(start):
            return (self.frame.filter("id", ">=", start).select(["id"])
                    .limit(150_000).execute().to_dict()["id"])

        starts = [0, 100, 50_000, 150_000]
        with ThreadPoolExecutor(max_workers=4) as executor:
            results = list(executor.map(execute, starts))
        for start, actual in zip(starts, results):
            self.assertEqual(actual, list(range(start, min(start + 150_000, self.rows))))
        self.assertEqual(self.frame.row_count(), self.rows)

    def test_native_exception_returns_to_python_and_scheduler_can_be_reused(self):
        pending = self.frame.filter("id", ">=", 0).aggregate("value", "sum").limit(0)
        with self.assertRaises(OverflowError):
            pending.execute()
        result = self.frame.filter("id", ">=", 0).aggregate("id", "count").execute()
        self.assertEqual(result.to_dict(), {"count_id": [self.rows]})


if __name__ == "__main__":
    unittest.main()
