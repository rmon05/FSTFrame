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
`execute()` builds an ordering-constraint DAG for the requested branch: an edge
`A -> B` means A must remain before B. It then topologically schedules only
operations whose dependencies have been satisfied. Other branches stay unchanged.

The graph uses ordered chains for row operations and selections, plus edges
from column readers to projections that drop those columns. Aggregates join
the two chains and form a barrier for subsequent operations. This keeps graph
size linear in the number of operations rather than connecting every pair.
The graph preserves filter/limit order and all aggregate boundaries. A selection
can cross a filter only if it retains every column used anywhere in the filter
expression. Selections keep their relative order so later projections cannot
drop columns needed by earlier ones or change the final column order.

Among ready operations, the scheduler prefers limits, then selections, then
filters, with original order breaking ties. Before and
after scheduling, consecutive filters become one AND filter, consecutive
selections collapse to the last selection, consecutive limits use the smallest
count, and selections immediately before an aggregate are removed.
Validation still happens when each operation is added. Execution does not cache
shared results.

Between aggregates, execution carries row positions through filters and limits,
then copies only the final requested columns once. Filters stop once a following
limit is satisfied, but never apply that limit across another filter. Before an
aggregate, only its input column is materialized. The ordering DAG still prevents
invalid reordering; pipeline execution avoids copying wide intermediate results
regardless of whether a selection or limit is scheduled first.

```python
query = (df.filter("points", ">=", 25)
           .filter("team", "==", "A")
           .select(["points"])
           .aggregate("points", "max"))
print(query.explain(optimized=False))  # Original operations, source first
print(query.explain())                # SOURCE -> FILTER -> AGGREGATE
result = query.execute()
```

The DAG guarantees legal ordering; the scheduling priorities are a heuristic,
not a guarantee of the cheapest plan. Statistics, direct aggregation without a
temporary input column, and shared result caching are not implemented. Filtering
can require one row index per input row; CSV loading remains eager.

## Optimizer benchmark

After a Release build, run `python benchmarks/optimizer_benchmark.py`. It uses
only the Python standard library and FSTFrame, generates a deterministic fixture,
checks results against execution one operation at a time, and reports median
times after warmup. Timings are informational rather than CI pass/fail limits.
