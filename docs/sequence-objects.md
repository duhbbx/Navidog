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
| GreatSQL | GreatSQL | information_schema.SEQUENCES with DB/NAME/CACHE_NUM fields |
| PolarDB-X | Distributed CN / DRDS | SHOW SEQUENCES; SIMPLE/NEW/GROUP/TIME metadata |
| DoltgreSQL | DoltgreSQL | pg_sequence / pg_class / pg_namespace / pg_type |
| Microsoft SQL Server | 2012 and later | sys.sequences and sys.schemas |
| IBM | Db2 LUW, Informix, GBase 8s | SYSCAT.SEQUENCES or syssequences joined to systables |
| Local SQL | H2 including Legacy, DuckDB, Firebird | INFORMATION_SCHEMA.SEQUENCES, duckdb_sequences(), RDB$GENERATORS |
| Vendor SQL | SAP HANA, Vertica, Snowflake, Phoenix | SYS.SEQUENCES, v_catalog.sequences, INFORMATION_SCHEMA.SEQUENCES, SYSTEM.SEQUENCE |
| Domestic JDBC | OSCAR, XuguDB | Standard sequence catalog or XuguDB SYS_SEQUENCES/SYS_SCHEMAS |
| Analytical SQL | Databend, Inceptor, ArgoDB | SHOW/DESC sequence commands |
| Distributed variants | TDSQL MySQL, GoldenDB | Vendor SHOW sequence commands |
| Google Cloud | Spanner GoogleSQL and PostgreSQL | INFORMATION_SCHEMA.SEQUENCES and SEQUENCE_OPTIONS; bit-reversed positive sequences |

DuckDB, Databend, Phoenix, TDSQL, and DoltgreSQL do not expose ALTER through this designer. H2 and DoltgreSQL do not expose sequence rename. openGauss, GaussDB and GBase 8c do not expose rename through this designer. For older or unrecognized Gauss-family server versions, generated ALTER drafts contain only MAXVALUE; openGauss 7 uses the newer parameter syntax when `SELECT version()` confirms its version. JDBC's PostgreSQL compatibility version alone is not sufficient. Unsupported manually entered options remain subject to server validation. SQL Server 2008 has no sequence folder. Other unsupported products do not receive a sequence folder. GBase 8a remains excluded pending authoritative version-specific catalog verification.

Drivers, vendor JARs, runtime components and database permissions remain prerequisites. A registered adapter does not establish compatibility with every server version. Catalog failures are shown as errors rather than empty successful lists. Vendor database versions and licensed services without a test instance require service-side validation before claiming production compatibility.

Oracle generated CREATE DDL retains available SCALE/EXTEND, SHARD, SESSION and KEEP flags. False flags do not cause edition-specific NO clauses to be emitted. Session sequences ignore LAST_NUMBER. Default Oracle ALTER drafts contain only INCREMENT BY: omitted settings remain on the server, and repeating an unchanged MINVALUE can fail before the first NEXTVAL. Numeric start behavior for Firebird 3 follows that server's pre-4.0 semantics.

## Added connection presets

**PolarDB-X / DRDS** and **DoltgreSQL** are distinct connection types, using the existing native MySQL and PostgreSQL clients. Their keys are `polardbx` and `doltgres`; they do not change saved PolarDB MySQL or Dolt connections. Select the target database when connecting. SQL editor dialects and existing SSH/session options follow the corresponding protocol.

GreatSQL sequences use a dedicated dictionary layout rather than the MariaDB or generic MySQL catalog. Its START_WITH field is a cache allocation boundary and can advance during normal use, so it is excluded from edit-conflict checks and used only for generated recreation DDL. Default ALTER drafts omit START and unchanged bound clauses; reading metadata does not fetch a new value.

PolarDB-X's default new-object template explicitly creates a SIMPLE sequence, avoiding the database mode's implicit choice of GROUP or NEW. Users may choose CREATE GROUP, CREATE TIME or, in AUTO-mode databases, CREATE NEW in the definition editor. Generated DDL preserves the reported type and available GROUP unit settings. TYPE=TIME definitions are read-only; GROUP has no default ALTER parameters because changing its start must be intentional. VALUE and other allocation progress are excluded from edit-conflict checks. Type conversion with CHANGE TO is rejected by the definition editor.

PolarDB-X metadata and DDL operate in the selected database. Before reading or writing, the adapter verifies SELECT DATABASE() against the requested scope, preventing an identically named sequence in another database from being used accidentally. The dedicated preset targets distributed CN/DRDS endpoints; the Standard Edition storage-engine sequence interface is not enabled through this preset.

DoltgreSQL 1.4 supports sequence creation and deletion, with CACHE limited to 1. Its parameter ALTER and sequence rename paths are unsupported in the upstream implementation; these actions are disabled in the designer. The adapter does not replace an existing sequence to emulate a parameter edit.

## References

- [GreatSQL sequence syntax and dictionary](https://greatsql.cn/docs/8.0.32-25/5-enhance/sql-compat/5-3-easyuse-ora-syntax-sequence.html)
- [PolarDB-X sequence types](https://doc.polardbx.com/en/dev-guide/topics/create-sequence.html)
- [PolarDB-X sequence metadata](https://doc.polardbx.com/en/dev-guide/topics/query-sequence.html)
- [DoltgreSQL 1.4 ALTER implementation](https://github.com/dolthub/doltgresql/blob/v1.4.0/server/ast/alter_sequence.go)
- [DoltgreSQL 1.4 rename implementation](https://github.com/dolthub/doltgresql/blob/v1.4.0/server/ast/rename_table.go)
- [DoltgreSQL sequence support](https://www.dolthub.com/blog/2024-06-04-announcing-sequences-support/)
- [PostgreSQL CREATE SEQUENCE](https://www.postgresql.org/docs/current/sql-createsequence.html)
- [MariaDB CREATE SEQUENCE](https://mariadb.com/docs/server/reference/sql-structure/sequences/create-sequence)
- [TiDB CREATE SEQUENCE](https://docs.pingcap.com/tidb/stable/sql-statement-create-sequence/)
- [H2 commands](https://h2database.github.io/html/commands.html)
- [Databend sequence operations](https://docs.databend.com/sql/sql-commands/ddl/sequence/)
- [Spanner sequence operations](https://docs.cloud.google.com/spanner/docs/sequence-tasks)
- [TDSQL sequence syntax](https://main.qcloudimg.com/raw/document/intl/product/pdf/1042_33325_en.pdf#page=54)
- [Oracle sequence catalog flags](https://docs.oracle.com/en/database/oracle/oracle-database/26/refrn/ALL_SEQUENCES.html)
- [openGauss 5 Lite ALTER restrictions](https://docs.opengauss.org/en/docs/5.0.0-lite/docs/SQLReference/alter-sequence.html)
- [Current openGauss ALTER syntax](https://docs.opengauss.org/en/docs/latest/sql_reference/alter_sequence.html)
- [Firebird 3 sequence semantics](https://www.firebirdsql.org/file/documentation/html/en/refdocs/fblangref30/firebird-30-language-reference.html)
- [XuguDB sequence dictionary](https://help.xugudb.com/content/reference/system-dictionary/system-heap-table/schema-objects/sys_sequences)

## Validation

### 0.57.7 additions

- All 23 CTest targets passed on the final revision (70.66 seconds), including native connection registration, sequence contracts and restored TIME read-only workspaces.
- GreatSQL 8.4.4-5 passed create, list, properties/DDL, ALTER, progress preservation and deletion against a newly created disposable container. A real cache-allocation change exposed START_WITH volatility; the conflict signature now excludes it. This brings real sequence-service coverage to 14 database products across the baseline and this update.
- The DoltgreSQL native preset and pg_sequence catalog queries passed a protocol lifecycle test against owned PostgreSQL 18. This checks Navidog's protocol routing and query contract; it is not a live DoltgreSQL server test.
- PolarDB-X and DoltgreSQL vendor service tests remain pending. Primary image downloads failed with TLS/timeouts, and a mirror returned an invalid layer. No unverified image was executed. Typed PolarDB-X metadata, namespace mismatches, volatile allocation fields and TIME editing restrictions are covered by contract tests. DoltgreSQL 1.4 CREATE/ALTER/rename capabilities were checked against upstream source.
- The 0.57.7 standalone macOS bundle passed version, embedded-icon and code-signature checks, launched in an isolated demo workspace, ran its demo query and exited successfully. A newer 0.57.8 app was installed concurrently by other work; it was not replaced. The review bundle remains in `build/sequence-preview-0577/Navidog.app`.
- All temporary service containers from this update were removed immediately after testing. Stalled task-owned image downloads and incomplete host-side image archives were cleaned up.

Run the smaller new-adapter checks with `python3 scripts/test-sequence-objects.py --engines greatsql doltgres-protocol`. To run the actual vendor fixtures, pre-download the official images and select `--engines doltgres polardbx`. The owned PolarDB-X all-in-one fixture also requires its initial image password through the `NAVIDOG_SEQUENCE_POLARDBX_BOOTSTRAP_PASSWORD` environment variable; it creates a temporary account with a separate random password. No password belongs in source or a checked-in fixture.

### Baseline 0.57.6 coverage

Validated on macOS arm64 with Qt 6.10.2, based on main 53ca0f37:

- All 23 CTest targets passed in one full run (70.10 seconds), including the UI and PostgreSQL suites.
- `navidog-sequence-tests` passed 11 non-network cases, including real temporary DuckDB and H2 2.3.232 lifecycles. Twelve network-service fixtures run only when explicitly provisioned.
- Owned disposable service tests passed for PostgreSQL 18, MariaDB 11.4, TiDB 8.5.7, CockroachDB 25.2.3, Databend 1.2.925-patch-15, Firebird 3.0.13 and 5.0.4, Oracle Free 23.26.1, SQL Server 2022 (16.00.4325), openGauss Lite 5.0.3, YugabyteDB 2026.1.3, and OceanBase MySQL 4.3.5.5. With DuckDB and H2, this covers 13 database products; Firebird's two versions are one product.
- Service tests cover create, list, metadata/DDL, generated ALTER drafts where supported, progress preservation, rename where supported, and deletion. Oracle also covers unused SCALE EXTEND, SESSION and KEEP sequences, generated CREATE DDL round trips and rejection of rename from a different schema. Oracle and openGauss were rerun successfully after the final engine-specific fixes.
- openGauss reports PostgreSQL 9.2.4 through JDBC product metadata. The real server version is read separately for ALTER drafting. The current Lite fixture uses the older MAXVALUE-only alteration path.
- The standalone macOS bundle passed code-signature, version and embedded-icon checks. Navidog 0.57.6 was installed to `/Applications/Navidog.app`, launched with exactly one running instance and a visible workspace window. All six saved workspace tabs were preserved.

Run the complete disposable-service matrix with locally installed SDKs and an official openGauss JDBC JAR:

```sh
ODBCSYSINI=/path/to/local/odbc-config \
python3 scripts/test-sequence-objects.py --opengauss-jar /path/to/opengauss-jdbc.jar
```

The script runs one service at a time, binds its random published port to loopback, and removes each temporary container and its owned volumes immediately after use, including failure paths. Test passwords are generated in memory and never written to fixtures or reports. Historical test containers may be stopped separately while preserving their data for later restart.

Owned temporary databases are used throughout; no saved user connection is read or contacted by these tests. The remaining licensed/vendor services still need server-version validation before production use. These include PolarDB-X CN, DoltgreSQL, OceanBase Oracle mode, DM8, KingbaseES, UXDB, GaussDB, GBase variants, YashanDB, SUNDB, OSCAR, XuguDB, Db2, Informix, HANA, Vertica, Snowflake, Phoenix, Spanner, Transwarp, TDSQL and GoldenDB. Compatible protocol presets are not separate live-tested products.
