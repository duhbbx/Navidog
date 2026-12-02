# Navidog 0.55.0

- GitHub update checks honor the server's rate-limit reset and retry headers. The pause survives a restart and is loaded in the background.
- The manual update dialog shows when checks can resume and links to the GitHub releases page when the API is unavailable.

## 简体中文

- GitHub 更新检查按照服务端返回的限流解除时间和重试间隔暂停请求。应用在后台读取暂停状态，重启后仍然有效。
- 手动检查更新时会显示可重试时间。API 暂不可用时可直接打开 GitHub 发布页。
