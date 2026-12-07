# Navidog 0.58.50

## English

- Browse JetStream server information, streams, and individual consumer delivery and acknowledgement positions.
- Read retained messages by sequence or Subject and follow new retained messages for a bounded interval. These reads create no consumer and leave existing consumer positions alone.
- Publish UTF-8 or Base64 bodies with Subject confirmation, expected Stream validation and an optional message ID. Results show the acknowledged sequence and duplicate status.

## 简体中文

- 可在目录查看 JetStream 服务信息，以及各个 Consumer 的投递和确认位置。
- 可按序号或 Subject 预览保留消息，也可在指定时间内跟踪新消息。读取不创建 Consumer 或提交已有 Consumer 的位点。
- 发布支持 UTF-8 和 Base64 消息体、Subject 确认、目标 Stream 校验及可选去重 ID。结果显示确认序号和是否重复投递。
