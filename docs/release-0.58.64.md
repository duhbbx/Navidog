# Navidog 0.58.64

- Milvus results can open a single entity for deletion or native partial update. The editor discovers the actual primary key and verifies the collection, partition and current row before sending the request.
- Editing applies to manual-primary-key collections with an explicit partition and an unchanged required vector. This protects against inserting a replacement if the original entity disappears.

## 中文

- Milvus 结果行可直接删除或执行原生部分更新。提交前核对实际主键、集合、分区和当前记录。
- 编辑适用于手动主键集合，需确定分区并保留至少一个必填向量。原记录在提交时消失，必填向量可阻止创建替代记录。
