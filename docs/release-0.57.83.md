# Navidog 0.57.83

- CUBRID models SET, MULTISET, LIST, and SEQUENCE declarations, brace literals, and collection constructors backed by queries. It binds collection predicates and reports invalid arithmetic, casts, and scalar writes.
- CrateDB parses object literals, binds nested object keys and array projections, and follows the session option for missing dynamic object keys. STRICT fields are checked independently.
- Adds 101 SQL fixtures for 14,136 total. Native behavior was checked against CUBRID 11.4.7 and CrateDB 6.5.1.

## 数据库方言

- CUBRID 支持集合类型、多域、集合字面量、多列查询构造器、成员关系和集合算术。
- CrateDB 支持对象字面量、数组对象字段投影、严格字段诊断和未知键会话选项。
