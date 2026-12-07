# Quesail 0.58.38

## 中文

- 通过 ZooKeeper 目录、搜索结果和查询结果可新增持久节点与持久顺序节点，编辑文本、Base64 或 NULL 数据，以及删除空节点。
- 节点数据与 ACL 各自按原生版本提交。编辑器读取到创建事务 ID 时，写入前会核对节点身份。
- 搜索支持节点路径和内容，边扫描边显示命中，默认排除系统子树。可在目录查看 ACL 和会话状态，监听节点与子节点变化。
- 查询结果支持离线 WHERE、CSV 和 JSON 导出。

## English

- Create persistent or persistent sequential ZooKeeper nodes, edit text, Base64, or NULL data, and delete empty nodes from the catalog and results.
- Data and ACL changes use their native version checks. When the editor has the creation transaction ID, it checks node identity before submitting a change.
- Stream matches for node paths and data. Search excludes the system tree by default. Inspect ACLs and session status or watch nodes and their children from the catalog.
- Filter cached results with WHERE and export them as CSV or JSON.
