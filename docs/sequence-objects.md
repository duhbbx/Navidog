# Sequence objects

Sequence support is based on the database product, not its wire protocol. Redis counters, identity columns, message offsets, and generated row numbers are not catalog sequence objects. Generic JDBC and custom wire profiles do not assume support for a particular engine.

## Workflow

Expand a database or schema, open **序列**, and use the object list or context menu. Databend sequences are tenant-wide and appear directly under the connection. Firebird generators appear under the database. Protocol presets expose namespaces for sequence browsing.

- **新建序列** opens an editable CREATE statement in the definition workspace. Set the name and options, then save.
- **设计 / 编辑定义** opens an ALTER statement for existing sequences. Its default options never include START or RESTART. Deliberately entered restart clauses are passed to the server.
- **查看定义 / 结构** and **对象属性** display catalog properties and generated CREATE DDL. No NEXTVAL or equivalent is called. Oracle-style generated DDL uses the allocated cache boundary as a start value for recreating the object; this is not the original start value or a promise about the next returned number.
- **复制定义** copies the generated CREATE DDL when the editor has no changes, or the current editable SQL when it has a draft. Object-list batch SQL export uses CREATE DDL.
- **删除序列** uses the existing confirmation flow. Rename and cascade are offered only for engines with the corresponding syntax. Cascade can also remove dependent objects according to the database's semantics.
- Existing object drafts are persisted with their baseline and ALTER text. Read-only connections and HTTP tunnels cannot save sequence changes.

An existing sequence is never dropped and recreated during editing. Saving rejects a different name/schema, multiple statements, CREATE OR REPLACE, rename/schema/owner clauses in the definition editor, and changed baseline parameters. Optimistic comparison excludes current/cache allocation values, so normal sequence use does not create false edit conflicts. Concurrent DDL is still subject to the server's locking and transaction semantics.

## Engine coverage

| Adapter | Products | Catalog |
| --- | --- | --- |
| PostgreSQL | PostgreSQL, PolarDB PostgreSQL, TimescaleDB, CockroachDB, YugabyteDB YSQL, Cloudberry, OpenTenBase, KingbaseES, UXDB, GaussDB, openGauss, GBase 8c, KWDB, HighGo, Vastbase | information_schema.sequences; optional pg_sequence cache metadata |
| Oracle-style | Oracle, OceanBase Oracle mode, DM8, YashanDB, SUNDB | ALL_SEQUENCES |
| OceanBase MySQL | OceanBase MySQL mode | oceanbase.DBA_SEQUENCES |
| MySQL extensions | MariaDB, TiDB | MariaDB TABLE_TYPE=SEQUENCE and non-consuming sequence metadata SELECT; TiDB INFORMATION_SCHEMA.SEQUENCES |
| Microsoft SQL Server | 2012 and later | sys.sequences and sys.schemas |
| IBM | Db2 LUW, Informix, GBase 8s | SYSCAT.SEQUENCES or syssequences joined to systables |
| Local SQL | H2 including Legacy, DuckDB, Firebird | INFORMATION_SCHEMA.SEQUENCES, duckdb_sequences(), RDB$GENERATORS |
| Vendor SQL | SAP HANA, Vertica, Snowflake, Phoenix | SYS.SEQUENCES, v_catalog.sequences, INFORMATION_SCHEMA.SEQUENCES, SYSTEM.SEQUENCE |
| Domestic JDBC | OSCAR, XuguDB | Standard sequence catalog or XuguDB SYS_SEQUENCES/SYS_SCHEMAS |
| Analytical SQL | Databend, Inceptor, ArgoDB | SHOW/DESC sequence commands |
| Distributed variants | TDSQL MySQL, GoldenDB | Vendor SHOW sequence commands |
| Google Cloud | Spanner GoogleSQL and PostgreSQL | INFORMATION_SCHEMA.SEQUENCES and SEQUENCE_OPTIONS; bit-reversed positive sequences |

DuckDB, Databend, Phoenix, and TDSQL do not expose ALTER through this designer. H2 does not expose sequence rename. SQL Server 2008 has no sequence folder. Other unsupported products do not receive a sequence folder. GBase 8a remains excluded pending authoritative version-specific catalog verification.

Drivers, vendor JARs, runtime components and database permissions remain prerequisites. A registered adapter does not establish compatibility with every server version. Catalog failures are shown as errors rather than empty successful lists. Vendor database versions and licensed services without a test instance require service-side validation before claiming production compatibility.

## References

- [PostgreSQL CREATE SEQUENCE](https://www.postgresql.org/docs/current/sql-createsequence.html)
- [MariaDB CREATE SEQUENCE](https://mariadb.com/docs/server/reference/sql-structure/sequences/create-sequence)
- [TiDB CREATE SEQUENCE](https://docs.pingcap.com/tidb/stable/sql-statement-create-sequence/)
- [H2 commands](https://h2database.github.io/html/commands.html)
- [Databend sequence operations](https://docs.databend.com/sql/sql-commands/ddl/sequence/)
- [Spanner sequence operations](https://docs.cloud.google.com/spanner/docs/sequence-tasks)
- [TDSQL sequence syntax](https://main.qcloudimg.com/raw/document/intl/product/pdf/1042_33325_en.pdf#page=54)
- [XuguDB sequence dictionary](https://help.xugudb.com/content/reference/system-dictionary/system-heap-table/schema-objects/sys_sequences)

## Validation

Validated on macOS arm64 with Qt 6.10.2:

- All 23 CTest targets passed across the full run and an isolated UI rerun. The UI target initially exceeded its 120-second deadline during concurrent local builds, then passed in 84.96 seconds. Running the complete UI binary separately also passed 206 cases, with 9 environment-dependent skips and no failures. Both sequence workspace cases passed.
- `navidog-sequence-tests` passed 10 cases, including real temporary DuckDB and H2 2.3.232 lifecycles. Six network-service cases skip unless explicitly provisioned.
- `python3 scripts/test-sequence-objects.py` validated create, list, properties/DDL, generated ALTER drafts where supported, progress preservation, rename where supported, and deletion against owned disposable PostgreSQL 18, MariaDB 11.4, TiDB 8.5.7, CockroachDB 25.2.3, and Databend 1.2.925-patch-15 services. Databend was rerun after replacing its image's fixed one-second metadata startup delay with a readiness wait.
- The standalone macOS app bundle passed code-signature, version and embedded-icon checks. It launched with an isolated demo workspace, executed the demo query and saved a screenshot successfully. The shared `/Applications/Navidog.app` was being replaced by other concurrent work, so this branch's bundle was verified independently instead of overwriting those updates.

Owned temporary databases are used throughout; no saved user connection is read or contacted by these tests. Firebird and the remaining licensed/vendor services were not live-tested in this revision. Their adapters need server-version validation before production use.
