<!-- SPDX-License-Identifier: GPL-3.0-only -->
# Melody and melodyd simplification

Start at `53d49e17`. Keep the Qt desktop's features, interaction and appearance,
the protocol, stored data, file safety and playback behavior. The stretch goal
is to halve production code. Count physical lines, including blanks and
comments, in tracked C++ sources and headers under src, counting shared code
once. Keep tests outside the count.

```sh
git ls-files -z 'src/*.cpp' 'src/*.hpp' | xargs -0 cat | wc -l
```

| Checkpoint | Production lines | Removed since start |
| --- | ---: | ---: |
| Baseline | 202,958 | 0 |
| Catalogue and file requests | 202,504 | 454 |
| Transactions and presets | 202,007 | 951 |

## Catalogue and file requests

The desktop now defers one connection instead of implementing every catalogue
method twice for lazy opening and failure. Ordinary calls, chunked reads and
jobs share the connection or its error. A new catalogue can reconnect. The
file client shares request and job error handling, keeping a single connection
for batches and the existing deadlines for long operations.

The catalogue interface used to expose the database implementation to 82
desktop-only objects in the Linux dev build. Ninja now reports zero desktop-only
objects depending on local_catalogue.hpp. The public interface still has broad
dependencies. Counts come from intersecting `ninja -C build/dev -t deps` with
the object outputs in `-t commands melody` minus `-t commands melodyd`.

The remote catalogue test covers deferred opening and failure propagation.

## Transactions and presets

The two operation journals and the list repository now share SQLite statement
ownership, revision encoding and transaction cleanup. A failed begin leaves the
caller's transaction alone. An early return or failed commit rolls back the
transaction that began here. Each journal retains its own validation rules.

Four kinds of saved presets now share the checks for capacity and exact name
ownership, and deletion. The list repository test exercises the 256-item
boundary and transaction ownership, including a deferred constraint failure.
