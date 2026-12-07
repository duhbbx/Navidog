# Quesail 0.55.94

## English

- PostgreSQL 18 supports virtual generated columns, including the omitted storage keyword. Earlier targets retain the explicit STORED requirement. Conversion keeps storage semantics, and completion suggests valid storage keywords for the selected server version.
- Validate generated references, known non-immutable expressions, PostgreSQL system columns, explicit user-defined types and routines, and keys or indexes that use virtual columns. Native PostgreSQL 18 verification covered eight matching round-trips and 18 rejections.

## 简体中文

- 支持 PostgreSQL 18 显式及默认的虚拟生成列。旧版本按要求使用 STORED，转换保留存储语义，补全根据服务器版本提供可用关键字。
- 检查生成列互相引用、已知非 IMMUTABLE 表达式、系统列、显式用户自定义类型和函数，以及虚拟列参与键约束和索引。PostgreSQL 18 实库验证了 8 个往返用例和 18 个拒绝用例。
