# Quesail 0.56.22

- 新建、查看和编辑事件使用独立的工作区标签页。事件列表可以保留在旁边，切换标签保留输入，重启后可以恢复未提交的事件草稿。
- PolarDB MySQL 模式和支持 EVENT 的 OceanBase MySQL 模式接入事件工作区。OceanBase 的事件内容使用单条 SQL。
- PolarDB PostgreSQL 模式和 YugabyteDB 的 YSQL 接入 pg_cron 工作区，按服务器已安装的调度扩展检测功能。
- openGauss 和华为云 GaussDB 的 B 兼容模式接入原生事件，支持在所选 Schema 内查看、新建、编辑和删除事件。
- PostgreSQL 使用 pg_cron 管理任务，Oracle 使用 Scheduler，SQL Server 使用 SQL Server Agent。
- 事件工作区接入达梦作业。可新建只有一个 SQL 步骤的作业，选择单次或按天执行，启停和删除已有作业。
- 人大金仓可用已配置的程序和计划创建、查看、启停和删除 Scheduler 任务。需要预先安装并加载 `kdb_schedule`。
- Db2 LUW 支持调度已有存储过程，可以查看、更改任务计划和删除。现有任务的存储过程及参数查询在编辑器中为只读。
- OceanBase Oracle 模式接入 `DBMS_SCHEDULER`，支持查看、创建、编辑、启停和删除。服务器的版本和权限决定可用操作。
