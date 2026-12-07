# Quesail 0.57.42

- MariaDB cached query results support editing eligible InnoDB tables with source and row checks. Result filters and SQL export are available from the data grid.
- MariaDB sequence editing supports renaming a verified sequence. InnoDB tablespace details include partition placement and use the data-file catalog appropriate to the server version.
- MariaDB functions and procedures support bound calls, including output parameters and optional trailing inputs where available. Public package members can be discovered and called from the package tree.
- MariaDB SQL/PSM routines support isolated test copies in the debugger. Oracle-mode routines can still use assisted debugging.

The changes were checked offline. Live verification is pending.

## 简体中文

- MariaDB 查询结果支持编辑符合条件的 InnoDB 源表，写入前核对源表和原始行。结果区提供筛选和 SQL 导出。
- MariaDB 支持重命名经过校验的序列。InnoDB 表空间详情包含分区位置，并按服务器版本查询数据文件。
- MariaDB 函数和存储过程支持绑定参数调用，包括输出参数和适用版本的尾部可选输入。程序包导航支持列出及调用公开成员。
- MariaDB SQL/PSM 例程支持使用独立测试副本调试。Oracle 模式例程可使用辅助调试。

此次变更进行了离线检查，实库验证待核。
