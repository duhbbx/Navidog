# Quesail 0.58.61

- ChromaDB result rows support editing and deletion from the context menu for servers with conditional transactions enabled. Quesail reloads the selected record with its collection UUID and commits only against the server’s read token.
- Record updates submit the changed document, metadata, embedding or URI. Concurrent updates are reported as conflicts.

## 中文

- 在启用了条件事务的 ChromaDB 服务上，可从查询结果右键编辑或删除一条记录。操作按集合 UUID 精确读取当前记录，再携带服务端读取标记提交。
- 保存时只发送改动的文档、元数据、向量或 URI。服务端检测到并发变更时会提示重新读取。
