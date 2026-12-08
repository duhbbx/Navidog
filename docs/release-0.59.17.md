# Quesail 0.59.17

The Agent keeps brief error summaries for earlier rejected SQL attempts. Oversized SQL is also summarized before the next model request. SQL preflight errors show the measured UTF-8 size and configured limit, or the recognized statement type when the execution policy rejects it.

## 中文

Agent 重试时会将较早被拒绝的 SQL 和超长脚本压缩为简短的错误摘要。脚本超限提示会显示实际 UTF-8 大小和配置上限，语句类型受限时会显示识别到的类型。
