#pragma once
#include "navidog/catalog.hpp"
#include <stdexcept>
namespace navidog {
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
inline QString ivorySqlRoutineTarget(const CatalogNode& n,bool interchange) {
    const auto quote=[&](const QString& s){return quoteIdentifier(interchange?ivorySqlIdentifierCase(s):s,DatabaseKind::PostgreSQL);};
    return quote(n.schema)+"."+quote(n.object);
}
}
