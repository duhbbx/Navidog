# Navidog 0.56.1

## 中文

- 集合运算按数据库及版本解析、诊断和补全。Oracle 21c 起支持新增的集合运算写法，MySQL 8.0.31 起支持 INTERSECT 和 EXCEPT。TiDB 和 OceanBase MySQL 模式按各自支持的量词检查。
- SQL 转换保留集合运算的分组及优先级。对已验证的整数与 NULL，支持在兼容的目标方言间转换 INTERSECT ALL 和 EXCEPT ALL，保留重复次数。
- Oracle 对能确认类型组的集合运算检查列类型，格式化会识别集合运算的操作符和量词。

## English

- Parse, diagnose, and complete set operations using engine and version capabilities. Oracle 21c and MySQL 8.0.31 enable their respective newer forms. TiDB and OceanBase MySQL mode validate quantifiers independently.
- SQL translation preserves grouping and precedence. For verified integer and NULL operands, INTERSECT ALL and EXCEPT ALL preserve row multiplicities across compatible dialects.
- Oracle validates known column type groups in set operations. Formatting recognizes set operators and quantifiers.
