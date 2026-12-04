# Navidog 0.57.6

- Add sequence folders and object lists for databases with independent sequence objects, including native drivers, PostgreSQL/MySQL protocol presets, and vendor JDBC profiles.
- Create sequences in the definition workspace. Read properties and generated CREATE DDL, edit supported engines with ALTER, and delete using the existing confirmation flow. Rename and cascade actions are limited to supporting engines.
- Preserve sequence progress when editing. Reading metadata does not call NEXTVAL; initial ALTER drafts omit START/RESTART. Reject object identity changes, multiple statements, CREATE OR REPLACE on existing sequences, read-only writes, and HTTP-tunnel writes.
- Keep SQL Server 2008, engines without sequence objects, and unsupported ALTER/rename operations out of the relevant navigation actions. Preserve editable drafts across workspace restoration.

## 中文

- 为支持独立序列对象的连接添加序列目录、对象列表、属性和 DDL。
- 在定义工作区新建序列；已有序列使用 ALTER 修改。提供删除，以及按数据库能力开放的重命名、级联删除。
- 属性读取不消耗序列值，默认修改草稿不重置起点。保存前校验对象身份、语句数量及已有参数，禁止通过删除重建修改已有序列。
- 序列草稿随工作区恢复；菜单与写入能力遵循连接权限和引擎支持范围。

See [sequence objects](sequence-objects.md) for engine coverage, prerequisites, and validation evidence.
