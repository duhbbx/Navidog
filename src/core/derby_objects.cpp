#include "derby_objects.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/source_design.hpp"
#include <QSaveFile>
#include "jdbc_catalog.hpp"
#include "table_design_internal.hpp"
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
namespace {
using design::fail;
constexpr auto kind=DatabaseKind::Derby;

QueryResult checked(QueryResult result, const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) fail("Derby 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Derby 目录返回不完整。");
    return result;
}

QString keyRule(int rule) {
    switch (rule) {
    case 0: return "CASCADE";
    case 1: return "RESTRICT";
    case 2: return "SET NULL";
    case 3: return "NO ACTION";
    default: fail("Derby 返回未知外键动作。");
    }
}

void setConstraintState(TableObject& object, const QString& state) {
    object.enabled=QStringList{"E","e","i"}.contains(state);
    object.deferrable=QStringList{"e","i","d","j"}.contains(state);
    object.initiallyDeferred=state=="e" || state=="d";
    if (!object.enabled) object.protectedReason="请用原生 SQL 维护未执行约束。";
}

}

QString derbyTableId(Database& db, const CatalogNode& table, const Cancellation& cancel) {
    if (table.kind!="table" || table.schema.isEmpty() || table.object.isEmpty() || isSystemCatalogNode(kind,table)) return {};
    const auto result=checked(db.executeBound("SELECT t.TABLEID FROM SYS.SYSTABLES t "
        "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID WHERE s.SCHEMANAME=? AND t.TABLENAME=? AND t.TABLETYPE='T'",
        {table.schema,table.object},{2,16384,2048},cancel),cancel);
    if (result.rows.size()!=1) return {};
    const auto id=result.rows.front().value(0).toString().trimmed();
    return QUuid(id).isNull() ? QString{} : id;
}

QStringList derbyColumnOrdinals(const QString& descriptor, const QVector<TableColumn>& columns, bool withDirection) {
    if (descriptor.trimmed().isEmpty() || descriptor=="NULL") return {};
    static const QRegularExpression pattern(R"(\A[^()]*(?:\(([0-9A-Z, ]+)\))\s*\z)");
    static const QRegularExpression field(R"(\A([1-9][0-9]*)(?:\s+(DESC))?\z)");
    const auto match=pattern.match(descriptor.trimmed());
    if (!match.hasMatch()) fail("Derby 返回无法识别的字段序号。");
    QStringList names;
    QSet<int> used;
    for (const auto& item:match.captured(1).split(',')) {
        const auto occurrence=field.match(item.trimmed());
        bool ok=false;
        const auto pos=occurrence.captured(1).toInt(&ok);
        if (!occurrence.hasMatch() || !ok || pos<1 || pos>columns.size() || used.contains(pos))
            fail("Derby 目录包含无效字段序号。");
        used.insert(pos);
        names<< (withDirection ? quoteIdentifier(columns[pos-1].name,kind)+
            (occurrence.captured(2).isEmpty()?"":" DESC") : columns[pos-1].name);
    }
    return names;
}

void readDerbyTableDetails(Database& db, const ConnectionProfile& profile, TableDefinition& table, const Cancellation& cancel) {
    const auto id=derbyTableId(db,table.node,cancel);
    if (id.isEmpty() || (!table.node.key.isEmpty() && id!=table.node.key))
        fail("Derby 基表身份已变化，请刷新后重试。");
    table.node.key=id;
    const auto read=[&](QString sql) {
        return checked(db.executeBound(std::move(sql),{id},{10000,16*1024*1024,1048576},cancel),cancel);
    };
    const bool supportsCycle=QVersionNumber::fromString(db.serverVersion())>=QVersionNumber(10,11);
    const auto generated=read(QString("SELECT COLUMNNAME,COLUMNDEFAULT,AUTOINCREMENTSTART,AUTOINCREMENTINC,COLUMNDATATYPE")+
        (supportsCycle?",AUTOINCREMENTCYCLE":"")+" FROM SYS.SYSCOLUMNS WHERE REFERENCEID=? ORDER BY COLUMNNUMBER");
    QStringList ddlFields;
    static const QRegularExpression generation(R"(\AGENERATED\s+ALWAYS\s+AS\s*\((.*)\)\s*\z)",
        QRegularExpression::DotMatchesEverythingOption|QRegularExpression::CaseInsensitiveOption);
    for (const auto& row:generated.rows) {
        auto field=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& item) {
            return item.name==row.value(0).toString();
        });
        if (field==table.columns.end()) fail("Derby 字段目录在读取期间发生变化。");
        const auto nativeType=row.value(4).toString().trimmed();
        if (nativeType.isEmpty()) fail("Derby 未完整返回原生字段类型。");
        QString ddl=quoteIdentifier(field->name,kind)+" "+nativeType;
        const auto expression=row.value(1).toString();
        const auto match=generation.match(expression);
        if (field->autoIncrement) {
            field->generation=row.value(1).isNull()?"ALWAYS":"BY DEFAULT";
            field->defaultExpression.clear();
            bool startOk=false, incrementOk=false;
            const auto start=row.value(2).toLongLong(&startOk), increment=row.value(3).toLongLong(&incrementOk);
            if (!startOk || !incrementOk || increment==0) fail("Derby 标识字段选项不完整。");
            ddl+=" GENERATED "+field->generation+" AS IDENTITY (START WITH "+QString::number(start)+
                ", INCREMENT BY "+QString::number(increment)+(row.value(5).toBool()?", CYCLE":"")+")";
        } else if (match.hasMatch()) {
            ddl+=" "+expression;
            field->generatedExpression=match.captured(1);
            field->defaultExpression.clear();
            field->protectedReason="已有生成字段请通过原生 SQL 修改。";
        } else if (!expression.isEmpty()) {
            ddl+=" DEFAULT "+expression;
        }
        ddlFields<<ddl;
    }
    if (ddlFields.size()!=table.columns.size()) fail("Derby 字段目录数量发生变化。");

    const auto constraints=read("SELECT c.CONSTRAINTNAME,c.TYPE,c.STATE,x.CHECKDEFINITION,g.DESCRIPTOR "
        "FROM SYS.SYSCONSTRAINTS c "
        "LEFT JOIN SYS.SYSCHECKS x ON x.CONSTRAINTID=c.CONSTRAINTID "
        "LEFT JOIN SYS.SYSKEYS k ON k.CONSTRAINTID=c.CONSTRAINTID "
        "LEFT JOIN SYS.SYSCONGLOMERATES g ON g.CONGLOMERATEID=k.CONGLOMERATEID "
        "WHERE c.TABLEID=? ORDER BY c.CONSTRAINTNAME");
    QMap<QString,QString> states;
    for (const auto& row:constraints.rows) {
        const auto name=row.value(0).toString();
        const auto type=row.value(1).toString();
        states.insert(name,row.value(2).toString());
        if (type=="P") {
            table.primaryKeyName=name;
            table.node.tableProperties["derbyPkState"]=row.value(2);
        }
        if (type!="C" && type!="U") continue;
        TableObject object;
        object.name=object.originalName=name;
        setConstraintState(object,row.value(2).toString());
        if (type=="C") {
            object.kind=TableObjectKind::Check;
            object.expression=row.value(3).toString();
        } else {
            object.kind=TableObjectKind::Index;
            object.unique=object.constraint=true;
            object.columns=derbyColumnOrdinals(row.value(4).toString(),table.columns);
            object.expression=formatIdentifierList(object.columns,kind);
        }
        if (object.expression.trimmed().isEmpty()) fail("Derby 未完整返回约束定义。");
        table.objects<<object;
    }

    const auto imported=checked(db.jdbcMetadata(JdbcMetadata::ImportedKeys,table.node.schema,table.node.object,
        {10000,16*1024*1024,1048576},cancel),cancel);
    auto value=[&](const auto& row,const QString& name) {
        const int index=imported.columns.indexOf(name);
        if (index<0) fail("Derby 外键元数据缺少必要字段。");
        return row.value(index);
    };
    QMap<QString,TableObject> foreignKeys;
    QMap<QString,QMap<int,QPair<QString,QString>>> foreignFields;
    for (const auto& row:imported.rows) {
        if (value(row,"FKTABLE_SCHEM")!=table.node.schema || value(row,"FKTABLE_NAME")!=table.node.object) continue;
        const auto name=value(row,"FK_NAME").toString();
        if (name.isEmpty() || !states.contains(name)) fail("Derby 外键目录发生变化。");
        auto& object=foreignKeys[name];
        object.kind=TableObjectKind::ForeignKey;
        object.name=object.originalName=name;
        object.referenceSchema=value(row,"PKTABLE_SCHEM").toString();
        object.referenceTable=value(row,"PKTABLE_NAME").toString();
        object.onUpdate=keyRule(value(row,"UPDATE_RULE").toInt());
        object.onDelete=keyRule(value(row,"DELETE_RULE").toInt());
        setConstraintState(object,states.value(name));
        const int ordinal=value(row,"KEY_SEQ").toInt();
        if (!ordinal || foreignFields[name].contains(ordinal) || object.referenceSchema.isEmpty() ||
            object.referenceTable.isEmpty()) fail("Derby 返回不完整的复合外键。");
        foreignFields[name].insert(ordinal,{value(row,"FKCOLUMN_NAME").toString(),value(row,"PKCOLUMN_NAME").toString()});
    }
    for (auto it=foreignKeys.begin();it!=foreignKeys.end();++it) {
        const auto pair=foreignFields.value(it.key());
        for (auto field=pair.cbegin();field!=pair.cend();++field) {
            if (field.key()!=it->columns.size()+1 || field->first.isEmpty() || field->second.isEmpty())
                fail("Derby 外键字段顺序不完整。");
            it->columns<<field->first;
            it->referenceColumns<<field->second;
        }
        table.objects<<it.value();
    }

    const auto indexes=read("SELECT CONGLOMERATENAME,DESCRIPTOR FROM SYS.SYSCONGLOMERATES "
        "WHERE TABLEID=? AND ISINDEX=TRUE AND ISCONSTRAINT=FALSE ORDER BY CONGLOMERATENAME");
    for (const auto& row:indexes.rows) {
        TableObject object;
        object.kind=TableObjectKind::Index;
        object.name=object.originalName=row.value(0).toString();
        const auto descriptor=row.value(1).toString();
        object.unique=descriptor.startsWith("UNIQUE ");
        object.expression=derbyColumnOrdinals(descriptor,table.columns,true).join(", ");
        if (object.name.isEmpty() || object.expression.isEmpty()) fail("Derby 未完整返回索引定义。");
        table.objects<<object;
    }
    const auto primary=primaryKeyColumns(table);
    if (!primary.isEmpty()) {
        if (table.primaryKeyName.isEmpty()) fail("Derby 主键缺少约束名。");
        QStringList fields;
        for (const auto key:primary) fields<<quoteIdentifier(table.columns[key].name,kind);
        auto clause="CONSTRAINT "+quoteIdentifier(table.primaryKeyName,kind)+" PRIMARY KEY ("+fields.join(", ")+")";
        const auto state=table.node.tableProperties.value("derbyPkState").toString();
        if (state=="e" || state=="i")
            clause+=state=="e" ? " DEFERRABLE INITIALLY DEFERRED" : " DEFERRABLE INITIALLY IMMEDIATE";
        if (!QStringList{"E","e","i"}.contains(state))
            table.node.tableProperties["derbyIncompleteDefinition"]=true;
        ddlFields<<clause;
    }
    table.rawSql="CREATE TABLE "+tableQualifiedName(profile,table.node)+" (\n  "+ddlFields.join(",\n  ")+"\n)";
}

QStringList derbyViewGrants(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                             const Cancellation& cancel) {
    if (QUuid(node.key).isNull()) fail("Derby 视图缺少有效目录身份。");
    const auto read=[&](const QString& sql) {
        return checked(db.executeBound(sql,{node.key},{5000,8*1024*1024,65536},cancel),cancel);
    };
    const auto me=checked(db.execute("VALUES CURRENT_USER",{2,8192,1024},cancel),cancel).rows.value(0).value(0).toString();
    const auto table=tableQualifiedName(profile,node);
    const auto grantee=[](const QString& name) {
        if (name.isEmpty()) fail("Derby 授权主体为空。");
        return name=="PUBLIC"?QString("PUBLIC"):quoteIdentifier(name,kind);
    };
    QStringList grants;
    const auto whole=read("SELECT GRANTOR,GRANTEE,SELECTPRIV,DELETEPRIV,INSERTPRIV,UPDATEPRIV,REFERENCESPRIV,TRIGGERPRIV "
        "FROM SYS.SYSTABLEPERMS WHERE TABLEID=? ORDER BY GRANTEE,GRANTOR");
    for (const auto& row:whole.rows) {
        if (me.isEmpty() || row.value(0)!=me || row.value(2)!="y" ||
            std::any_of(row.cbegin()+3,row.cend(),[](const auto& value) { return value.toString().compare("N",Qt::CaseInsensitive)!=0; }))
            fail("请以原授权账号编辑 Derby 视图，保留现有权限。");
        grants<<"GRANT SELECT ON TABLE "+table+" TO "+grantee(row.value(1).toString());
    }
    const auto columns=read("SELECT GRANTOR,GRANTEE,TYPE,COLUMNS FROM SYS.SYSCOLPERMS WHERE TABLEID=? ORDER BY GRANTEE,GRANTOR,TYPE");
    if (columns.rows.isEmpty()) return grants;
    const auto fields=read("SELECT COLUMNNUMBER,COLUMNNAME FROM SYS.SYSCOLUMNS WHERE REFERENCEID=? ORDER BY COLUMNNUMBER");
    QMap<int,QString> names;
    for (const auto& row:fields.rows) names.insert(row.value(0).toInt()-1,row.value(1).toString());
    static const QRegularExpression bitmap(R"(\A\{\s*([0-9]+(?:\s*,\s*[0-9]+)*)\s*\}\z)");
    for (const auto& row:columns.rows) {
        const auto fields=bitmap.match(row.value(3).toString().trimmed());
        if (me.isEmpty() || row.value(0)!=me || row.value(2)!="s" || !fields.hasMatch())
            fail("无法原样恢复 Derby 视图的列级授权。");
        QStringList selected;
        for (const auto& ordinal:fields.captured(1).split(',')) {
            bool valid=false;
            const int index=ordinal.trimmed().toInt(&valid);
            if (!valid || names.value(index).isEmpty()) fail("Derby 视图授权引用未知字段。");
            selected<<quoteIdentifier(names.value(index),kind);
        }
        grants<<"GRANT SELECT ("+selected.join(", ")+") ON TABLE "+table+" TO "+grantee(row.value(1).toString());
    }
    return grants;
}

QStringList derbyTableStructure(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                                const Cancellation& cancel, QStringList* delayedForeignKeys) {
    auto definition=readTableDefinition(db,profile,node,cancel,true);
    if (definition.rawSql.isEmpty() || definition.node.tableProperties.value("derbyIncompleteDefinition").toBool())
        fail("Derby 未完整返回可重放的表定义。");
    const TableDefinition empty;
    if (delayedForeignKeys) {
        auto foreign=definition;
        foreign.objects.erase(std::remove_if(foreign.objects.begin(), foreign.objects.end(),
            [](const auto& object) { return object.kind!=TableObjectKind::ForeignKey; }), foreign.objects.end());
        definition.objects.erase(std::remove_if(definition.objects.begin(), definition.objects.end(),
            [](const auto& object) { return object.kind==TableObjectKind::ForeignKey; }), definition.objects.end());
        *delayedForeignKeys<<tableObjectCreates(profile,empty,foreign);
    }
    return QStringList{definition.rawSql}+tableObjectCreates(profile,empty,definition);
}

QString exportDerbySchema(const ConnectionProfile& profile,const CatalogNode& node,
                          const QString& path,const TaskContext& task) {
    try {
        if (profile.driver!=kind || profile.http.enabled || node.kind!="schema" ||
            node.schema.isEmpty() || path.isEmpty() || isSystemCatalogNode(kind,node))
            fail("请选择 Derby 用户 Schema。");
        auto scoped=profile;
        scoped.advanced.initialSql.clear();
        const auto db=connectDatabase(scoped);
        const auto& cancel=task.cancel;
        checked(db->execute("SET ISOLATION SERIALIZABLE",{},cancel),cancel);
        checked(db->transaction(TransactionAction::Begin,cancel),cancel);
        const auto metadata=[&](const QString& sql) {
            return checked(db->executeBound(sql,{node.schema},{10000,16*1024*1024,1048576},cancel),cancel);
        };
        const auto owner=metadata("SELECT AUTHORIZATIONID FROM SYS.SYSSCHEMAS WHERE SCHEMANAME=?");
        const auto name=owner.rows.value(0).value(0).toString();
        if (owner.rows.size()!=1 || name.isEmpty()) fail("未能确认 Derby Schema 所有者。");
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto write=[&](const QByteArray& bytes) {
            if (cancel->load()) fail("Derby 导出已停止。");
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        qint64 completed=0;
        const auto add=[&](QString sql) {
            sql=sql.trimmed();
            if (sql.isEmpty()) fail("Derby 返回空对象定义。");
            if (!sql.endsWith(';')) sql+=';';
            write((sql+"\n\n").toUtf8());
            if (task.report) task.report({++completed,0,TaskUnit::Items,"正在导出 Derby Schema"});
        };
        const auto folder=[&](const QString& objectKind) {
            auto scope=node;
            scope.kind=objectKind;
            scope.object.clear();
            const auto found=loadCatalog(*db,scoped,scope,cancel);
            if (found.cancelled || found.truncated || !found.error.isEmpty())
                fail("Derby 对象目录未完整返回："+objectKind+" "+found.error);
            return found.nodes;
        };

        write("-- Derby schema structure. Prepare external schemas, user-defined types and Java classes before replay.\n"
              "-- Data and permissions are exported separately.\n\n");
        if (node.schema!="APP")
            add("CREATE SCHEMA "+quoteIdentifier(node.schema,kind)+" AUTHORIZATION "+quoteIdentifier(name,kind));
        add("SET SCHEMA "+quoteIdentifier(node.schema,kind));
        for (const auto& group:QStringList{"sequences","functions","procedures"})
            for (const auto& source:folder(group)) add(readSourceDefinition(*db,scoped,source,cancel).sql);
        QStringList foreignKeys;
        for (const auto& table:folder("tables"))
            for (const auto& statement:derbyTableStructure(*db,scoped,table,cancel,&foreignKeys)) add(statement);
        for (const auto& statement:foreignKeys) add(statement);

        QMap<QString,SourceDefinition> views;
        for (const auto& source:folder("views")) {
            auto view=readSourceDefinition(*db,scoped,source,cancel);
            views.insert(view.node.key,std::move(view));
        }
        QMap<QString,QSet<QString>> requirements;
        const auto dependencies=metadata(
            "SELECT d.DEPENDENTID,d.PROVIDERID FROM SYS.SYSDEPENDS d JOIN SYS.SYSTABLES t ON t.TABLEID=d.DEPENDENTID "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID WHERE s.SCHEMANAME=? AND t.TABLETYPE='V'");
        for (const auto& row:dependencies.rows) {
            const auto source=row.value(0).toString().trimmed(), target=row.value(1).toString().trimmed();
            if (views.contains(source) && views.contains(target)) requirements[source].insert(target);
        }
        QString current=node.schema;
        const auto compileIn=[&](const QString& schema) {
            if (schema.isEmpty()) fail("Derby 缺少对象原编译 Schema。");
            if (schema!=current) {
                add("SET SCHEMA "+quoteIdentifier(schema,kind));
                current=schema;
            }
        };
        while (!views.isEmpty()) {
            auto next=std::find_if(views.begin(),views.end(),[&](const auto& view) {
                return requirements.value(view.node.key).isEmpty();
            });
            if (next==views.end()) fail("无法解析 Derby 视图依赖顺序。");
            const auto view=next.value();
            compileIn(view.creationContext.value("derbyCompileSchema").toString());
            add(view.sql);
            views.erase(next);
            for (auto& providers:requirements) providers.remove(view.node.key);
        }
        // Trigger order is significant within an event and firing phase.
        const auto triggers=metadata("SELECT tr.TRIGGERNAME,t.TABLENAME,tr.TRIGGERID,ts.SCHEMANAME,tr.STATE "
            "FROM SYS.SYSTRIGGERS tr JOIN SYS.SYSTABLES t ON t.TABLEID=tr.TABLEID "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=tr.SCHEMAID JOIN SYS.SYSSCHEMAS ts ON ts.SCHEMAID=t.SCHEMAID "
            "WHERE s.SCHEMANAME=? ORDER BY tr.CREATIONTIMESTAMP,tr.TRIGGERNAME");
        for (const auto& row:triggers.rows) {
            auto trigger=node;
            trigger.kind="trigger";
            trigger.name=trigger.object=row.value(0).toString();
            trigger.key=row.value(1).toString();
            trigger.tableProperties["derbyTriggerId"]=row.value(2).toString().trimmed();
            if (row.value(4)!="E") fail("请先处理禁用的 Derby 触发器，再导出可重放脚本。");
            const auto source=readSourceDefinition(*db,scoped,trigger,cancel);
            compileIn(source.creationContext.value("derbyCompileSchema").toString());
            add(source.sql);
        }
        checked(db->transaction(TransactionAction::Rollback,cancel),cancel);
        if (cancel->load() || !output.commit()) fail(cancel->load()?QString("Derby 导出已停止。"):output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
