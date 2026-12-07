#pragma once
#include "quesail/catalog.hpp"
#include <stdexcept>
namespace quesail {
inline QString decodeIvorySqlIdentifier(QString token) {
    auto name = token.mid(3, token.size() - 4);
    // Generated identifiers use the default escape and only escape literal backslashes.
    for (qsizetype index = name.indexOf('\\'); index >= 0; index = name.indexOf('\\', index + 2))
        if (index + 1 == name.size() || name.at(index + 1) != '\\')
            throw std::runtime_error("对象名称使用了设计器不支持的 Unicode 转义");
    return name.replace("\"\"", "\"").replace("\\\\", "\\");
}
inline QString ivorySqlCatalogRelationName(const CatalogNode& node) {
    const auto object = quoteIdentifier(node.object, DatabaseKind::PostgreSQL);
    return node.schema.isEmpty() ? object : quoteIdentifier(node.schema, DatabaseKind::PostgreSQL) + '.' + object;
}
// Oracle-compatible IvorySQL swaps uniformly cased quoted identifiers.
// Catalog values are physical names; apply this inverse only when emitting SQL.
inline QString ivorySqlIdentifierCase(QString name) {
    bool upper=false,lower=false;
    for(const auto c:name){upper|=c>='A' && c<='Z';lower|=c>='a' && c<='z';}
    if(upper && lower)return name;
    for(int i=0;i<name.size();++i){const auto c=name[i].unicode();
        if(!upper && c>='a' && c<='z')name[i]=QChar(ushort(c-('a'-'A')));
        else if(upper && c>='A' && c<='Z')name[i]=QChar(ushort(c+('a'-'A')));
    }
    return name;
}
inline bool ivorySqlInterchangesCase(Database& db,const Cancellation& c) {
    if(c->load())throw std::runtime_error("操作已停止");
    const auto r=db.executeDefinition("SELECT current_setting('ivorysql.compatible_mode',true),current_setting('ivorysql.enable_case_switch',true),current_setting('ivorysql.identifier_case_switch',true)",{1,8192,512},c);
    if(r.cancelled || c->load())throw std::runtime_error("操作已停止");
    if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());
    if(r.truncated || r.cellTruncated || r.rows.size()!=1 || r.rows[0].size()!=3)throw std::runtime_error("无法确认 IvorySQL 标识符模式");
    return r.rows[0][0].toString()=="oracle" && r.rows[0][1].toString()=="on" && r.rows[0][2].toString()=="interchange";
}
}
