# Navidog 0.58.9

- Run SQL and InfluxQL against InfluxDB 3.x through its native HTTP query endpoints. Use the connection's default database or set the database and query parameters in a JSON query command.
- Browse JSONL results and apply offline WHERE filters. Result cells preserve numeric precision and null values.

## 中文

- 通过 InfluxDB 3.x 原生 HTTP 接口执行 SQL 和 InfluxQL。可从连接取得默认数据库，也可在 JSON 查询命令中指定数据库和参数。
- 查看 JSONL 查询结果并对缓存行使用 WHERE 筛选，保留数值精度及空值。

直接输入 SQL 即可使用连接的默认数据库。InfluxQL 查询可以使用以下命令格式。

```json
{"operation":"query","language":"influxql","db":"metrics","query":"SELECT * FROM cpu WHERE host = $host","params":{"host":"node-a"}}
```

实库验收待核。覆盖数据库授权、SQL 和 InfluxQL、批量时序查询及服务端错误。
