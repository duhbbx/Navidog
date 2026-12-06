# Navidog 0.57.72

- Spanner GoogleSQL now parses change stream declarations and changes, including tracked tables, selected columns, and typed options. The editor suggests physical columns with case-insensitive catalog lookup. The catalog tracks dependencies across statements. Both Spanner dialects honor a guarded creation when the stream is known to exist.
- EDB SPL resolves public package record and REF CURSOR declarations in the package body and callers. The script catalog preserves anchored types, record defaults, and strong cursor shapes across statements. Completion offers public types and fields.
- Added 66 SQL fixtures. Shared Spanner behavior was checked against Emulator 1.5.59. Hosted service limits follow the Google documentation. EDB coverage was verified locally with the EDB language reference. See the [dialect progress tracker](sql-dialect-progress.md).
