#include "olap_routines.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/standard_routines.hpp"
#include "quesail/expression_routines.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/iris_sources.hpp"
#include <stdexcept>
namespace quesail {
QString routineInputTypeSignature(const QVector<CatalogNode>& parameters) {
    QStringList types;
    for(const auto& arg:parameters) {
        const auto split=arg.detail.indexOf(' ');if(split<0)throw std::runtime_error("例程参数类型不完整");
        const auto mode=arg.detail.left(split);if(mode=="OUT" || mode=="RETURN")continue;
        if(mode!="IN" && mode!="INOUT" && mode!="VARIADIC")throw std::runtime_error("例程参数模式无效");
        types<<arg.detail.mid(split+1);
    }
    return types.join(", ");
}
bool usesGaussRoutines(DatabaseKind k) {
    return k==DatabaseKind::OpenGauss || k==DatabaseKind::GaussDb || k==DatabaseKind::Vastbase || k==DatabaseKind::GBase8c || k==DatabaseKind::MogDb;
}
DatabaseKind routineSqlKind(DatabaseKind k) {
    using K = DatabaseKind;
    switch (k) {
    case K::TimescaleDb: case K::YugabyteDb: case K::CockroachDb: case K::Doltgres:
    case K::CustomPostgres:
    case K::HighGo: case K::Kingbase: case K::UxDb:
    case K::OpenGauss: case K::GaussDb: case K::Vastbase: case K::GBase8c:
    case K::MogDb: case K::IvorySql:
        return K::PostgreSQL;
    case K::CustomMySql: case K::GoldenDb: case K::GBase8a:
        return K::MySQL;
    case K::Dameng: case K::YashanDb:
        return K::Oracle;
    default: return k;
    }
}
bool hasSpecializedRoutineDesign(DatabaseKind k) {
    return k==DatabaseKind::Databend || usesOlapRoutines(k) || usesStandardRoutines(k) || isInterSystems(k) || k==DatabaseKind::Redshift || k==DatabaseKind::Vertica || k==DatabaseKind::Teradata || k==DatabaseKind::Exasol || usesVendorRoutines(k) || usesExpressionRoutines(k) || k==DatabaseKind::H2 || k==DatabaseKind::H2Legacy || k==DatabaseKind::Db2 || k==DatabaseKind::Firebird;
}
bool supportsRoutineDesign(DatabaseKind driver, const QString& kind) {
    if (!isRoutineObject(kind)) return false;
    if (usesOlapRoutines(driver) || driver==DatabaseKind::Exasol || driver==DatabaseKind::Dremio) return kind=="function";
    if (driver==DatabaseKind::Hive || usesSparkObjectDialect(driver) || driver==DatabaseKind::Impala) return kind=="function";
    // TDSQL distributed MySQL has no routine support; Dolt implements procedures only.
    if(driver==DatabaseKind::TdSql || (driver==DatabaseKind::Dolt && kind=="function"))return false;
    using K = DatabaseKind;
    if((driver==K::Spanner || driver==K::Trino || usesExpressionRoutines(driver)) && kind=="procedure")return false;
    const auto k = routineSqlKind(driver);
    return (isMySqlFamily(k) && k != K::TiDB) ||
           k == K::PostgreSQL || k == K::PolarDbPostgres || usesOracleSql(k) || k == K::SQLServer || k==K::DatabricksSql ||
           hasSpecializedRoutineDesign(driver);
}
QString routineDesignHint(DatabaseKind k) {
    if(k==DatabaseKind::Exasol)return "Exasol SQL 函数使用完整定义编辑。保存通过事务中的 CREATE OR REPLACE，核对所有者和显式授权。";
    if(k==DatabaseKind::Teradata)return "Teradata SQL 函数按 SPECIFIC NAME 定位，存储过程保留完整 SQL 定义。调用过程支持 IN、OUT 和 INOUT 参数。";
    if(k==DatabaseKind::Databend)return "Databend 函数和过程属于租户。SQL lambda 通过 ALTER FUNCTION 原位更新；过程按 ID 和完整签名定位，替换时恢复访问授权和所有者。外部语言定义仅供查看。";
    if (k==DatabaseKind::Informix) return "按原生 ID 和完整参数签名定位 SPL 例程。定义编辑在日志事务内完成并保留执行授权。";
    if(k==DatabaseKind::GBase8s)return "SPL / PL/SQL 例程按原生 ID 和完整参数签名定位。SPL 修改在日志事务内重建并保留执行授权；GBase Oracle 模式原位替换，失败尝试恢复原定义。模板沿用 JDBC URL 的 SQLMODE，带引号标识符需要 DELIMIDENT=y。外部例程和无法还原的修改器仅供查看。";
    if(k==DatabaseKind::XuguDb)return "虚谷通过原生目录读取完整定义，保留对象 ID；保存通过 CREATE OR REPLACE 编译，支持独立 RECOMPILE。已有例程保留参数类型和模式。";
    if(k==DatabaseKind::HsqlDb)return "HyperSQL 使用完整 SQL/PSM 或 Java 绑定定义，按 SPECIFIC NAME 区分重载。已有例程通过 ALTER SPECIFIC ROUTINE 修改主体，保留参数、声明属性、权限和依赖。";
    if(k==DatabaseKind::Derby)return "Derby 例程绑定 Java 静态方法；定义页编辑数据库中的绑定声明，Java 实现由外部类或 JAR 维护。修改通过事务内重建保留执行权限，失败回滚。OUT / INOUT 参数须使用 JDBC CallableStatement 调用。";
    if(k==DatabaseKind::SunDb)return "SUNDB PSM 源码来自当前 Schema。保存时通过 CREATE OR REPLACE 编译，调用时使用 JDBC 绑定输入和输出参数。";
    if(k==DatabaseKind::Oscar || k==DatabaseKind::Inceptor || k==DatabaseKind::ArgoDb)return "完整源码来自当前数据库的系统目录。保存通过 CREATE OR REPLACE 编译，提交前核对原定义。星环模板使用 Oracle 方言，也可粘贴 Db2 方言的完整定义；重载按完整参数类型签名定位。手工 JDBC 地址和驱动保持原连接配置。";
    if(k==DatabaseKind::YugabyteDb)return "YugabyteDB 默认自动提交 DDL。已有例程保留参数名称、类型和模式，可编辑默认值、例程体和其他选项；修改签名请新建重载。保存前核对原定义，不将 DDL 失败标记为事务回滚。";
    if(k==DatabaseKind::Cache)return "Caché 使用 SQL 和 ObjectScript 新建例程。已有类成员源码可查看，SQL 调用可在查询页执行。";
    if(k==DatabaseKind::Iris)return "IRIS 新建例程使用 SQL 和 ObjectScript；已有方法编辑原方法体（请保留命令缩进），类查询编辑 SQL 查询体，保留所属类、参数、成员属性和执行授权。保存会编译所属类，失败时恢复原源码并重新编译；部署类只读。";
    if(k==DatabaseKind::Spanner)return "Spanner GoogleSQL 函数放在命名 Schema 中，服务器须支持 SQL UDF 或远程函数。完整定义通过当前连接的官方数据库 DDL 接口读取；保存使用 CREATE OR REPLACE，保留定义中的远程选项。用户存储过程、触发器和 PostgreSQL 方言函数不提供设计入口。";
    if(k==DatabaseKind::Trino)return "Trino 目录函数按 Catalog、Schema 和完整参数类型签名定位。所在连接器必须支持 UDF 存储；保存使用 CREATE OR REPLACE，修改参数类型请新建重载。";
    if(k==DatabaseKind::Vertica)return "编辑 SQL 函数和 PL/vSQL 存储过程。已有定义按完整参数签名原位替换。修改签名时请新建重载。";
    if(k==DatabaseKind::Redshift)return "Redshift SQL UDF 使用位置参数 $1、$2；存储过程使用 PL/pgSQL。完整定义保留参数签名、易变性和过程选项；已有例程通过事务内 CREATE OR REPLACE 更新，签名变化会回滚。Python UDF 定义仅供查看。";
    if(k==DatabaseKind::DatabricksSql)return "例程使用 Unity Catalog 和完整 SQL 定义。过程使用 BEGIN / END，执行 OUT 参数时由 SQL 会话变量接收。";
    if(k==DatabaseKind::Snowflake)return "Snowflake 例程按完整参数类型签名定位。保存使用 CREATE OR REPLACE 和 COPY GRANTS 保留执行授权；修改参数签名请新建重载。";
    if(k==DatabaseKind::BigQuery)return "BigQuery 例程使用 GoogleSQL，定义来自数据集 INFORMATION_SCHEMA。读取和保存的作业位置必须与数据集位置一致。";
    if(k==DatabaseKind::SapHana)return "SAP HANA 使用 SQLScript。已有例程通过 ALTER 原位修改；完整定义保留 SQL SECURITY 和 DEFAULT SCHEMA。";
    if(k==DatabaseKind::DuckDb)return "DuckDB 函数使用持久化 SQL 宏；同一宏的重载一起编辑，完整定义保留类型、默认参数和表宏。没有独立存储过程或编译操作。";
    if(k==DatabaseKind::ClickHouse)return "ClickHouse SQL 函数属于整个服务器，使用 lambda 表达式。保存使用 CREATE OR REPLACE；外部可执行 UDF 由服务器配置管理。";
    if(k==DatabaseKind::H2 || k==DatabaseKind::H2Legacy)return "H2 ALIAS 使用 Java 方法或源码；函数与过程共用 ALIAS 目录，同一别名的 Java 重载一起编辑。保存会删除重建，失败时尝试恢复原定义；多个重载时请按定义选择调用参数。";
    if(k==DatabaseKind::Db2)return "Db2 例程通过 SPECIFIC NAME 精确定位；SQL 例程原位替换，并保留创建时的 Schema 和 SQL PATH。修改参数签名请新建重载。";
    if(k==DatabaseKind::Firebird)return "Firebird 存储例程使用 PSQL。保存通过 CREATE OR ALTER 原位更新，保留权限和依赖；可选过程可生成 SELECT 调用。";
    if (k == DatabaseKind::Dolt)
        return "Dolt 支持存储过程。保存会核对创建选项和原有授权，再写入所选分支的工作集。";
    if (isMySqlFamily(routineSqlKind(k)) && k != DatabaseKind::TiDB)
        return "保存已有例程会核对原定义、创建会话选项和授权，再删除重建；失败时尝试恢复。";
    return {};
}
}
