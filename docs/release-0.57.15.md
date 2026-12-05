# Navidog 0.57.15

- Add independent PolarDB-X Standard Edition, HSQLDB / HyperSQL and Apache Derby connection presets.
- Add Sequence Engine browsing, metadata, CREATE definitions and deletion, retaining NUMBER / TIMESTAMP distinctions without consuming values. Parameter ALTER is unavailable in the verified upstream implementation.
- Add HSQLDB sequence creation, parameter editing and deletion; add Derby creation, metadata and RESTRICT deletion without advertising unsupported ALTER or rename.
- Supply GBase 8a’s official JDBC driver class and MySQL lexical rules. Keep sequences disabled until product-version catalog support can be established; document the official-manual audit separately from GBase 8s / 8c support.

## 中文

- 新增 PolarDB-X 标准版、HSQLDB / HyperSQL、Apache Derby 独立连接和序列对象入口。
- 按厂商实际能力开放新建、属性、定义、修改或删除，读取属性不消耗序列值。
- GBase 8a 单独核验，不混用 GBase 8s / 8c 的目录和语法。

See [sequence objects](sequence-objects.md) for prerequisites and validation evidence.
