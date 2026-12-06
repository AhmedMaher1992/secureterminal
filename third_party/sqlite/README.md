# SQLite amalgamation

This directory contains the official SQLite 3.54.1 amalgamation, downloaded from
`https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip`.

The downloaded archive's SHA-256 is
`0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9`.
The amalgamation source and headers are dedicated to the public domain by the
SQLite project; see the public-domain notice in `sqlite3.c` and `sqlite3.h`.

Only the amalgamation (`sqlite3.c`) and public headers are needed by this
project. SQLite is built as a static library with thread safety enabled and
loadable extensions disabled.
