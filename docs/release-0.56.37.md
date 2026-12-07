# Quesail 0.56.37

- 新增 InterSystems IRIS 连接。填写服务主机、端口和 Namespace。可安装托管的官方 JDBC 3.11.0，也可自选厂商 JAR。
- 新增独立的 InterSystems Caché 连接配置。高级设置使用与服务器匹配的 `cachejdbc.jar`，可选择 Java 17 运行时。
- IRIS 使用 JDBC 浏览 Namespace 下的 Schema、表、视图、字段和主键。查询用 Schema 限定对象名称，避免修改服务器的默认 Schema。
