# Quesail 0.57.24

- Add routine navigation, definition editing, creation, deletion, parameters and properties for MogDB, IvorySQL, PolarDB-X Standard, GBase 8s, XuguDB, HyperSQL and Derby, with an Informix SPL adapter covered by metadata contracts.
- Add tenant-wide Databend SQL lambda and stored procedure workflows. Preserve procedure signatures, access grants, ownership and tags when replacing definitions; preserve quoted catalog keys and code-string bodies.
- Use native routine IDs and specific names to distinguish overloads and reject stale objects. Preserve grants during transactional Derby / SPL rebuilds and report recovery outcomes for automatically committed DDL.
- Support XuguDB RECOMPILE with a subsequent validity check. External language implementations remain read-only where the server does not expose a complete editable definition.

## 中文

- 补齐 MogDB、IvorySQL、PolarDB-X 标准版、GBase 8s、虚谷、HyperSQL 和 Derby 的函数、存储过程目录、新建、编辑、删除、参数及属性。Informix SPL 适配通过元数据契约验证，尚未连接 IBM 原生服务。
- 增加 Databend 租户级 SQL lambda 与存储过程管理。过程替换后恢复并核对访问授权、所有者和标签；正确处理目录中的引号名称与 `$$` 主体。
- 使用原生 ID、SPECIFIC NAME 和完整参数签名定位，拒绝过期对象操作。Derby 和 SPL 修改在事务内重建并保留授权；自动提交的 DDL 明确报告恢复结果及新对象 ID。
- 虚谷支持独立重新编译并检查有效状态；MogDB 同时接通已有的 PostgreSQL 触发器工作流。无法完整还原的外部语言实现、修改器和返回列定义保留只读边界。

详细实测版本、调用限制和复现命令见[例程支持矩阵](routine-object-support.md)。本版同时包含 0.57.22 的操作名称规范和 0.57.23 的标签页数量与未保存状态提示。
