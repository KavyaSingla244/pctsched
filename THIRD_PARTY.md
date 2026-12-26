# Third-party code

pctsched's own code is under the MIT License ([LICENSE](LICENSE)). The benchmark
programs below are included unmodified (except where noted) so the evaluation
can be reproduced; each keeps its own licence.

| path | origin | licence |
|---|---|---|
| `bench/sctbench/cs/` | [SCTBench](https://github.com/mc-imperial/sctbench) concurrent-software benchmarks, Imperial College London | MIT ([LICENSE.txt](bench/sctbench/LICENSE.txt)) |
| `bench/sctbench/real/conc-bugs/aget-bug2/` | aget 0.4, Murat Balaban, as packaged by SCTBench (with recorded HTTP responses) | BSD 3-clause ([COPYING](bench/sctbench/real/conc-bugs/aget-bug2/aget-devel/COPYING)) |
| `bench/sctbench/real/conc-bugs/pbzip2-0.9.4/` | pbzip2 0.9.4, Jeff Gilchrist; libbzip2 1.0.6, Julian Seward | BSD-style ([pbzip2 COPYING](bench/sctbench/real/conc-bugs/pbzip2-0.9.4/pbzip2-0.9.4/COPYING), [bzip2 LICENSE](bench/sctbench/real/conc-bugs/pbzip2-0.9.4/bzip2-1.0.6/LICENSE)) |
| `bench/sctbench/real/conc-bugs/stringbuffer-jdk1.4/` | C++ model of the JDK 1.4 StringBuffer bug, Jie Yu, via SCTBench | SCTBench, MIT |
| `bench/sctbench/real/safestack/` | SafeStack, via SCTBench | SCTBench, MIT |
| `bench/sctbench/real/inspect_benchmarks/qsort_mt.c` | multithreaded qsort, Diomidis Spinellis (BSD qsort, University of California) | BSD (header in file) |
| `bench/sctbench/real/inspect_benchmarks/bzip2smp.comb.c` | bzip2smp, Konstantin Isakov, based on libbzip2 | BSD-style (libbzip2 licence, header in file) |

Build changes only: aget is compiled with `_FORTIFY_SOURCE` disabled, because
its `Aget.c` writes past a buffer that glibc's fortified `snprintf` rejects
before the concurrency bug can run. No source file was edited.

The RADBench suite, also distributed with SCTBench, is **not** included: its
files carry a confidential-use notice.
