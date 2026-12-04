# Navidog 0.56.27

- 重排新建和编辑连接的表单。常规页把主机和端口放在同一行，身份验证单独成组。高级选项按连接行为、驱动与配置、会话设置分组。
- SSL、SSH、HTTP 和备注页统一表单间距、输入控件与可滚动区域。使用 Lucide 图标标识标签、浏览文件、切换密码可见性和主要操作。
- 连接测试和保存仍是独立操作。切换标签页时，已显示的密码会恢复遮盖。

- RabbitMQ 增加原生 Management HTTP(S) 连接。左侧导航支持虚拟主机、队列、交换机和绑定，工作区显示集群及资源指标。
- 达梦 DM8 在 schema 下显示序列，表定义显示表和字段注释。达梦 JDBC 会话使用独立辅助进程，取消超时时可关闭该会话并保留其他连接。
- 增加 Oracle 服务名、SID、TNS 别名的真实服务回归。驱动、服务器版本和验证范围见 [数据库驱动验收](native-driver-validation.md)。

## English

- Reorganizes connection forms into address, authentication, driver, session, and transport sections. Places port next to host and keeps the action bar visible while fields scroll.
- Adds Lucide icons for tabs and actions, plus password visibility controls that hide the password again when leaving a tab.
