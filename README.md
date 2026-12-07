## How to Build
# Configure project & build system (1 time)
cmake -S . -B build
# Build
cmake --build build

## Combining filters in Python

```python
from fstframe import col

result = df.filter((col("points") >= 25) | (col("team") == "A")).execute()
```

Use `|` for OR, `&` for AND, and `~` for NOT. Put parentheses around each
comparison. Comparisons against missing values are unknown, even under `~`.
An OR still matches if either condition is true.

## Query optimization

Lazy operations share immutable query history when a query branches.
`execute()` builds an ordered pipeline with one linear optimization pass; it
neither constructs dependency graphs nor topologically schedules operations.
Other branches keep their original plans.

Between aggregates, selections are metadata: the optimizer defers the final
selection until the end, preserving its requested column order. This exposes
filters and limits separated by selections so adjacent filters combine with AND
and adjacent limits use the smallest count. Filter/limit order is preserved;
aggregates are barriers and discard redundant selections before them. Column
validation still happens when each operation is added, so a later operation
cannot reference a column dropped by an earlier logical selection.

Execution carries row positions through filters and limits, then copies only
the final requested columns once. Filters stop once a following limit is
satisfied, but never apply that limit across another filter. Before an aggregate,
only its input column is materialized. This avoids copying wide intermediate
results without reordering dependent row operations.

```python
query = (df.filter("points", ">=", 25)
           .filter("team", "==", "A")
           .select(["points"])
           .aggregate("points", "max"))
print(query.explain(optimized=False))  # Original operations, source first
print(query.explain())                # SOURCE -> FILTER -> AGGREGATE
result = query.execute()
```

Statistics, direct aggregation without a temporary input column, and shared
result caching are not implemented. Filtering can require one row index per
input row; CSV loading remains eager.

## Parallel execution

Large pipelines run one stage at a time. A shared worker pool scans independent
filter chunks concurrently, and a barrier waits for all chunks before an ordered
merge enforces one global limit. Later filters consume that merged row selection.
Final output columns materialize concurrently into separate buffers. There is no
task graph or dependency bookkeeping.

The shared scheduler reuses up to eight native worker threads.
Small inputs and tight early-exit limits keep the serial path. Filter parallelism
starts at 131,072 candidate rows; multi-column copies require at least 65,536 rows
and 262,144 output cells. Aggregates still reduce their ordered input serially,
preserving the existing overflow and floating-point behavior. `execute()` releases
the Python GIL, so concurrent Python callers can also share the scheduler.

Worker failures cancel unstarted tasks in the current batch and skip later
stages. Execution waits for running tasks to finish before propagating the
exception, and the original dataframe stays intact.

Numeric filters evaluate up to 64 candidates per batch and compact matching row
positions from a bit mask. ARM64 builds use NEON comparisons for pairs of `int64`
or `double` values; other architectures use the portable scalar batch kernel.
Numeric AND/OR expressions combine these masks. Missing values remain unknown;
NOT, strings, mixed numeric types, and limits below 64 matches keep the existing
scalar evaluator. The same kernels run inside parallel filter tasks. Column
storage and aggregate arithmetic are unchanged.

## Optimizer benchmark

After a Release build, run `python benchmarks/optimizer_benchmark.py`. It uses
only the Python standard library and FSTFrame, generates a deterministic fixture,
checks results against execution one operation at a time, and reports median
times after warmup. Timings are informational rather than CI pass/fail limits.
