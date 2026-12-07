# Quesail 0.57.51

## 金篆 GoldenDB 对象操作

- 金篆 GoldenDB 连接使用原生 MySQL 协议。支持数据库目录、普通表与视图设计、表数据页、用户授权和对象搜索。SQL 转储可使用与实例兼容的 `mysqldump`。
- 新建表可使用实例默认分布或为主键指定哈希分布和 DBGroup。复制表保留原始建表定义。表设计器可创建普通全局索引。包含特殊选项的已有全局索引可查看，维护时使用原生 SQL。
- 可通过主键编辑表数据，在同一事务内锁定并核对原记录。查询结果集只有在实例返回可验证的对象标识后才开放直接编辑。
- Oracle 兼容租户提供程序包成员、独立编译及物化视图操作。触发器状态、物化视图刷新与表空间目录根据实例暴露的系统目录和权限启用。表空间可查看，集群物理存储操作由运维平台管理。
- 在构建和离线测试中检查 SQL 生成、路由保护及目录识别。实际执行和租户兼容性待核。

参考 [中兴通讯 GoldenDB V6 技术白皮书](https://www.zte.com.cn/content/dam/zte-site/res-www-zte-com-cn/goldendb/260403%E5%86%85%E5%AE%B9%E6%9B%B4%E6%96%B0%E7%B4%A0%E6%9D%90/%E4%B8%AD%E5%85%B4%E9%80%9A%E8%AE%AFGoldenDB%E6%95%B0%E6%8D%AE%E5%BA%93V6%E6%8A%80%E6%9C%AF%E7%99%BD%E7%9A%AE%E4%B9%A6.pdf#page=43) 和 [华为云 UGO 的 GoldenDB 源端权限说明](https://support.huaweicloud.com/ugo_faq/ugo_04_0333.html)。
