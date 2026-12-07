# Quesail 0.56.21

## 简体中文

- MySQL 系列数据库导航新增“查询片段”目录，支持最多三级分组，同级分组名唯一；每级和未分组目录都能保存片段。
- SQL 编辑器选区右键“另存为片段”，必填名称、可选描述，名称在本地工作区唯一（含归档，忽略大小写与规范等价的 Unicode 差异）。片段名称创建后保持不变，以保护已有 SQL 引用；编辑 SQL、描述及分组可随时进行。
- 支持 `{{snippet: 名称}}` 嵌套引用与 `{{query: 查询库名称}}` 引用，执行、单条执行和执行计划前在后台展开。缺失引用、循环引用、过深嵌套和超大展开均会阻止执行。字符串、引号标识符和注释中的模板文字保持原样。
- `{{param}}` 复用安全的参数绑定流程，同名参数只输入一次，不将用户输入拼接成 SQL。片段编辑后所有引用下次执行立即生效。
- 片段支持载入 SQL 新建查询、引用新建查询、SQL 文件导出、归档及恢复。归档隐藏导航和自动补全候选，已有引用仍可执行。
- [使用说明与范围](query-snippets.md)：存储属于当前本地工作区，未引入团队账户、服务端权限或模型库。

## English

- Adds local MySQL-family query snippets with three folder levels, selection saving, descriptions, SQL export and query creation.
- Resolves nested snippet and saved-query references in the background before execution and uses bound template parameters. Detects missing references and cycles and bounds expansion.
- Archived names remain reserved; archived snippets remain callable while disappearing from navigation and completion. Restore is available from the archive dialog.

## 驱动与运行时

- 在「工具 → 驱动与运行时」按分类、协议、版本和可用状态查找驱动。选中驱动后查看配置要求和可执行操作。
- 「JDBC 与 Java」展示 Java 25、托管 JDBC 和厂商驱动。通过连接设置打开时，可为该连接选择本地 JAR。
- 「存储占用」显示托管 Java、原生组件和 JDBC 驱动的文件大小，可直接打开组件目录。
- [驱动接入路线图](product-roadmap.md) 覆盖 57 项数据库、数据仓库、图数据库、时序、键值和消息队列需求。
