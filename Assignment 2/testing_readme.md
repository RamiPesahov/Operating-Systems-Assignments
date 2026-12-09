# Testing Guide & Test Cases (`hw2`)

This guide documents the test suite for the multi-threaded dispatcher-worker system, including the primary `test.txt` test cases, expected outputs, and command-line boundary checks.

## 1. Primary Multi-Threaded Test (`test.txt`)

### Run the Test

```
rm -f count*.txt thread*.txt dispatcher.txt stats.txt
./hw2 test.txt 4 5 1

```

### Inspect Generated Files

```
head -n 5 count0*.txt stats.txt
wc -l dispatcher.txt thread0*.txt

```

### What Each Block Tests & Expected Results

| Output File | Expected Result | Cases Covered | 
| ----- | ----- | ----- | 
| **`count00.txt`** | **`23`** | Single & multi-command jobs (`+3`), plus a 967-character line with 80 commands (`+50 - 30 = +20`) testing `MAX_LINE_LEN` and `MAX_CMDS`. | 
| **`count01.txt`** | **`6`** | `repeat N` at the start and middle of a line (`+5`), `repeat 0` and `repeat -3` (must execute 0 times), and `repeat 5` at the end of a line (`+1`). | 
| **`count02.txt`** | **`0`** | Disk file truncation on shrinking digit widths (`10` $\rightarrow$ `9` $\rightarrow$ `-2` $\rightarrow$ `0`) separated by `dispatcher_wait` barriers. | 
| **`count03.txt`** | **`30`** | Concurrent mutex contention: 4 worker threads simultaneously updating the same counter file (`+25 + 25 - 20 + 0`). | 
| **`count04.txt`** | **`4`** | Blank/tab-only lines, extra spaces and `;;`, `0`/negative sleep durations, 40-char zero-padded numbers, out-of-range counter indices (`-1`, `5`, `999`), and `dispatcher_wait` on an empty queue. | 
| **`dispatcher.txt`** | **31 lines** | Skips all 7 blank/whitespace lines; logs 21 `worker`, 7 `dispatcher_wait`, and 3 `dispatcher_msleep` lines with monotonically non-decreasing timestamps. | 
| **`thread00..03.txt`** | **42 lines total** | 21 `START` lines and 21 matching `END` lines across the 4 worker logs (`END` timestamp $\ge$ `START`). | 
| **`stats.txt`** | **5 summary lines** | `min <= average <= max`, `sum > 0`, and `total running time >= max`. | 

## 2. Additional CLI Boundary & Edge-Case Tests

Clear existing `.txt` output files before running each case.

### Case 1: Logging Disabled (`log_enabled = 0`)

Verifies that counter files and `stats.txt` are generated while `dispatcher.txt` and `thread*.txt` are suppressed.

```
rm -f count*.txt thread*.txt dispatcher.txt stats.txt
./hw2 test.txt 4 5 0
ls -la

```

* **Expected:** `count00.txt`–`count04.txt` and `stats.txt` exist; `dispatcher.txt` and `thread*.txt` do **not** exist.

### Case 2: Zero Worker Threads (`num_threads = 0`, Dispatcher-Only Commands)

Verifies clean execution when no worker threads are spawned and no `worker` jobs appear in the input file.

```
rm -f count*.txt thread*.txt dispatcher.txt stats.txt
printf "dispatcher_msleep 20\ndispatcher_wait\n" > no_workers.txt
./hw2 no_workers.txt 0 2 1
cat stats.txt
rm -f no_workers.txt

```

* **Expected:** Exits with status `0`, creates no `thread*.txt` files, and writes `0` (and `0.00` average) for all turnaround metrics in `stats.txt`.

### Case 3: Idle Worker Threads (`num_threads > concurrent jobs`)

Verifies that threads which never receive a job still initialize an empty `threadxx.txt` log file and exit cleanly during shutdown.

```
rm -f count*.txt thread*.txt dispatcher.txt stats.txt
./hw2 test.txt 8 5 1
ls -la thread*.txt

```

* **Expected:** `thread00.txt` through `thread07.txt` all exist (with unused worker logs at `0` bytes).

### Case 4: Zero Counters (`num_counters = 0`)

Verifies that `increment` and `decrement` commands are safely ignored when no counter files exist.

```
rm -f count*.txt thread*.txt dispatcher.txt stats.txt
./hw2 test.txt 2 0 0
ls count*.txt 2>/dev/null || echo "No counter files created"

```

* **Expected:** Prints `No counter files created` and exits cleanly without crashing.

### Case 5: Invalid CLI Arguments & Deadlock Prevention

Verifies strict argument validation and confirms that receiving a `worker` job with `num_threads == 0` exits immediately with an error instead of deadlocking.

```
./hw2 test.txt 0 2 1; echo "exit: $?"
./hw2 test.txt 4097 5 1; echo "exit: $?"
./hw2 test.txt 4 101 1; echo "exit: $?"
./hw2 test.txt 4 5 2; echo "exit: $?"
./hw2 test.txt 4abc 5 1; echo "exit: $?"
./hw2 nonexistent.txt 4 5 1; echo "exit: $?"

```

* **Expected:** Every command prints a descriptive error message to `stderr` and outputs `exit: 1`.