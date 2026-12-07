#include "navidog/questdb.hpp"
#include "navidog/tdengine.hpp"
#include "navidog/iotdb.hpp"
#include "navidog/cnosdb.hpp"
#include "navidog/statement_templates.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/manticore.hpp"
#include "navidog/access.hpp"
#include <stdexcept>
namespace navidog {
QString statementTemplate(const ConnectionProfile& p,const TableDefinition& definition,StatementTemplate kind){
    if(definition.columns.isEmpty())throw std::runtime_error("未读取到字段，无法生成 SQL");
    const auto table=tableQualifiedName(p,definition.node);QStringList all,writable,editable;
    if ((p.driver==DatabaseKind::Access || isInterSystems(p.driver)) && kind==StatementTemplate::Select) return "SELECT TOP 100 * FROM "+table+";\n";
    if (p.driver==DatabaseKind::CnosDb) {
        if (kind==StatementTemplate::Select) return cnosDbSelect(definition,{}, {},100,0)+";\n";
        if (!cnosDbCanWrite(p,definition)) throw std::runtime_error("请选择 CnosDB 时序表");
        QStringList keys, placeholders, changes;
        for (const auto& field:definition.columns) {
            const auto name=cnosDbIdentifier(field.name);
            all<<name;
            placeholders<<"NULL";
            if (field.primaryKey) keys<<name+" = NULL";
            if (field.attributes=="FIELD") changes<<name+" = "+name;
        }
        const auto where=" WHERE "+keys.join(" AND ")+";\n";
        if (kind==StatementTemplate::Delete) return "-- 填写目标时间戳和标签。\nDELETE FROM "+table+where;
        if (kind==StatementTemplate::Update) return "-- 填写目标时间戳、标签和新值。\nUPDATE "+table+" SET "+changes.join(", ")+where;
        return "-- 填写时间戳、标签和字段值。\nINSERT INTO "+table+" ("+all.join(", ")+") VALUES ("+
            placeholders.join(", ")+");\n";
    }
    if (p.driver==DatabaseKind::IoTDb) {
        if (kind==StatementTemplate::Select) return iotdbSelect(p,definition,{}, {},100,0)+";\n";
        if (!iotdbCanWrite(p,definition)) throw std::runtime_error("请选择物理表或设备");
        QStringList fields, points, values, keys;
        for (const auto& field:definition.columns) {
            if (!field.protectedReason.isEmpty()) continue;
            const auto name=iotdbColumnName(p,field);
            fields<<name;
            values<<"NULL";
            if (field.primaryKey) keys<<name+" = NULL";
            else if (!p.iotdbTable) points<<table+'.'+name;
        }
        if (kind==StatementTemplate::Delete)
            return "-- 填写时间戳及设备键后执行。\nDELETE FROM "+
                (p.iotdbTable?table:points.join(", "))+" WHERE "+keys.join(" AND ")+";\n";
        const auto prefix=kind==StatementTemplate::Update ?
            QString("-- 使用相同时间戳及设备键重写要修改的非空字段。\n") :
            QString("-- 填写新记录的时间戳、设备键和数据字段。\n");
        return prefix+"INSERT INTO "+table+" ("+fields.join(", ")+')'+
            (!p.iotdbTable && definition.node.tableProperties.value("iotdbAligned").toBool()?" ALIGNED":"")+
            " VALUES ("+values.join(", ")+");\n";
    }
    if (p.driver==DatabaseKind::Tdengine) {
        QStringList values, assignments, keys;
        for (const auto& field:definition.columns) {
            const auto name=tdengineIdentifier(field.name);
            all<<name;
            if (tdengineTag(field)) continue;
            writable<<name;
            values<<"NULL";
            if (field.primaryKey) keys<<name+" = NULL";
            else assignments<<name+" = "+name;
        }
        if (kind==StatementTemplate::Select) return "SELECT "+all.join(", ")+" FROM "+table+" LIMIT 100;\n";
        if (kind==StatementTemplate::Delete) {
            if (keys.size()!=1) throw std::runtime_error("TDengine 仅允许以唯一主时间戳生成单行删除条件");
            return "-- 将 NULL 替换成待删除记录的主时间戳。\nDELETE FROM "+table+" WHERE "+keys.front()+";\n";
        }
        if (definition.engine=="SUPER_TABLE")
            throw std::runtime_error("请选择一个子表生成写入 SQL。");
        const auto head="INSERT INTO "+table+" ("+writable.join(", ")+") ";
        if (kind==StatementTemplate::Insert)
            return "-- 填写实际值和时间戳。相同主键的写入会更新记录。\n"+head+"VALUES ("+values.join(", ")+");\n";
        if (definition.node.tableProperties.value("tdengineGuardedUpdate").toBool())
            return "-- 填写赋值和主键。\nUPDATE "+table+" SET "+assignments.join(", ")+
                " WHERE "+keys.join(" AND ")+";\n";
        return "-- 将待改字段替换成表达式，并填写原记录主键。\n"+head+"SELECT "+
            writable.join(", ")+" FROM "+table+" WHERE "+keys.join(" AND ")+";\n";
    }
    if (p.driver==DatabaseKind::QuestDb) {
        QStringList values,assignments;
        for (const auto& field:definition.columns) {
            const auto name=quoteIdentifier(field.name,p.driver);
            all<<name;
            if (field.type=="BINARY") continue;
            writable<<name;
            values<<"NULL";
            if (!questDbDesignated(field)) assignments<<name+" = "+name;
        }
        if (kind==StatementTemplate::Select) return "SELECT "+all.join(", ")+" FROM "+table+" LIMIT 100;\n";
        if (kind==StatementTemplate::Delete) throw std::runtime_error("QuestDB 不支持删除单条记录");
        if (kind==StatementTemplate::Insert) {
            if (writable.isEmpty()) throw std::runtime_error("没有可写入的 QuestDB 字段");
            return "-- 填写实际值及指定时间戳后再执行。\nINSERT INTO "+table+" ("+
                writable.join(", ")+") VALUES ("+values.join(", ")+");\n";
        }
        if (assignments.isEmpty()) throw std::runtime_error("没有可编辑的普通 QuestDB 字段");
        return "-- 填写新值和实际筛选条件后再执行。\nUPDATE "+table+" SET "+
            assignments.join(", ")+" WHERE false;\n";
    }
    if (p.driver==DatabaseKind::Phoenix) {
        QStringList predicates,values;
        for (const auto& field:definition.columns) {
            auto name=quoteIdentifier(field.name,p.driver);
            if (!field.attributes.isEmpty()) name=quoteIdentifier(field.attributes,p.driver)+"."+name;
            all<<name;
            if (field.protectedReason.isEmpty() && (kind!=StatementTemplate::Update || field.primaryKey)) writable<<name;
            if (field.primaryKey) predicates<<name+" = NULL";
        }
        if (kind==StatementTemplate::Select) return "SELECT "+all.join(", ")+" FROM "+table+" LIMIT 100;\n";
        const QString instructions="-- 核对完整行键并填写实际值。Phoenix 使用 UPSERT 写入同行键。\n";
        if (kind==StatementTemplate::Delete) return instructions+"DELETE FROM "+table+" WHERE "+
            (predicates.isEmpty()?QString("1 = 0"):predicates.join(" AND "))+";\n";
        if (predicates.isEmpty()) throw std::runtime_error("未读取到 Phoenix 行键。");
        if (kind==StatementTemplate::Update)
            for (const auto& field:definition.columns) if (!field.primaryKey && field.protectedReason.isEmpty()) {
                const auto name=quoteIdentifier(field.name,p.driver);
                writable<<(field.attributes.isEmpty()?name:quoteIdentifier(field.attributes,p.driver)+"."+name);
            }
        for (const auto& field:writable) values<<"NULL";
        return instructions+"UPSERT INTO "+table+" ("+writable.join(", ")+") VALUES ("+values.join(", ")+");\n";
    }
    if (p.driver==DatabaseKind::Databend) {
        for (const auto& field:definition.columns) {
            const auto name=quoteIdentifier(field.name,p.driver);
            all<<name;
            if (field.protectedReason.isEmpty() && field.generatedExpression.isEmpty()) writable<<name;
        }
        if (kind==StatementTemplate::Select) return "SELECT "+all.join(", ")+" FROM "+table+" LIMIT 100;\n";
        if (kind==StatementTemplate::Delete) return "-- 逐项核对业务筛选条件。\nDELETE FROM "+table+" WHERE FALSE;\n";
        if (writable.isEmpty()) throw std::runtime_error("没有可写入字段。");
        QStringList values;
        for (const auto& field:writable) values << (kind==StatementTemplate::Update?field+" = "+field:QString("NULL"));
        if (kind==StatementTemplate::Update) return "-- 逐项核对业务筛选条件。\nUPDATE "+table+" SET "+values.join(", ")+" WHERE FALSE;\n";
        return "INSERT INTO "+table+" ("+writable.join(", ")+") VALUES ("+values.join(", ")+");\n";
    }
    if (p.driver==DatabaseKind::ClickHouse) {
        for (const auto& field:definition.columns) {
            const auto name=quoteIdentifier(field.name,p.driver);
            all<<name;
            if (clickHouseStoredField(field)) {
                writable<<name;
                if (!field.primaryKey && field.protectedReason.isEmpty()) editable<<name;
            }
        }
        if (kind==StatementTemplate::Select)
            return "SELECT " + all.join(", ") + " FROM " + table + " LIMIT 100;\n";
        const QString instructions="-- 请填写实际值和业务条件。ClickHouse 排序键不保证行唯一。\n";
        if (kind==StatementTemplate::Delete)
            return instructions+"ALTER TABLE "+table+" DELETE WHERE 0;\n";
        if (kind==StatementTemplate::Update) {
            if (editable.isEmpty()) throw std::runtime_error("没有可编辑的普通非键字段。");
            QStringList assignments;
            for (const auto& field:editable) assignments << field+" = "+field;
            return instructions+"ALTER TABLE "+table+" UPDATE "+assignments.join(", ")+" WHERE 0;\n";
        }
        if (writable.isEmpty()) throw std::runtime_error("没有可写入字段。");
        QStringList values;
        for (qsizetype i=0;i<writable.size();++i) values<<"NULL";
        return instructions+"INSERT INTO "+table+" ("+writable.join(", ")+") SELECT "+values.join(", ")+";\n";
    }
    if (p.driver==DatabaseKind::ManticoreSearch) {
        if (kind==StatementTemplate::Select) return "SELECT * FROM "+table+" LIMIT 100;\n";
        if (kind==StatementTemplate::Delete) return "DELETE FROM "+table+" WHERE `id` = <document_id>;\n";
        for (const auto& column : definition.columns) if (column.name!="id") writable<<manticoreName(column.name,true);
        if (writable.isEmpty()) throw std::runtime_error("当前搜索表没有可填写的文档字段。");
        QStringList fields=writable,values;
        const bool update=kind==StatementTemplate::Update;
        if (update) fields.prepend("`id`");
        for (const auto& field : fields) values<<"<"+field.mid(1,field.size()-2)+">";
        return QString(update ? "REPLACE INTO " : "INSERT INTO ")+table+" ("+fields.join(", ")+
            ") VALUES ("+values.join(", ")+");\n";
    }
    for(const auto& column:definition.columns){auto name=quoteIdentifier(column.name,p.driver);all<<name;if(column.protectedReason.isEmpty() && column.generatedExpression.isEmpty() && !column.autoIncrement){writable<<name;if(!column.primaryKey)editable<<name;}}
    if(kind==StatementTemplate::Select)return "SELECT\n    "+all.join(",\n    ")+"\nFROM "+table+";\n";
    const QString prefix="-- 按需填写值并核对条件后，再手动执行。\n";
    if(kind==StatementTemplate::Insert){
        if(writable.isEmpty()){
            if (p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql) {
                for (const auto& column:definition.columns)
                    if (column.generatedExpression.isEmpty() && column.protectedReason.isEmpty())
                        return prefix+"INSERT INTO "+table+" ("+quoteIdentifier(column.name,p.driver)+") VALUES (DEFAULT);\n";
                throw std::runtime_error("没有可用于写入默认值的字段。");
            }
            if(usesOracleSql(p.driver))throw std::runtime_error("Oracle 表没有普通可写字段，请按实际默认值编写插入语句");
            return prefix+"INSERT INTO "+table+(navidog::isMySqlFamily(p.driver)?" () VALUES ();\n":" DEFAULT VALUES;\n");
        }
        QStringList values;for(int i=0;i<writable.size();++i)values<<"NULL";
        return prefix+"INSERT INTO "+table+" (\n    "+writable.join(",\n    ")+"\n) VALUES (\n    "+values.join(",\n    ")+"\n);\n";
    }
    QStringList predicates;for(auto index:primaryKeyColumns(definition))predicates<<quoteIdentifier(definition.columns[index].name,p.driver)+" = NULL";
    auto where=predicates.isEmpty()?QString("1 = 0"):predicates.join("\n  AND ");
    if(kind==StatementTemplate::Delete)return prefix+"DELETE FROM "+table+"\nWHERE "+where+";\n";
    if(editable.isEmpty())throw std::runtime_error("没有可生成 UPDATE 的普通非主键字段");
    QStringList assignments;for(auto name:editable)assignments<<name+" = NULL";
    return prefix+"UPDATE "+table+"\nSET "+assignments.join(",\n    ")+"\nWHERE "+where+";\n";
}
}
