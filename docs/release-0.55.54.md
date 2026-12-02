# Navidog 0.55.54

## English

- SQL Server 2022 named windows can reference earlier or later definitions. The parser resolves each window's partition, ordering and frame separately and diagnoses cycles, duplicate names and attempts to redefine a component.
- Completion offers visible windows in OVER and WINDOW definitions, including after IGNORE NULLS and RESPECT NULLS. The compiler accepts a database compatibility level through the language options and the --sqlserver-compatibility CLI flag.
- Formatting preserves the named declarations. SQL generation uses the resolved inline OVER specification. Conversion records the expansion and can target earlier versions when the remaining query features are compatible.

## 简体中文

- SQL Server 2022 的命名窗口支持向前和向后引用。解析器分别解析分区、排序和帧，检查循环引用、重复名称和重复定义窗口组件。
- 编辑器在 OVER 和 WINDOW 定义处补全可见窗口名，也支持在 IGNORE NULLS 和 RESPECT NULLS 后补全。语言配置和命令行 --sqlserver-compatibility 可传入数据库兼容级别。
- 格式化保留命名窗口声明。SQL 生成使用已解析的内联 OVER 规格，转换明细记录展开步骤。其余语句兼容时，可转换到较早版本。

[SQL Server WINDOW clause](https://learn.microsoft.com/en-us/sql/t-sql/queries/select-window-transact-sql)
