# Quesail 0.58.83

- Custom JDBC and JDBCX connections to PostgreSQL 12 or later support function and procedure design, typed calls, NOTICE and WARNING capture, trigger design, and the user and role workspace. The server's JDBC capabilities determine which actions are available.
- IBM Informix and GBase 8s can insert native SPL tracing statements, open a query with the saved routine call, and read a downloaded server trace to inspect variables, calls, returns, and errors.
- SUNDB function and procedure calls can collect `DBMS_OUTPUT` alongside returned values and errors. The editor can insert variable output statements into a local draft before saving.

## 中文

- 自定义 JDBC 和 JDBCX 连接到 PostgreSQL 12 或更高版本时，支持函数、存储过程和触发器设计，以及用户与角色管理。例程可以绑定参数调用，跟踪时可查看服务器返回的 NOTICE 和 WARNING。
- IBM Informix 和 GBase 8s 支持插入原生 SPL 追踪语句、在查询页打开已保存例程的调用 SQL，并在例程设计器中读取下载后的服务端追踪文件，查看变量、调用、返回值和错误。
- 科蓝 SUNDB 可在调用函数和存储过程时收集同一会话中的 `DBMS_OUTPUT`，并与返回值和错误一同展示。编辑器支持在本地草稿中插入变量输出语句。
