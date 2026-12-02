# Navidog 0.55.96

## English

- PostgreSQL can replace a generation expression from version 17 and remove a stored expression from version 13. SQL regeneration preserves the action and optional IF EXISTS guard.
- Bind replacement expressions to the altered row type, diagnose invalid generation targets, and offer version-aware clauses and eligible row columns. PostgreSQL 18 native verification covered eight round-trips and 12 rejections.

## 简体中文

- 支持 PostgreSQL 17 起修改生成表达式，以及 PostgreSQL 13 起移除存储生成表达式。SQL 回写保留具体操作和 IF EXISTS。
- 按变更后的行结构绑定替换表达式，检查无效变更，并按版本补全子句和可引用字段。PostgreSQL 18 实库验证了 8 个往返用例和 12 个拒绝用例。
