# 0.57.36 MariaDB 表空间、Db2 Schema 级联删除和 CQL 导出

- MariaDB 增加 InnoDB 表空间目录，可查看文件路径、页大小和文件容量。普通表的属性显示对应表空间。读取详细目录需要相应服务器权限。
- Db2 LUW 可通过对象菜单级联删除用户 Schema。应用检查其他 Schema 中的目录依赖，再调用 `SYSPROC.ADMIN_DROP_SCHEMA`。需要可用的 `SYSTOOLSPACE` 和过程执行权限。过程报错时回滚。
- Cassandra 和 ScyllaDB 的普通表可导出整表 CSV 和字段字典。CSV 通过原生分页读取，取消或遇到读取错误时保留原文件。导出过程中仍可有并发写入，各页反映各自读取时的数据。

[0.57.35 表数据工具和 ClickHouse 视图重命名](release-0.57.35.md)
