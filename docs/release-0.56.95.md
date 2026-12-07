# Quesail 0.56.95 · Redis 数据浏览和命令台

- 键列表支持按键名、字符串值或两者搜索，以及键类型、无过期筛选和自定义前缀分隔符。显示已加载数量、类型和 TTL。值搜索检查字符串值的前 4 KiB。
- 键详情支持刷新、自动刷新、复制、编辑和删除。字符串按原始字节显示，可选择压缩、Base64、MessagePack、Protobuf 字段及 PHP、Pickle、Java 的基本数据预览，以及 UTF-8、ASCII、Binary、JSON、Unicode JSON、YAML、XML、Hex 或 Base64 视图。
- 支持创建不同类型的键、批量修改 TTL 和删除所选键。集合可搜索成员，ZSet 可按分数筛选、添加成员和编辑成员分数。Set、Hash 和 ZSet 支持按成员删除。
- Redis 独立查询使用专用命令台，支持命令和参数补全、当前库提示、当前会话命令历史和批量命令输入。
