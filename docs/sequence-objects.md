# Sequence objects

Sequence support is based on the database product, not its wire protocol. Redis counters, identity columns, message offsets, and generated row numbers are not catalog sequence objects. Generic JDBC and custom wire profiles do not assume support for a particular engine.

## Workflow

Expand a database or schema, open **序列**, and use the object list or context menu. Databend sequences are tenant-wide and appear directly under the connection. Firebird generators appear under the database. Protocol presets expose namespaces for sequence browsing.

- **新建序列…** opens a parameter form with live, read-only SQL preview. Fill the name and applicable fields, review the exact statement, then click **执行 SQL**. Merely opening, typing or previewing never writes to the database. Blank creation parameters use server defaults.
- **可视化编辑参数… / 查看序列参数…** loads catalog metadata in the background. Only changed parameters produce ALTER clauses. Clearing a field means leave it unchanged, not reset it; existing names, types and start values are not editable here. Unsupported ALTER engines, read-only connections and PolarDB-X GROUP/TIME sequences remain read-only in this form.
- **编辑定义…** retains the SQL workspace and saved drafts. **新建序列（SQL 定义）…** retains SQL-based creation. Advanced settings outside the parameter form remain available through these entry points; existing objects are never dropped and recreated to emulate a change.
- **查看定义 / 结构** and **对象属性** display catalog properties and generated CREATE DDL. No NEXTVAL or equivalent is called. Oracle-style recreation DDL uses an allocated/cache boundary as a start value; it does not claim to recover the original start or next returned value.
- **复制 SQL** copies the form's preview. The definition workspace's **复制定义** copies generated CREATE DDL when unchanged, or the current SQL draft. Object-list SQL export continues to use CREATE DDL.
- **删除序列** retains the confirmation flow. Rename and cascade are offered only where supported; cascade can remove dependent objects according to server semantics.
- Failed execution retains the form and its values. Cancelled or uncertain writes keep the submitted SQL visible and require **重新读取** before another write. Existing SQL definition drafts are retained and marked for reload when the parameter form changes their server object.

Numeric form fields are bounded text inputs, with exact integer validation/comparison rather than floating-point or spin-box conversion. Engine-specific fields include numeric data types, bounds, cache/cycle/order settings, PolarDB-X sequence types and group unit settings, Standard Edition NUMBER/TIMESTAMP modes, and Spanner bit-reversed counters/skip ranges. Firebird 3 start semantics and legacy Gauss MAXVALUE-only editing are retained. Oracle SCALE/SHARD/SESSION/KEEP flags are not implicitly changed; advanced options remain in the SQL definition editor.

Saving rejects a different object identity, multiple statements, CREATE OR REPLACE, rename/schema/owner clauses in the definition editor, and changed baseline parameters. Optimistic comparison excludes current/cache allocation values, so normal sequence use does not create false conflicts. Concurrent DDL remains subject to server locking and transaction semantics. Read-only connections and HTTP tunnels cannot save sequence changes.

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
| PolarDB-X Standard Edition | Sequence Engine, MySQL 8.0 kernel | information_schema.tables ENGINE=Sequence; non-consuming original table scan |
| HSQLDB / HyperSQL | HyperSQL 2.x | information_schema.sequences |
| Apache Derby | Derby 10.x | SYS.SYSSEQUENCES / SYS.SYSSCHEMAS; structural columns only |
| Microsoft SQL Server | 2012 and later | sys.sequences and sys.schemas |
| IBM | Db2 LUW, Informix, GBase 8s | SYSCAT.SEQUENCES or syssequences joined to systables |
| Local SQL | H2 including Legacy, DuckDB, Firebird | INFORMATION_SCHEMA.SEQUENCES, duckdb_sequences(), RDB$GENERATORS |
| Vendor SQL | SAP HANA, Vertica, Snowflake, Phoenix | SYS.SEQUENCES, v_catalog.sequences, INFORMATION_SCHEMA.SEQUENCES, SYSTEM.SEQUENCE |
| Domestic JDBC | OSCAR, XuguDB | Standard sequence catalog or XuguDB SYS_SEQUENCES/SYS_SCHEMAS |
| Analytical SQL | Databend, Inceptor, ArgoDB | SHOW/DESC sequence commands |
| Distributed variants | TDSQL MySQL, GoldenDB | Vendor SHOW sequence commands |
| Google Cloud | Spanner GoogleSQL and PostgreSQL | INFORMATION_SCHEMA.SEQUENCES and SEQUENCE_OPTIONS; bit-reversed positive sequences |

DuckDB, Databend, Phoenix, TDSQL, DoltgreSQL, Derby and PolarDB-X Standard Edition do not expose ALTER through this designer. H2, HSQLDB, Derby, DoltgreSQL and PolarDB-X Standard Edition do not expose sequence rename. openGauss, GaussDB and GBase 8c do not expose rename through this designer. For older or unrecognized Gauss-family server versions, generated ALTER drafts contain only MAXVALUE; openGauss 7 uses the newer parameter syntax when `SELECT version()` confirms its version. JDBC's PostgreSQL compatibility version alone is not sufficient. Unsupported manually entered options remain subject to server validation. SQL Server 2008 has no sequence folder. Other unsupported products do not receive a sequence folder. GBase 8a remains excluded pending authoritative version-specific catalog verification.

Drivers, vendor JARs, runtime components and database permissions remain prerequisites. A registered adapter does not establish compatibility with every server version. Catalog failures are shown as errors rather than empty successful lists. Vendor database versions and licensed services without a test instance require service-side validation before claiming production compatibility.

Oracle generated CREATE DDL retains available SCALE/EXTEND, SHARD, SESSION and KEEP flags. False flags do not cause edition-specific NO clauses to be emitted. Session sequences ignore LAST_NUMBER. Default Oracle ALTER drafts contain only INCREMENT BY: omitted settings remain on the server, and repeating an unchanged MINVALUE can fail before the first NEXTVAL. Numeric start behavior for Firebird 3 follows that server's pre-4.0 semantics.

## Added connection presets

**PolarDB-X / DRDS** and **DoltgreSQL** are distinct connection types, using the existing native MySQL and PostgreSQL clients. Their keys are `polardbx` and `doltgres`; they do not change saved PolarDB MySQL or Dolt connections. Select the target database when connecting. SQL editor dialects and existing SSH/session options follow the corresponding protocol.

GreatSQL sequences use a dedicated dictionary layout rather than the MariaDB or generic MySQL catalog. Its START_WITH field is a cache allocation boundary and can advance during normal use, so it is excluded from edit-conflict checks and used only for generated recreation DDL. Default ALTER drafts omit START and unchanged bound clauses; reading metadata does not fetch a new value.

PolarDB-X's default new-object template explicitly creates a SIMPLE sequence, avoiding the database mode's implicit choice of GROUP or NEW. Users may choose CREATE GROUP, CREATE TIME or, in AUTO-mode databases, CREATE NEW in the definition editor. Generated DDL preserves the reported type and available GROUP unit settings. TYPE=TIME definitions are read-only; GROUP has no default ALTER parameters because changing its start must be intentional. VALUE and other allocation progress are excluded from edit-conflict checks. Type conversion with CHANGE TO is rejected by the definition editor.

PolarDB-X metadata and DDL operate in the selected database. Before reading or writing, the adapter verifies SELECT DATABASE() against the requested scope, preventing an identically named sequence in another database from being used accidentally. The dedicated preset targets distributed CN/DRDS endpoints; the Standard Edition storage-engine sequence interface uses the separate `polardbx-standard` preset.

DoltgreSQL 1.4 supports sequence creation and deletion, with CACHE limited to 1. Its parameter ALTER and sequence rename paths are unsupported in the upstream implementation; these actions are disabled in the designer. The adapter does not replace an existing sequence to emulate a parameter edit.

## Additional engines (0.57.15)

`polardbx-standard` is a distinct native MySQL connection. Its Sequence Engine objects are discovered by ENGINE=Sequence, then checked again before reading the persistent sequence row with a normal SELECT * FROM the quoted database/object. This scan does not evaluate NEXTVAL or CURRVAL expressions. Allocation progress (`currval`, `nextval`, `round`) remains visible in properties and is excluded from conflict parameters and recreated definitions; cache size remains part of the definition. NUMBER and TIMESTAMP definitions retain their type; a zero increment identifies the latter in the kernel's row format. SHOW CREATE TABLE describes the backing columns and is not used as sequence recreation DDL. The inspected upstream kernel exposes CREATE and DROP but no ALTER SEQUENCE, so existing definitions are read-only. Rename/cascade are not offered.

HSQLDB / HyperSQL and Apache Derby have independent manual JDBC presets (`hsqldb`, `derby`). Select official driver JARs, enter the JDBC URL and use separate credential fields. Neither preset claims a full vendor SQL compiler profile. HSQLDB's catalog NEXT_VALUE is informational and never emitted as START/RESTART; the designer supports parameter ALTER and RESTRICT/CASCADE deletion. Derby selects structural columns only from SYS.SYSSEQUENCES, never CURRENTVALUE, and requires RESTRICT on deletion; parameter ALTER, rename and cascade remain disabled. Schema/name quoting and unquoted uppercase folding follow their identifiers. HSQLDB SYSTEM_LOBS sequences remain protected from writes. Read-only sequence workspaces display CREATE definitions instead of unusable ALTER drafts.

For Derby 10.17, use Java 21 or later. Select derbytools.jar with derbyclient.jar and derbyshared.jar in the same directory for the default network ClientDriver; for an embedded connection choose org.apache.derby.jdbc.EmbeddedDriver and keep derby.jar and derbyshared.jar alongside derbytools.jar. Derby's official JAR manifests resolve these companion files. HSQLDB 2.7.4 uses org.hsqldb.jdbc.JDBCDriver. The default Derby network security mechanism requires a non-empty password in the separate credential field, even when the local test server has authentication disabled.

The JDBC lifecycle checks can be reproduced with:

```sh
python3 scripts/test-sequence-jdbc.py --jar-dir /path/to/official-jars --java /path/to/java
```

The directory must contain hsqldb.jar and Derby's derby.jar, derbyshared.jar, derbytools.jar, derbyclient.jar and derbynet.jar. The runner creates a temporary loopback Network Server and tests HSQLDB memory, Derby embedded memory and Derby network memory databases, then stops the server and removes its temporary home. It does not use saved connections. The container runner's `--engines polardbx-standard` selects the pinned official native engine fixture; this validates the kernel, not every managed-cloud release.

### GBase 8a audit

The vendor's V953 product manual (2024-02-01 edition, downloaded from the official CDN on 2026-12-05) was checked across all 1,795 PDF pages. Its DDL chapter 5.1.8 documents AUTO_INCREMENT in section 5.1.8.8 (printed page 1061 onward); it does not establish independent CREATE/ALTER/DROP SEQUENCE syntax or a sequence catalog. The JDBC manual identifies com.gbase.jdbc.Driver, now supplied by the preset, and the SQL splitter uses MySQL lexical rules. GBase 8a sequence menus remain disabled. This is an evidence boundary, not a claim that every future/private edition lacks sequences. GBase 8s / 8c adapters must not be substituted, and ordinary AUTO_INCREMENT columns must not be exposed as standalone sequences.

## References

- [PolarDB-X Standard Edition Sequence Engine](https://www.alibabacloud.com/help/en/polardb/polardb-for-xscale/sequence-engine)
- [PolarDB-X original scans and allocation paths](https://github.com/polardb/polardbx-engine/blob/polardbx-8.0.42/sql/ha_sequence.cc)
- [PolarDB-X timestamp row format](https://github.com/polardb/polardbx-engine/blob/polardbx-8.0.42/sql/sequence_common.cc)
- [HSQLDB sequence definitions and metadata](https://hsqldb.org/doc/guide/databaseobjects-chapt.html)
- [Derby sequence catalog](https://db.apache.org/derby/docs/10.17/ref/rrefsistabssyssequences.html)
- [Derby DROP SEQUENCE requires RESTRICT](https://db.apache.org/derby/docs/10.17/ref/rrefsqljdropsequence.html)
- [GBase 8a V953 product manual](https://cdn.gbase.cn/products/30/WYp0qy85K9ciqDMnYt463/GBase%208a%20MPP%20Cluster%E4%BA%A7%E5%93%81%E6%89%8B%E5%86%8C_V953.pdf)
- [GBase 8a official JDBC manual](https://cdn.gbase.cn/products/30/DOCUMENT/GBase%208a%20%E7%A8%8B%E5%BA%8F%E5%91%98%E6%89%8B%E5%86%8CJDBC%E7%AF%87.pdf)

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

### 0.57.19 parameter forms

- All 50 sequence-enabled connection kinds in the current registry are covered by generated CREATE/ALTER contracts. Tests verify exact integers above 2^53, bounds, invalid/multiple-statement input, unknown fields, unchanged edits, no implicit START/RESTART, typed PolarDB options, Spanner skip ranges and legacy Gauss limits.
- The core, sequence and UI CTest groups passed together on the final revision (3/3, 80.53 seconds). Focused UI cases cover live previews, explicit execution, disabled controls while working, cancellation/reconciliation, read-only engines and typed field switching.
- An end-to-end H2 UI test opened the visual editor from the actual object menu, changed a parameter, executed the preview through the background service, verified the database value, and retained an unsaved SQL-definition draft while requiring server reload. Its first NEXT VALUE remained 1.
- Form-generated service lifecycles passed against owned PostgreSQL 18, MariaDB 11.4, GreatSQL 8.4.4-5, Oracle Free 23.26.1, SQL Server 2022 (16.00.4325), Firebird 5.0.4 and 3.0.13, plus temporary DuckDB, H2 2.3.232, HSQLDB 2.7.4 and Derby 10.17 embedded/network databases. SQL Server used verified official ODBC 18.7.2.1 files with a private ODBCSYSINI directory; no system driver registration was changed.
- Other registered vendors retain their prior live-service validation limits; form contract coverage does not certify every vendor/server version. Existing-only advanced clauses remain available through the retained SQL definition editor.
- PolarDB-X Standard Edition's owned 8.4.21 kernel also passed form-generated NUMBER and TIMESTAMP creation, metadata/definition round trips and deletion. TDSQL maximum/cache keyword prefixes are checked against the [official CREATE syntax](https://cloud.tencent.com/document/product/557/47526); a live TDSQL service remains pending.
- The standalone macOS app passed signature, version, icon and isolated demo startup checks. Its review bundle is `build/sequence-parameter-preview/Navidog.app`; the installed application was not replaced. Disposable service containers and the owned Derby server were removed immediately after their tests.

### 0.57.15 additions

- The core, sequence and UI CTest groups passed together (3/3, 89.82 seconds) on the final production changes. The native/JDBC preset registry, namespace/type contracts, protected HSQLDB SYSTEM_LOBS objects, read-only definitions and UI behavior are included.
- HSQLDB 2.7.4 passed creation, listing, metadata/CREATE round trips, non-consuming reads, the generated parameter ALTER draft and RESTRICT deletion against an owned in-memory database.
- Apache Derby 10.17.1.0 passed creation, listing, typed metadata/CREATE round trips, non-consuming reads and RESTRICT deletion in both embedded memory and loopback Network Server memory databases. The network run used the preset's default ClientDriver and a generated, memory-only test password. A real Derby JDBC syntax failure drove client-terminator removal before execution.
- The official PolarDB-X engine image `v2.5.0_8.4.21-20260918` (arm64 digest `sha256:04570ffd8a6bc32b8dc5d4a67472d7f52af1377d7a61fe97651c0adaf8a154df`) reports `8.0.42-X-Cluster-8.4.21-20260830`. Its owned service passed NUMBER create/list/properties, non-consuming reads, generated CREATE round trips and deletion, plus TIMESTAMP definition round trips and deletion. Consensus was disabled for this disposable standalone fixture. These results validate the native kernel, not all managed-cloud Standard Edition versions.
- GBase 8a was audited against the official V953 product and JDBC documentation. No independent sequence adapter was enabled without verified DDL/catalog definitions; this does not add GBase 8a to the live-service compatibility count.
- Test service containers and the Derby Network Server were stopped/removed after use. No saved connection or existing user database was contacted. This follow-up updates code and tests; no application package was installed.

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
