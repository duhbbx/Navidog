# Navidog 0.55.90

## English

- Added the Db2 LUW SET SCHEMA family, including CURRENT SQLID, quoted and ordinary schema names, authorization registers and embedded host variables. Native generation and the SQL outline keep the setting and its source location.
- Subsequent statements use the affected relation namespace and respect quoted case. Runtime-dependent values defer unqualified catalog checks. Explicitly qualified references and CTEs remain available. Routine resolution uses an independent SQL path, so cached routines are offered with explicit schema qualifiers.
- Db2 JDBC metadata lists schema names for completion. A schema name in the cache does not certify complete table metadata for that schema.

## 简体中文

- 支持 Db2 LUW 的 SET SCHEMA 及 CURRENT SQLID 写法、大小写敏感的 schema 名称、授权寄存器和嵌入式主机变量。SQL 导航与原生生成保留配置值及其位置。
- 后续语句按脚本中的 schema 查找表和字段。运行时才确定的 schema 会推迟未限定表名的校验，仍可解析带 schema 的名称和 CTE。例程使用独立的 SQL 路径，缓存候选会带上 schema 限定。
- Db2 JDBC 元数据提供 schema 名称补全。只有 schema 名称的缓存不会触发未加载表的缺失诊断。
