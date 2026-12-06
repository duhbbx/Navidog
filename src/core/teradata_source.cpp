#include "teradata_source.hpp"
#include "jdbc_catalog.hpp"
#include "navidog/database_tools.hpp"
#include "table_design_internal.hpp"

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::Teradata;
using design::fail;

QString identifier(const QString& value) {
    design::name(value);
    if (value.normalized(QString::NormalizationForm_D).toUcs4().size()>128) fail("Teradata 标识符最多 128 个字符。");
    return quoteIdentifier(value,kind);
}

QString qualified(const QString& scope,const QString& object) {
    return identifier(scope)+"."+identifier(object);
}

bool equal(const QString& a,const QString& b) { return a.compare(b,Qt::CaseInsensitive)==0; }

struct SqlHeader {
    QString action, kind, database, name, specific, subjectDatabase, subject;
    int actionStart=0,actionEnd=0,nameStart=0,nameEnd=0;
    QVector<CatalogNode> parameters;
};

SqlHeader header(const QString& statement) {
    if (statement.toUtf8().size()>4*1024*1024 || statement.contains(QChar::Null))
        fail("Teradata 源代码超出限制或包含空字符。");
    auto tokens=design::tokens(statement,kind);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    const auto word=[&](int position) {
        const auto token=tokens.value(position);
        return token.kind==sql::TokenKind::Word?token.text.toUpper():QString{};
    };
    const auto name=[&](int position) {
        const auto token=tokens.value(position);
        if (token.kind!=sql::TokenKind::Word && token.kind!=sql::TokenKind::Identifier)
            fail("Teradata 源代码中的对象或参数名称无效。");
        auto name=design::unquote(token.text);
        identifier(name);
        return name;
    };
    const auto scoped=[&](int& position,QString& scope,QString& object) {
        object=name(position++);
        if (tokens.value(position).text==".") {
            scope=object;
            object=name(++position);
            ++position;
        }
    };
    SqlHeader result;
    result.action=word(0);
    result.kind=word(1).toLower();
    if ((result.action!="CREATE" && result.action!="REPLACE") ||
        (!isRoutineObject(result.kind) && result.kind!="trigger"))
        fail("请输入完整的 Teradata CREATE 或 REPLACE 定义。");
    result.actionStart=tokens.front().begin;
    result.actionEnd=tokens.front().end;
    int i=2;
    result.nameStart=tokens.value(i).begin;
    scoped(i,result.database,result.name);
    result.nameEnd=tokens[i-1].end;
    if (result.kind=="trigger") {
        while (i<tokens.size() && word(i)!="ON") ++i;
        if (i==tokens.size()) fail("触发器需要 ON 目标表。");
        ++i;
        scoped(i,result.subjectDatabase,result.subject);
        return result;
    }
    if (tokens.value(i++).text!="(") fail("Teradata 例程定义缺少参数列表。");
    while (i<tokens.size() && tokens[i].text!=")") {
        CatalogNode parameter;
        parameter.kind="parameter";
        if (word(i)=="IN" || word(i)=="OUT" || word(i)=="INOUT") parameter.detail=word(i++)+" ";
        else parameter.detail="IN ";
        parameter.name=name(i++);
        const auto first=i;
        int depth=0;
        for (;i<tokens.size();++i) {
            const auto token=tokens[i].text;
            if (!depth && (token=="," || token==")")) break;
            if (token=="(") ++depth;
            if (token==")") --depth;
            if (token==";") fail("Teradata 例程参数类型无效。");
        }
        if (depth || i==first || i==tokens.size()) fail("Teradata 例程参数类型不完整。");
        parameter.detail+=design::slice(statement,tokens[first].begin,tokens[i-1].end).simplified();
        result.parameters<<parameter;
        if (tokens[i].text==",") {
            ++i;
            if (tokens.value(i).text==")") fail("Teradata 例程参数列表不完整。");
        }
    }
    if (tokens.value(i++).text!=")") fail("Teradata 例程参数括号未闭合。");
    if (result.kind=="function") {
        bool sql=false;
        for (;i<tokens.size();++i) {
            if (word(i)=="RETURN") break;
            if (word(i)=="LANGUAGE" && word(i+1)=="SQL") sql=true;
            if (word(i)=="SPECIFIC") {
                QString scope;
                ++i;
                scoped(i,scope,result.specific);
                if (!scope.isEmpty() && !result.database.isEmpty() && !equal(scope,result.database))
                    fail("SPECIFIC FUNCTION 名称必须属于同一数据库。");
                if (!scope.isEmpty()) result.database=scope;
                --i;
            }
        }
        if (!sql || word(i)!="RETURN") fail("此编辑器仅保存 Teradata SQL 标量函数。");
        if (result.specific.isEmpty()) result.specific=result.name;
    }
    return result;
}

QueryResult read(Database& db,const QString& sql,const QVector<QVariant>& arguments,const Cancellation& cancel) {
    constexpr QueryLimits limits{10000,16*1024*1024,4*1024*1024};
    const auto result=db.executeDefinition(sql,limits,cancel,arguments);
    if (result.cancelled || cancel->load()) fail("Teradata 操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Teradata 源代码或目录读取不完整。");
    return result;
}

QString sourceIdentity(const CatalogNode& node) {
    return node.kind=="function" ?
        "SPECIFIC FUNCTION "+qualified(node.database,node.key) :
        node.kind.toUpper()+" "+qualified(node.database,node.object);
}

void validate(const SqlHeader& parsed,const CatalogNode& node) {
    if (parsed.kind!=node.kind || !equal(parsed.name,node.object) ||
        (!parsed.database.isEmpty() && !equal(parsed.database,node.database)) || isSystemCatalogNode(kind,node))
        fail("定义必须匹配当前 Teradata 对象名称、类型和数据库。");
}

QStringList signature(const QVector<CatalogNode>& parameters) {
    QStringList result;
    for (const auto& parameter:parameters) result<<parameter.detail.toUpper();
    return result;
}
}

CatalogResult loadTeradataSources(Database& db,const CatalogNode& folder,const Cancellation& cancel) {
    CatalogResult result;
    if (folder.tableProperties.value("teradataRoutineMetadataOnly").toBool() ||
        (folder.database.isEmpty() && !folder.schema.isEmpty())) {
        ConnectionProfile profile;
        profile.driver=kind;
        auto parent=folder;
        parent.schema=folder.schema.isEmpty()?folder.database:folder.schema;
        result=loadJdbcCatalog(db,profile,parent,cancel);
        for (auto& node:result.nodes) {
            if (isRoutineObject(node.kind) || node.kind=="parameters")
                node.tableProperties["teradataRoutineMetadataOnly"]=true;
        }
        return result;
    }
    if (folder.database.isEmpty() || isSystemCatalogNode(kind,folder)) return result;
    if (isRoutineObject(folder.kind)) {
        auto parameters=folder;
        parameters.tableProperties["routineKind"]=folder.kind;
        parameters.kind="parameters";
        parameters.name="参数";
        result.nodes<<parameters;
        return result;
    }
    if (folder.kind=="parameters") {
        auto routine=folder;
        routine.kind=folder.tableProperties.value("routineKind").toString();
        result.nodes=readTeradataSource(db,routine,cancel).parameters;
        return result;
    }
    if (folder.kind=="functions") {
        const auto rows=read(db,"SELECT FunctionName,SpecificName,NumParameters,ExternalName,FunctionType FROM DBC.FunctionsVX "
            "WHERE DatabaseName=? ORDER BY 1,2",
            {folder.database},cancel);
        for (const auto& row:rows.rows) {
            auto node=folder;
            node.kind="function";
            node.name=node.object=row.value(0).toString();
            node.key=row.value(1).toString();
            node.detail=node.key;
            node.tableProperties["teradataParameterCount"]=row.value(2).toInt();
            node.tableProperties["teradataRoutineMetadataOnly"]=row.value(3).toString().trimmed()!="SQLUDF" ||
                row.value(4).toString()!="F";
            node.expandable=true;
            result.nodes<<node;
        }
    } else if (folder.kind=="procedures") {
        const auto rows=read(db,"SELECT TableName,CreateTimeStamp FROM DBC.TablesVX "
            "WHERE DatabaseName=? AND TableKind='P' ORDER BY 1",{folder.database},cancel);
        for (const auto& row:rows.rows) {
            auto node=folder;
            node.kind="procedure";
            node.name=node.object=row.value(0).toString();
            node.key=row.value(1).toString();
            node.expandable=true;
            result.nodes<<node;
        }
    } else if (folder.kind=="triggers") {
        auto query=QString("SELECT DatabaseName,TriggerName,SubjectTableDatabaseName,TableName,EnabledFlag,CreateTimeStamp FROM DBC.TriggersVX WHERE ");
        QVector<QVariant> arguments{folder.database};
        if (folder.object.isEmpty()) query+="DatabaseName=?";
        else {
            query+="SubjectTableDatabaseName=? AND TableName=?";
            arguments<<folder.object;
        }
        const auto rows=read(db,query+" ORDER BY DatabaseName,TriggerName",arguments,cancel);
        for (const auto& row:rows.rows) {
            auto node=folder;
            node.kind="trigger";
            node.database=row.value(0).toString();
            node.name=node.object=row.value(1).toString();
            node.key=row.value(3).toString();
            node.detail=row.value(2).toString()+"."+node.key;
            node.tableProperties["teradataSubjectDatabase"]=row.value(2).toString();
            node.tableProperties["teradataSubjectTable"]=row.value(3).toString();
            node.tableProperties["triggerEnabled"]=row.value(4).toString()=="Y";
            node.tableProperties["teradataTriggerCreated"]=row.value(5).toString();
            node.expandable=false;
            result.nodes<<node;
        }
    }
    return result;
}

bool teradataTriggerEnabled(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto rows=read(db,"SELECT EnabledFlag,SubjectTableDatabaseName,TableName,CreateTimeStamp FROM DBC.TriggersVX "
        "WHERE DatabaseName=? AND TriggerName=?",{node.database,node.object},cancel);
    if (rows.rows.size()!=1) fail("无法确认 Teradata 触发器状态。");
    const auto& row=rows.rows.front();
    const auto& properties=node.tableProperties;
    if ((properties.contains("teradataSubjectTable") &&
         !equal(properties.value("teradataSubjectTable").toString(),row.value(2).toString())) ||
        (properties.contains("teradataSubjectDatabase") &&
         !equal(properties.value("teradataSubjectDatabase").toString(),row.value(1).toString())) ||
        (properties.contains("teradataTriggerCreated") &&
         properties.value("teradataTriggerCreated").toString()!=row.value(3).toString()))
        fail("触发器已变化，请刷新后再操作。");
    const auto flag=row.value(0).toString();
    if (flag!="Y" && flag!="N") fail("无法确认 Teradata 触发器状态。");
    return flag=="Y";
}

QString teradataSourceTemplate(const CatalogNode& node) {
    const auto name=qualified(node.database,node.object);
    if (node.kind=="function")
        return "CREATE FUNCTION "+name+"(p_value INTEGER) RETURNS INTEGER\n"
            "LANGUAGE SQL CONTAINS SQL DETERMINISTIC RETURN p_value;";
    if (node.kind=="procedure")
        return "CREATE PROCEDURE "+name+"(IN p_value INTEGER, OUT p_result INTEGER)\n"
            "BEGIN\n    SET p_result = p_value;\nEND;";
    const auto table=qualified(node.database,node.key.isEmpty()?QString("source_table"):node.key);
    return "CREATE TRIGGER "+name+" AFTER INSERT ON "+table+"\n"
        "REFERENCING NEW TABLE AS inserted_rows\nFOR EACH STATEMENT\n"
        "(INSERT INTO "+qualified(node.database,"event_log")+" SELECT * FROM inserted_rows;);";
}

QString teradataSourceDropSql(const CatalogNode& node) {
    if (isSystemCatalogNode(kind,node) || node.tableProperties.value("teradataRoutineMetadataOnly").toBool())
        fail("请选择 Teradata 用户 SQL 对象。");
    return "DROP "+sourceIdentity(node);
}

QString rewriteTeradataSource(const QString& statement,const CatalogNode& node) {
    const auto parsed=header(statement);
    auto bytes=statement.toUtf8();
    bytes.replace(parsed.nameStart,parsed.nameEnd-parsed.nameStart,qualified(node.database,node.object).toUtf8());
    return QString::fromUtf8(bytes);
}

QString teradataSourceCallSql(const SourceDefinition& definition) {
    const auto& node=definition.node;
    QStringList arguments;
    for (const auto& parameter:definition.parameters) {
        if (parameter.detail.startsWith("OUT ") || parameter.detail.startsWith("INOUT ")) {
            arguments<<"?";
            continue;
        }
        const auto type=parameter.detail.section(' ',1);
        static const QRegularExpression castType(R"(\A[A-Za-z][A-Za-z0-9 ]*(?:\([0-9, *]+\))?(?: [A-Za-z ]+)?\z)");
        if (!castType.match(type).hasMatch()) fail("请为此 Teradata 参数编写原生调用。");
        arguments<<"CAST(NULL AS "+type+")";
    }
    return QString(node.kind=="function"?"SELECT ":"CALL ")+qualified(node.database,node.object)+
        "("+arguments.join(", ")+");";
}

SourceDefinition readTeradataSource(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    SourceDefinition result;
    result.node=node;
    if (node.tableProperties.value("teradataRoutineMetadataOnly").toBool())
        fail("此 Teradata 外部例程提供目录与参数信息。");
    const auto ddl=read(db,"SHOW "+sourceIdentity(node),{},cancel);
    for (const auto& row:ddl.rows) result.sql+=row.value(0).toString();
    result.sql=result.sql.trimmed();
    const auto parsed=header(result.sql);
    validate(parsed,node);
    if (node.kind=="function" && (!equal(parsed.specific,node.key) ||
        node.tableProperties.value("teradataParameterCount",parsed.parameters.size()).toInt()!=parsed.parameters.size()))
        fail("Teradata 函数的 SPECIFIC NAME 或参数已变化。");
    if (node.kind=="trigger") {
        result.node.key=parsed.subject;
        result.node.tableProperties["teradataSubjectTable"]=parsed.subject;
        result.node.tableProperties["teradataSubjectDatabase"]=parsed.subjectDatabase.isEmpty()?node.database:parsed.subjectDatabase;
    }
    if (node.kind=="function") result.creationContext["specificName"]=parsed.specific;
    result.parameters=parsed.parameters;
    result.exists=true;
    return result;
}

SourceDesignResult applyTeradataSource(const ConnectionProfile& profile,const SourceDefinition& before,const CatalogNode& node,
                                       const QString& statement,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    bool applied=false,attempted=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("Teradata 对象修改需要可写的 JDBC 会话。");
        if (remove && !before.exists) fail("请从目录选择已有对象。");
        if (before.exists && (before.node.kind!=node.kind || !equal(before.node.database,node.database) ||
            !equal(before.node.object,node.object))) fail("请重新选择要编辑的 Teradata 对象。");
        QString ddl;
        auto selected=node;
        if (!remove) {
            const auto parsed=header(statement);
            validate(parsed,node);
            if (sql::splitStatements(statement.toUtf8().toStdString(),sql::Dialect::Teradata).size()!=1)
                fail("对象编辑器一次保存一条 Teradata 定义。");
            if (before.exists && node.kind=="function") {
                const auto previous=header(before.sql);
                if (!equal(parsed.specific,before.node.key) || signature(parsed.parameters)!=signature(previous.parameters))
                    fail("不能通过编辑更改已有函数的重载身份。");
            }
            if (node.kind=="trigger") {
                const auto lockedTable=before.exists?before.node.tableProperties.value("teradataSubjectTable").toString():node.key;
                const auto scope=parsed.subjectDatabase.isEmpty()?node.database:parsed.subjectDatabase;
                const auto lockedScope=before.exists?before.node.tableProperties.value("teradataSubjectDatabase").toString():node.database;
                if ((!lockedTable.isEmpty() && !equal(parsed.subject,lockedTable)) || !equal(scope,lockedScope))
                    fail("触发器定义必须使用所选的目标数据库和表。");
            }
            auto bytes=rewriteTeradataSource(statement,node).toUtf8();
            bytes.replace(parsed.actionStart,parsed.actionEnd-parsed.actionStart,before.exists?"REPLACE":"CREATE");
            ddl=QString::fromUtf8(bytes).trimmed();
            if (node.kind=="function") {
                selected.key=parsed.specific;
                selected.tableProperties["teradataParameterCount"]=int(parsed.parameters.size());
            }
        } else ddl=teradataSourceDropSql(before.node);
        auto connection=profile;
        connection.database=node.database;
        connection.advanced.initialSql.clear();
        auto db=connectDatabase(connection);
        if (before.exists && readTeradataSource(*db,before.node,cancel).sql!=before.sql)
            fail("服务器上的 Teradata 定义已变化，请重新读取。");
        attempted=true;
        read(*db,ddl,{},cancel);
        applied=true;
        result.applied=true;
        result.deleted=remove;
        result.definition.node=selected;
        result.definition.exists=!remove;
        if (!remove) {
            try { result.definition=readTeradataSource(*db,selected,cancel); }
            catch (const std::exception& error) {
                result.definition.sql=ddl;
                result.refreshError=QString::fromUtf8(error.what());
            }
        }
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.partial=applied || (attempted && result.cancelled);
    }
    return result;
}
}
