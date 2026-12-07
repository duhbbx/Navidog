# Navidog 0.58.39

## 中文

- 在 Consul 目录按前缀浏览键，在查询和搜索结果中打开、编辑或删除选中的键。
- 新增、编辑和删除使用 CAS。编辑器支持文本、Base64 以及完整的 64 位标记，保留已读到的版本信息。
- 搜索可按键名或键值逐条返回命中。结果支持离线 WHERE、排序和导出。
- KV 令牌可通过配置的起始前缀验证。目录会提示 ACL 过滤或读取上限。
- 访问控制目录支持查看、创建、编辑和删除令牌、角色与策略。修改前核对对象版本。新令牌密钥只在创建窗口显示一次。

## English

- Browse Consul keys by prefix and open, edit, or delete specific keys from the catalog or results.
- Create, update, and delete using CAS. The editor handles text, Base64, and full-width unsigned flags while retaining the loaded revision.
- Stream key-name and key-value search matches. Filter cached results with WHERE, sort them, or export them.
- Verify KV-only tokens against the configured starting prefix. The catalog indicates ACL filtering or read limits.
- Browse and manage ACL tokens, roles, and policies. The editor checks the loaded object version before submitting and displays a new token secret only in the creation window.
