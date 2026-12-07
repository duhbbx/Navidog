# Quesail 0.57.52

## 自定义 MySQL

- 自定义 MySQL 连接可创建、编辑、查看和转储数据库，使用表与视图设计器、查询工作区、命令行和对象搜索。
- InnoDB 有主键的普通表可在事务中增删改。查询缓存编辑在读取和提交时复核实例及表身份，并核对原始记录。
- 支持 MySQL 例程调用与测试副本调试、事件管理、原生用户与对象授权、InnoDB 表空间及逻辑导出。
- HeatWave 物化视图、角色和存储操作通过服务端版本、目录和权限检测。仅开放目标服务器具备的能力。

本版使用构建及离线模拟验证。服务端行为和不同兼容实现的能力待实库核对。

参考 [HeatWave 物化视图](https://dev.mysql.com/doc/heatwave/en/mys-hw-materialized-views.html) 和 [InnoDB 表空间管理](https://dev.mysql.com/doc/refman/8.0/en/alter-tablespace.html)。
