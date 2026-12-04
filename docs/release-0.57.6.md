# Navidog 0.57.6

- Add sequence folders and object lists for databases with independent sequence objects, including native drivers, PostgreSQL/MySQL protocol presets, and vendor JDBC profiles.
- Create sequences in the definition workspace. Read properties and generated CREATE DDL, edit supported engines with ALTER, and delete using the existing confirmation flow. Rename and cascade actions are limited to supporting engines.
- Preserve sequence progress when editing. Reading metadata does not call NEXTVAL; initial ALTER drafts omit START/RESTART. Reject object identity changes, multiple statements, CREATE OR REPLACE on existing sequences, read-only writes, and HTTP-tunnel writes.
- Keep SQL Server 2008, engines without sequence objects, and unsupported ALTER/rename operations out of the relevant navigation actions. Preserve editable drafts across workspace restoration.

- Preserve Oracle SCALE/EXTEND, SHARD, SESSION and KEEP metadata in generated CREATE DDL and conflict checks. Default Oracle ALTER drafts repeat only the increment, avoiding errors on unused sequences and unsupported edition-specific clauses. Guard sequence rename against a different session schema.
- Respect older openGauss ALTER restrictions, remove unsupported Gauss-family rename actions and PostgreSQL-only AS type syntax, preserve SQL Server NO CACHE and emit Db2 NO ORDER correctly. Keep leading spaces in quoted Firebird names.
- Add serial disposable-service validation for Oracle, SQL Server, Firebird 3/5, openGauss, YugabyteDB and OceanBase MySQL. Remove each fixture immediately after use.

## 中文

- 为支持独立序列对象的连接添加序列目录、对象列表、属性和 DDL。
- 在定义工作区新建序列；已有序列使用 ALTER 修改。提供删除，以及按数据库能力开放的重命名、级联删除。
- 属性读取不消耗序列值，默认修改草稿不重置起点。保存前校验对象身份、语句数量及已有参数，禁止通过删除重建修改已有序列。
- 序列草稿随工作区恢复；菜单与写入能力遵循连接权限和引擎支持范围。

- 补齐 Oracle 特有序列选项、未使用序列的修改、跨 Schema 重命名校验，以及 openGauss 旧版本、SQL Server 缓存、Db2 排序和 Firebird 名称处理。
- 增加 Oracle、SQL Server、Firebird、openGauss、YugabyteDB、OceanBase 的临时实例验证；测试容器逐个启动，用完即删除。

See [sequence objects](sequence-objects.md) for engine coverage, prerequisites, and validation evidence.
