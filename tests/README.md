# C++ test coverage

Builds + runs C++ tests with GCC instrumentation, then
prints line and branch coverage totals and writes HTML report too.


NOTE: Currently only works on Windows
NOTE: Requires GCC, CMake, Ninja, and Python installed:
NOTE: `FSTFRAME_ENABLE_COVERAGE` currently supports GCC only.


```powershell
cd tests
python -m pip install -r requirements.txt
./coverage.ps1
```

HTML report is written to `build-coverage/coverage/index.html`.
View by running:
```powershell
cd build-coverage
start ./coverage/index.html
```

NOTE: There is a known gcov bug for negative branch-hits so it is currently being marked as warn and ignored.

