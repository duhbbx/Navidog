#pragma once

#include "quesail/database.hpp"
#include "quesail/sql.hpp"
#include <QMap>

namespace quesail {

enum class JdbcTransportVerification : quint8 { None, DamengTls, AccessReadOnly, Neo4jReadOnly, SpannerGoogleSql, SpannerPostgres, AccessWritable };

struct JdbcConnectionSpec {
    QString driverJar;
    QString driverClass;
    QString url;
    QMap<QString, QString> properties;
    sql::Dialect scriptDialect;
    int connectTimeout;
    int readTimeout;
    bool isolatedProcess=false;
    bool supportsTransactions=true;
    JdbcTransportVerification verification = JdbcTransportVerification::None;
    QString expectedProduct, javaExecutable;
    QStringList vmOptions;
    int cancelGraceMs=3000;
    bool genericJdbc=false;
};

bool bundledJdbcAvailable();
std::unique_ptr<Database> connectJdbc(const JdbcConnectionSpec&);
std::unique_ptr<Database> connectJdbcProduct(const ConnectionProfile&,bool isolatedProcess=false);
std::unique_ptr<Database> connectDameng(const ConnectionProfile&);

}
