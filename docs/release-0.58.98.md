# Quesail 0.58.98

**Agent → Execute SQL directly** runs the model's complete SQL script when the reply finishes. The chat shows the script and outcome. The original database scope and current permissions are checked before dispatch. Risky statements follow the query safety settings.

SQLite SQL requests can use either the explicit main schema or the query editor’s implicit main schema. Direct execution reports whether the target, permissions, or script validation prevented dispatch.

## 中文

选择 **Agent → 直接执行 SQL** 后，模型返回完整脚本时会自动执行。对话内显示 SQL 和结果。执行前重新校验发起请求时绑定的库以及当前权限，高风险语句沿用查询安全设置。

修复 SQLite 显式选择 main 与查询编辑器采用默认 main 时的范围匹配。直接执行遇到目标变化、授权不足或脚本校验失败时会说明原因。
