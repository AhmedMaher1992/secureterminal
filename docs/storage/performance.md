# Session persistence performance

Measured with `tests/performance/bench_sessions.cpp` (Release, offscreen Qt, temp database on the dev machine's
SSD, `synchronous=FULL`, WAL). Times in milliseconds.

| sessions | open+migrate | save one | loadAll (sessions+folders) | tree build | lookup by name | folder create | folder move | profiles |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 10 | 19.6 | 1.93 | 0.22 | 12.1* | 0.23 | 1.87 | 1.98 | 0.05 |
| 100 | 18.3 | 1.99 | 0.45 | 0.41 | 0.38 | 2.09 | 1.87 | 0.03 |
| 1000 | 17.6 | 1.90 | 3.09 | 2.41 | 3.19 | 1.93 | 2.02 | 0.04 |

\* first-use warm-up of the Qt model classes.

Open+migrate (about 18 ms) includes creating the schema on a new database; opening an existing one is cheaper. The
write cost (about 2 ms) is the WAL fsync that `synchronous=FULL` buys. 1000 sessions load and build the tree in
about 5 ms in total, so no cache and no background thread are needed. The startup log line
`session database opened in N ms` records the real figure on every launch.

These numbers are one machine and one run each; they are a baseline for regressions, not a guarantee.
