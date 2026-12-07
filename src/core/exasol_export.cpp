#include "quesail/analytical_jdbc.hpp"
#include "exasol_routines.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"

#include <QSaveFile>

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::Exasol;
using design::fail;

QString q(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QueryResult read(Database& db,const QString& sql,const TaskContext& task,const QVector<QVariant>& values={}) {
    const auto result=db.executeDefinition(sql,{10000,32*1024*1024,8*1024*1024},task.cancel,values);
    if (task.cancel->load() || result.cancelled) fail("Exasol 导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Exasol 结构或目录超出完整读取上限。");
    return result;
}

void write(QIODevice& file,QString statement,bool script=false) {
    statement=statement.trimmed();
    if (statement.isEmpty()) fail("没有读取到完整的 Exasol 定义。");
    if (script) {
        if (!statement.endsWith("\n/")) statement+="\n/";
    } else if (!statement.endsWith(';')) statement+=';';
    const auto bytes=statement.toUtf8()+"\n\n";
    if (file.write(bytes)!=bytes.size()) fail(file.errorString());
}

struct Field {
    QString name,type,defaultSql,comment;
    bool nullable=true,identity=false,distributed=false;
    int partition=0;
};

struct Constraint {
    QString kind,name,referenceSchema,referenceTable;
    QStringList columns,referenceColumns;
    bool enabled=true;
};

struct Table {
    QString comment;
    QVector<Field> fields;
    QMap<QString,Constraint> constraints;
};

struct Definition {
    QString scope,sql,comment;
    QSet<QString> dependencies;
    bool script=false;
};

QString key(const QString& type,const QString& name) { return type+":"+name; }

void emitTables(QIODevice& output,const QString& schema,const QMap<QString,Table>& tables,const TaskContext& task) {
    QStringList deferred;
    for (auto it=tables.cbegin();it!=tables.cend();++it) {
        if (task.cancel->load()) fail("Exasol 导出已停止。");
        const auto target=q(schema)+"."+q(it.key());
        QStringList fields,distribution,comments;
        QMap<int,QString> partition;
        if (it->fields.isEmpty()) fail("Exasol 表未返回字段："+it.key());
        for (const auto& column:it->fields) {
            design::expression(column.type,kind);
            const auto name=q(column.name);
            auto field=name+" "+column.type;
            if (column.identity) field+=" IDENTITY";
            if (!column.defaultSql.isEmpty()) {
                design::expression(column.defaultSql,kind);
                field+=" DEFAULT "+column.defaultSql;
            }
            if (!column.nullable) field+=" NOT NULL";
            if (!column.comment.isEmpty()) comments<<"COMMENT ON COLUMN "+target+"."+name+" IS "+design::lit(column.comment,kind);
            if (column.distributed) distribution<<name;
            if (column.partition>0) partition[column.partition]=name;
            fields<<field;
        }
        for (const auto& constraint:it->constraints) {
            if (constraint.columns.isEmpty()) fail("Exasol 约束字段未完整读取："+constraint.name);
            const auto prefix=constraint.name.isEmpty()?QString{}:"CONSTRAINT "+q(constraint.name)+" ";
            const auto columns=" ("+formatIdentifierList(constraint.columns,kind)+")";
            const QString enabled=constraint.enabled?" ENABLE":" DISABLE";
            if (constraint.kind=="PRIMARY KEY") fields<<prefix+"PRIMARY KEY"+columns+enabled;
            else {
                if (constraint.referenceColumns.size()!=constraint.columns.size())
                    fail("Exasol 外键引用字段未完整读取："+constraint.name);
                deferred<<"ALTER TABLE "+target+" ADD "+prefix+"FOREIGN KEY"+columns+" REFERENCES "+
                    q(constraint.referenceSchema)+"."+q(constraint.referenceTable)+" ("+
                    formatIdentifierList(constraint.referenceColumns,kind)+")"+enabled;
            }
        }
        if (!distribution.isEmpty()) fields<<"DISTRIBUTE BY "+distribution.join(", ");
        if (!partition.isEmpty()) fields<<"PARTITION BY "+QStringList(partition.values()).join(", ");
        write(output,"CREATE TABLE "+target+" (\n    "+fields.join(",\n    ")+"\n)");
        if (!it->comment.isEmpty()) write(output,"COMMENT ON TABLE "+target+" IS "+design::lit(it->comment,kind));
        for (const auto& comment:comments) write(output,comment);
    }
    for (const auto& ddl:deferred) write(output,ddl);
}

void supplementFunctionDependencies(const QString& schema,QMap<QString,Definition>& objects) {
    for (auto it=objects.begin();it!=objects.end();++it) {
        if (!it.key().startsWith("FUNCTION:")) continue;
        const auto tokens=design::tokens(it->sql,kind);
        for (qsizetype pos=0;pos+1<tokens.size();++pos) {
            const auto& token=tokens[pos];
            if (token.kind!=sql::TokenKind::Word && token.kind!=sql::TokenKind::Identifier) continue;
            const auto name=token.kind==sql::TokenKind::Word?token.text.toUpper():design::unquote(token.text);
            bool sameScope=true;
            if (pos>=2 && tokens[pos-1].text==".") {
                const auto& qualifier=tokens[pos-2];
                const auto namedSchema=qualifier.kind==sql::TokenKind::Word?qualifier.text.toUpper():design::unquote(qualifier.text);
                sameScope=namedSchema==schema;
            }
            if (!sameScope) continue;
            if (tokens[pos+1].text=="(") {
                for (const auto& type:{QString("FUNCTION"),QString("SCRIPT")}) {
                    const auto dependency=key(type,name);
                    if (dependency!=it.key() && objects.contains(dependency))
                        it->dependencies.insert(dependency);
                }
            }
            if (pos>0 && (tokens[pos-1].text.compare("FROM",Qt::CaseInsensitive)==0 ||
                          tokens[pos-1].text.compare("JOIN",Qt::CaseInsensitive)==0)) {
                const auto dependency=key("VIEW",name);
                if (objects.contains(dependency)) it->dependencies.insert(dependency);
            }
        }
    }
}

void emitDefinitions(QIODevice& output,const QString& schema,const QMap<QString,Definition>& objects,const TaskContext& task) {
    QSet<QString> pending,done;
    auto currentSchema=schema;
    const auto emitObject=[&](const auto& self,const QString& id)->void {
        if (task.cancel->load()) fail("Exasol 导出已停止。");
        if (done.contains(id)) return;
        if (pending.contains(id)) fail("Exasol 结构中存在无法排序的依赖："+id);
        pending.insert(id);
        const auto& definition=objects.constFind(id).value();
        auto dependencies=definition.dependencies.values();
        dependencies.sort();
        for (const auto& dependency:dependencies) self(self,dependency);
        const auto scope=definition.scope.isEmpty()?schema:definition.scope;
        if (scope!=currentSchema) {
            write(output,"OPEN SCHEMA "+q(scope));
            currentSchema=scope;
        }
        write(output,definition.sql,definition.script);
        if (!definition.comment.isEmpty()) {
            const auto separator=id.indexOf(':');
            write(output,"COMMENT ON "+id.left(separator)+" "+q(schema)+"."+q(id.mid(separator+1))+
                " IS "+design::lit(definition.comment,kind));
        }
        pending.remove(id);
        done.insert(id);
    };
    for (auto it=objects.cbegin();it!=objects.cend();++it) emitObject(emitObject,it.key());
    if (currentSchema!=schema) write(output,"OPEN SCHEMA "+q(schema));
}
}

void writeExasolStructure(Database& db,const ConnectionProfile& profile,const CatalogNode& node,QIODevice& file,const TaskContext& task) {
    if (profile.driver!=kind || node.kind!="schema" || isSystemCatalogNode(kind,node))
        fail("请选择 Exasol 本地用户 Schema。");
    const auto& schema=node.schema;
    const auto schemaSql=q(schema);
    const QVector<QVariant> scope{schema};
    const auto schemas=read(db,"SELECT schema_is_virtual,schema_comment FROM EXA_ALL_SCHEMAS WHERE schema_name=?",task,scope);
    if (schemas.rows.size()!=1 || schemas.rows.front().value(0).toBool()) fail("请选择可导出的 Exasol 本地 Schema。");
    write(file,"CREATE SCHEMA "+schemaSql);
    write(file,"OPEN SCHEMA "+schemaSql);
    const auto comment=schemas.rows.front().value(1).toString();
    if (!comment.isEmpty()) write(file,"COMMENT ON SCHEMA "+schemaSql+" IS "+design::lit(comment,kind));

    QMap<QString,Table> tables;
    for (const auto& row:read(db,"SELECT table_name,table_comment FROM EXA_ALL_TABLES "
        "WHERE table_schema=? AND NOT table_is_virtual ORDER BY 1",task,scope).rows)
        tables[row.value(0).toString()].comment=row.value(1).toString();
    for (const auto& row:read(db,"SELECT column_table,column_name,column_type,column_default,column_comment,"
        "column_is_nullable,column_identity,column_is_distribution_key,column_partition_key_ordinal_position "
        "FROM EXA_ALL_COLUMNS WHERE column_schema=? AND column_object_type='TABLE' AND NOT column_is_virtual "
        "ORDER BY column_table,column_ordinal_position",task,scope).rows) {
        const auto table=row.value(0).toString();
        if (!tables.contains(table)) fail("Exasol 表的字段目录发生变化。");
        tables[table].fields<<Field{row.value(1).toString(),row.value(2).toString(),row.value(3).toString(),
            row.value(4).toString(),row.value(5).toBool(),!row.value(6).isNull(),row.value(7).toBool(),row.value(8).toInt()};
    }
    for (const auto& row:read(db,"SELECT c.constraint_table,c.constraint_type,c.constraint_name,c.column_name,"
        "c.referenced_schema,c.referenced_table,c.referenced_column,k.constraint_enabled "
        "FROM EXA_ALL_CONSTRAINT_COLUMNS c JOIN EXA_ALL_CONSTRAINTS k ON c.constraint_schema=k.constraint_schema "
        "AND c.constraint_table=k.constraint_table AND c.constraint_name=k.constraint_name "
        "WHERE c.constraint_schema=? AND c.constraint_type IN ('PRIMARY KEY','FOREIGN KEY') "
        "ORDER BY 1,2,3,c.ordinal_position",task,scope).rows) {
        const auto table=row.value(0).toString();
        if (!tables.contains(table)) fail("Exasol 约束引用了未读取的表。");
        const auto type=row.value(1).toString(), name=row.value(2).toString();
        auto& constraint=tables[table].constraints[key(type,name)];
        constraint.kind=type;
        constraint.name=name;
        constraint.columns<<row.value(3).toString();
        constraint.referenceSchema=row.value(4).toString();
        constraint.referenceTable=row.value(5).toString();
        if (type=="FOREIGN KEY") constraint.referenceColumns<<row.value(6).toString();
        constraint.enabled=row.value(7).toBool();
    }
    emitTables(file,schema,tables,task);

    QMap<QString,Definition> statements;
    auto functions=node;
    functions.kind="functions";
    for (const auto& function:loadExasolRoutines(db,functions,task.cancel).nodes) {
        const auto source=readExasolFunction(db,function,task.cancel);
        auto sql=rewriteExasolFunction(source.sql,function).trimmed();
        statements[key("FUNCTION",function.object)]={schema,sql,source.creationContext.value("comment").toString(),{},sql.endsWith('/')};
    }
    for (const auto& row:read(db,"SELECT view_name,view_text,scope_schema,view_comment "
        "FROM EXA_ALL_VIEWS WHERE view_schema=? ORDER BY 1",task,scope).rows) {
        auto view=node;
        view.kind="view";
        view.name=view.object=row.value(0).toString();
        const auto ddl=rewriteSourceTarget(row.value(1).toString(),profile,view);
        statements[key("VIEW",view.object)]={row.value(2).toString(),ddl,row.value(3).toString(),{},false};
    }
    for (const auto& row:read(db,"SELECT script_name,script_text,script_comment "
        "FROM EXA_ALL_SCRIPTS WHERE script_schema=? ORDER BY 1",task,scope).rows) {
        statements[key("SCRIPT",row.value(0).toString())]={schema,row.value(1).toString(),row.value(2).toString(),{},true};
    }
    for (const auto& row:read(db,"SELECT object_type,object_name,referenced_object_type,referenced_object_name "
        "FROM EXA_ALL_DEPENDENCIES WHERE object_schema=? AND referenced_object_schema=? "
        "ORDER BY 1,2,3,4",task,{schema,schema}).rows) {
        const auto object=key(row.value(0).toString(),row.value(1).toString());
        const auto dependency=key(row.value(2).toString(),row.value(3).toString());
        if (object!=dependency && statements.contains(object) && statements.contains(dependency))
            statements[object].dependencies.insert(dependency);
    }
    supplementFunctionDependencies(schema,statements);
    emitDefinitions(file,schema,statements,task);
}

QString exportExasolStructure(const ConnectionProfile& profile,const CatalogNode& node,const QString& destination,const TaskContext& task) {
    try {
        auto connection=profile;
        connection.advanced.initialSql.clear();
        const auto db=connectDatabase(connection);
        const auto tx=db->transaction(TransactionAction::Begin,task.cancel);
        if (tx.cancelled || task.cancel->load()) fail("Exasol 导出已停止。");
        if (!tx.error.isEmpty()) fail(tx.error);
        QSaveFile file(destination);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        writeExasolStructure(*db,profile,node,file,task);
        const auto end=db->transaction(TransactionAction::Rollback,task.cancel);
        if (end.cancelled || task.cancel->load()) fail("Exasol 导出已停止。");
        if (!end.error.isEmpty()) fail(end.error);
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
