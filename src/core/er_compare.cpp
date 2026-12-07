#include "quesail/er_model.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <algorithm>
#include <stdexcept>

namespace quesail::er {
QVector<StructureDifference> compare(const Project& model,const Project& target,const Cancellation& cancel) {
    if (model.driver!=target.driver && !(isMySqlFamily(model.driver) && isMySqlFamily(target.driver)))
        throw std::runtime_error("模型与目标数据库方言不兼容");
    QMap<QString,const Entity*> left,right;
    const auto collect=[](const Project& project,QMap<QString,const Entity*>& values) {
        for(const auto& e:project.entities) if(!e.removed) {
            if(values.contains(e.table.node.object)) throw std::runtime_error("存在跨 Schema 的同名对象，请按单个 Schema 比对");
            values.insert(e.table.node.object,&e);
        }
    };
    collect(model,left);collect(target,right);
    QVector<StructureDifference> changes;
    const auto add=[&](const QString& object,const QString& path,const QString& a,const QString& b) {
        if(changes.size()>=100000) throw std::runtime_error("结构差异超过 100000 项，请缩小比对范围");
        changes.push_back({object,path,a,b});
    };
    const auto clean=[](const TableDefinition& table,const Project& scope) {
        auto value=tableDefinitionJson(table);
        for(const auto* key:{"node","exists","detailsLoaded","rawSql","sqlMode"}) value.remove(key);
        auto columns=value["columns"].toArray();
        for(int i=0;i<columns.size();++i) {
            auto col=columns[i].toObject();col.remove("originalName");col.remove("protected");columns[i]=col;
        }
        value["columns"]=columns;
        auto objects=value["objects"].toArray();
        for(int i=0;i<objects.size();++i) {
            auto obj=objects[i].toObject();
            for(const auto* key:{"originalName","protected","sql","sqlMode"}) obj.remove(key);
            const auto ownScope=isMySqlFamily(scope.driver)?scope.database:scope.schema;
            if(obj["referenceSchema"].toString()==ownScope) obj["referenceSchema"]="";
            objects[i]=obj;
        }
        // Object metadata order is not significant; column order is.
        std::vector<QJsonValue> sorted;for(const auto& o:objects) sorted.push_back(o);
        std::sort(sorted.begin(),sorted.end(),[](const auto& a,const auto& b) {
            return QJsonDocument(a.toObject()).toJson(QJsonDocument::Compact)<QJsonDocument(b.toObject()).toJson(QJsonDocument::Compact);
        });
        objects={};for(const auto& o:sorted) objects.append(o);value["objects"]=objects;
        value["kind"]=table.node.kind;
        if(table.node.kind=="view") value["viewSql"]=table.rawSql.trimmed();
        return value;
    };
    const auto display=[](const QJsonValue& value) {
        return QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    };
    std::function<void(const QString&,const QString&,const QJsonValue&,const QJsonValue&)> diff;
    diff=[&](const auto& object,const auto& path,const auto& a,const auto& b) {
        if(cancel && cancel->load()) throw std::runtime_error("结构比对已停止");
        if(a==b) return;
        if(a.isObject() && b.isObject()) {
            const auto av=a.toObject(),bv=b.toObject();auto keys=av.keys()+bv.keys();keys.removeDuplicates();
            for(const auto& key:keys) diff(object,path.isEmpty()?key:path+"."+key,av[key],bv[key]);
        } else if(a.isArray() && b.isArray()) {
            const auto av=a.toArray(),bv=b.toArray();
            for(int i=0;i<std::max(av.size(),bv.size());++i) diff(object,path+QString("[%1]").arg(i+1),i<av.size()?av[i]:QJsonValue{},i<bv.size()?bv[i]:QJsonValue{});
        } else add(object,path,display(a),display(b));
    };
    for(auto it=left.cbegin();it!=left.cend();++it) {
        if(cancel && cancel->load()) throw std::runtime_error("结构比对已停止");
        if(!right.contains(it.key())) add(it.key(),"对象","模型中存在","目标中不存在");
        else diff(it.key(),{},clean(it.value()->table,model),clean(right[it.key()]->table,target));
    }
    for(auto it=right.cbegin();it!=right.cend();++it)
        if(!left.contains(it.key())) add(it.key(),"对象","模型中不存在","目标中存在");
    return changes;
}
}
