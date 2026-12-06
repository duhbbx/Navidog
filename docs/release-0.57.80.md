# Navidog 0.57.80

- Derby supports MERGE UPDATE, DELETE and INSERT branches, including TABLE function sources, target assignments and generated-column checks.
- Informix and GBase 8s preserve database, server and owner qualifiers in relation and column references. Local diagnostics and completion use verified cache entries from the same connection. Remote-server references retain their source scope.
- Adds 112 SQL fixtures for 13,872 total cases. Representative cases ran on Derby 10.17.1.0 and GBase 8s 8.8. Informix server validation and metadata for explicitly remote servers remain pending.

## 数据库方言

- Derby 支持 MERGE 的更新、删除、插入和条件分支。TABLE 函数源参与列绑定，并检查生成列写入规则。
- Informix 与 GBase 8s 支持跨库和跨服务器的表、列、星号及 DML 目标。诊断与补全使用同一连接的已验证缓存，AST 和 IR 保留原始名称及位置。
