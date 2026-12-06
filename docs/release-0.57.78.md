# Navidog 0.57.78

- Vertica parses standard, live aggregate and Top-K projection definitions, with column encoding, grouped storage, segmentation, K-safety and partition ranges. The script catalog tracks projection columns, rename, enable, disable and drop. Query diagnostics resolve the anchor table and projection layout references.
- Teradata parses count and fraction sampling, replacement, randomized allocation, and conditional strata. Local checks cover sample limits, exact fraction sums, SAMPLEID scope, and clauses that are incompatible with sampling.
- Adds 99 SQL fixtures for 13,657 total cases. Vertica and Teradata behavior was checked against the official SQL references. Native server integration remains to be verified. Vertica MATCH_COLUMNS, UDTF projections and remote projection discovery are pending.

## 数据库方言

- Vertica 支持标准、实时聚合与 Top-K 投影，解析列编码、存储分组、分段与分区范围。同一脚本中可以追踪投影重命名、启用、停用和删除。
- Teradata 支持按行数或比例抽样、分层条件、放回抽样与随机分配。校验累计比例、SAMPLEID 作用域以及不能和 SAMPLE 共用的查询语法。
- 新增 99 条 SQL 用例，累计 13,657 条。两种方言已按官方参考核对，原生服务器联测待完成。
