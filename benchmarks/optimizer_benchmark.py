"""Run with a Release build; no pandas or Polars dependency is required."""

import csv
from pathlib import Path
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
import fstframe


def median_ms(operation):
    for _ in range(3):
        operation()
    samples = []
    for _ in range(15):
        started = time.perf_counter_ns()
        operation()
        samples.append((time.perf_counter_ns() - started) / 1_000_000)
    return statistics.median(samples)


def main():
    rows = 100_000
    with tempfile.TemporaryDirectory(prefix="fstframe-perf-") as directory:
        path = Path(directory) / "input.csv"
        with path.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow([f"c{column}" for column in range(24)])
            for row in range(rows):
                writer.writerow([row + column for column in range(24)])
        frame = fstframe.read_csv(str(path))
        cases = {
            "select, full limit": [lambda df: df.select(["c0"]), lambda df: df.limit(rows)],
            "select, small limit": [lambda df: df.select(["c0"]), lambda df: df.limit(10)],
            "broad filter, select": [lambda df: df.filter("c0", ">=", 0), lambda df: df.select(["c0"])],
            "one-match filter, select": [lambda df: df.filter("c0", "==", rows - 1),
                                          lambda df: df.select(["c0"])],
            "filter, limit, select": [lambda df: df.filter("c0", ">=", 0),
                                       lambda df: df.limit(10), lambda df: df.select(["c0"])],
        }
        expected = [list(range(rows)), list(range(10)), list(range(rows)), [rows - 1], list(range(10))]

        def execute(operations, eager):
            result = frame
            for operation in operations:
                result = operation(result)
                if eager:
                    result = result.execute()
            return result.execute()

        print("100,000 rows x 24 int64 columns; median of 15 runs after 3 warmups")
        print("Eager baseline executes each operation separately; CSV loading is excluded.")
        for (name, operations), values in zip(cases.items(), expected):
            optimized = lambda: execute(operations, eager=False)
            eager = lambda: execute(operations, eager=True)
            assert optimized().to_dict() == eager().to_dict() == {"c0": values}, name
            optimized_ms = median_ms(optimized)
            eager_ms = median_ms(eager)
            print(f"{name}: {optimized_ms:.4f} ms optimized; {eager_ms:.4f} ms eager; "
                  f"{eager_ms / optimized_ms:.2f}x speedup")

        empty = frame.select(["c0"]).limit(0).execute()
        for count in (32, 128, 512, 1024):
            plan = empty
            for _ in range(count // 2):
                plan = plan.filter("c0", ">=", 0).limit(1)
            assert plan.execute().to_dict() == {"c0": []}
            print(f"{count}-operation empty plan: {median_ms(plan.execute):.4f} ms")

        large_path = Path(directory) / "large.csv"
        with large_path.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(["c0", "c1", "c2"])
            writer.writerows((row, row + 1, row + 2) for row in range(1_000_000))
        large = fstframe.read_csv(str(large_path))
        for width in (1_000, 10_000, 100_000):
            upper = 333_333 + width
            plan = (large.filter("c0", ">=", 333_333).filter("c0", "<=", upper)
                    .aggregate("c1", "max"))
            assert plan.execute().to_dict() == {"max_c1": [upper + 1]}
            print(f"1M-row filter/aggregate, {width + 1} matches: {median_ms(plan.execute):.4f} ms")

        chained = (large.filter("c0", ">=", 0).limit(750_000)
                   .filter("c1", ">=", 250_001).select(["c1", "c2"]))
        assert chained.execute().to_dict() == {
            "c1": list(range(250_001, 750_001)), "c2": list(range(250_002, 750_002))}
        print(f"1M-row chained filters/limit, 500000 matches: {median_ms(chained.execute):.4f} ms")
        sparse = (large.filter("c0", "==", 123_456).limit(990_000)
                  .filter("c1", ">=", 1).select(["c1", "c2"]))
        assert sparse.execute().to_dict() == {"c1": [123_457], "c2": [123_458]}
        print(f"1M-row chained filters/limit, 1 match: {median_ms(sparse.execute):.4f} ms")


if __name__ == "__main__":
    main()
