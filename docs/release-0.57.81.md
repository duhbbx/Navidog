# Navidog 0.57.81

## Apache Kylin

- 通过 Kylin JDBC 项目连接浏览 Schema、表和字段，支持查询、结果筛选、分页、目录搜索、数据字典与 CSV 导出。
- 使用 Kylin 公共 REST API 管理项目、来源表、逻辑视图、内部表、用户及权限。内部表批量操作先确认对象身份，再逐表重新核对和提交。
- 逻辑视图及内部表功能由服务器配置和权限决定。传统行级 DML、表空间、存储过程及触发器不属于 Kylin JDBC 工作区。
- 构建与离线用例覆盖 JDBC 项目地址、API 请求、响应解析和目录元数据。实际服务端操作待核。

## References

- [Kylin JDBC](https://kylin.apache.org/docs/integration/jdbc/)
- [Kylin REST API](https://kylin.apache.org/docs/restapi/intro/)
- [Kylin logical views](https://kylin.apache.org/docs/datasource/logical_view/)
