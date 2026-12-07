# Quesail 0.58.26

## 中文

- 支持 H2 2.3+ 原生物化视图的目录、定义、数据浏览、新建、删除和刷新。隐藏内部存储表，避免通过普通表工具修改。
- H2 表工具接入 SQL 脚本导出、建表投影复制、统计分析和表级授权。数据页可直接打开结构、属性和导入工具。
- 根据 Java 返回类型将 H2 ALIAS 分为函数和存储过程，按对应类型生成调用 SQL。改善查询结果和数据页的离线条件筛选。物化视图定义替换暂未开放。

## English

- Browse, inspect, create, drop, and refresh native H2 2.3+ materialized views. Internal backing tables are hidden from regular table tools.
- Export native H2 scripts, copy table projections, analyze tables, and manage table grants from the navigator. Open structure, properties, and import tools from the data grid.
- List void Java aliases as procedures and generate CALL SQL. Filter cached rows offline. Replacing a materialized view definition remains unavailable.
