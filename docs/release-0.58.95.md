# Quesail 0.58.95

The embedded Codex CLI can submit a pending SQL proposal in **Request write review** mode. This mode explicitly allows the single proposal tool in the read-only CLI session. Quesail validates the target and SQL before queuing the proposal, and database execution still requires desktop approval.

## 中文

修复内嵌 Codex CLI 无法提交 SQL 写入审核的问题。「申请写入审核」模式单独允许提交待审核申请。Quesail 会先校验目标库和 SQL，数据库执行仍需在桌面批准。
