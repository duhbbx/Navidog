# Quesail 0.58.72

- New table tabs focus the table name. Untouched table and source drafts close directly, and length-only fields disable the scale cell.
- Table design offers searchable server choices for MySQL-family engine, character set, and collation, as well as row format choices.
- Namespace properties use the shared object dialog. Missing property values stay blank, and MySQL reads InnoDB table space names without requesting the internal filename character set.
- The SQL editor reserves room for Chinese text, diagnostic hover cards support copying, and execution messages include the date.
- Saved SQL files appear in the navigation query library. Ungrouped files sit directly below the library.
- OceanBase MySQL uses its own view metadata and recognizes `SHOW RECYCLEBIN` and sequence DDL in the SQL editor. Trigger design quotes bare definer accounts. Community Edition shows the tablespace limit when opening the create action. Materialized view containers are identified before table and foreign-key changes.

## 中文

- 新建表时默认聚焦表名。未修改的表与源码草稿可直接关闭。只接受长度的字段禁用小数位。
- MySQL 系列表设计使用可搜索的存储引擎、字符集、排序规则和行格式下拉选项。
- 数据库和 Schema 使用统一的属性弹框。缺失属性值留空，MySQL 读取 InnoDB 表空间时兼容多字节名称。
- 编辑器为中文输入保留行高。悬浮诊断支持复制，执行消息显示完整日期和时间。
- 已保存的 SQL 文件显示在左侧查询库中。未分组文件直接显示在查询库根下。
- OceanBase MySQL 使用本模式的视图目录，编辑器支持 `SHOW RECYCLEBIN` 和序列 DDL，触发器设计补全定义者账号引号。社区版打开「新建表空间」时提示能力限制。修改表结构或添加外键前识别物化视图容器。
