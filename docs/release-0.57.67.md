# Navidog 0.57.67

- Vastbase G100 uses its native database and schema catalog with the shared table designer, result editor and bulk-table workflows.
- Tablespace options include effective storage placement, `MAXSIZE`, and account `PERM SPACE`. Logical export uses the matching `vb_dump` from `NAVIDOG_VASTBASE_VB_DUMP`.
- Routine and package calls preserve overload identities. The debugger uses `DBE_PLDEBUGGER` when the deployment provides the required functions and privileges.
- The materialized view pane reads native refresh modes and supports full and incremental refresh. The editor restricts replacement to definitions it can preserve safely.
