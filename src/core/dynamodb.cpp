#include "navidog/dynamodb.hpp"
#include "navidog/sql.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <cmath>
#include <stdexcept>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& text) { throw std::runtime_error(text.toStdString()); }

int count(const QJsonValue& value,int maximum,int fallback) {
    if (value.isUndefined()) return qMin(fallback,maximum);
    if (!value.isDouble() || value.toDouble()!=std::floor(value.toDouble()) || value.toDouble()<1 || value.toDouble()>maximum)
        fail(QString("DynamoDB 每页数量须在 1 至 %1 之间。").arg(maximum));
    return value.toInt();
}

void checkName(const QString& name) {
    if (name.isEmpty() || name.toUtf8().size()>1024 || name.contains(QChar(0)))
        fail("DynamoDB 属性名称无效。");
}

void checkNumber(const QJsonValue& value) {
    static const QRegularExpression format(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?\z)");
    if (!value.isString() || value.toString().size()>128 || !format.match(value.toString()).hasMatch())
        fail("DynamoDB 数值属性 N 需要十进制字符串。");
}

void checkBinary(const QJsonValue& value) {
    if (!value.isString()) fail("DynamoDB B 属性需要 Base64。");
    const auto bytes=value.toString().toLatin1();
    const auto decoded=QByteArray::fromBase64Encoding(bytes,QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.toBase64()!=bytes) fail("DynamoDB 二进制属性需要标准 Base64。");
}

QJsonValue checkAttribute(const QJsonValue& value,int depth);

QJsonObject checkDocument(const QJsonObject& attributes,int depth) {
    QJsonObject document;
    for (auto it=attributes.constBegin();it!=attributes.constEnd();++it) {
        checkName(it.key());
        document.insert(it.key(),checkAttribute(it.value(),depth));
    }
    return document;
}

QJsonValue checkAttribute(const QJsonValue& value,int depth) {
    if (!value.isObject() || value.toObject().size()!=1 || depth>32)
        fail("DynamoDB 属性须使用一个原生类型标签，嵌套最多 32 层。");
    const auto attribute=value.toObject();
    const auto key=attribute.constBegin().key();
    const auto item=attribute.constBegin().value();
    if (key=="S") {
        if (!item.isString()) fail("DynamoDB S 属性需要字符串。");
    } else if (key=="N") checkNumber(item);
    else if (key=="B") {
        checkBinary(item);
        return value;
    } else if (key=="BOOL" || key=="NULL") {
        if (!item.isBool() || (key=="NULL" && !item.toBool())) fail("DynamoDB BOOL 和 NULL 属性类型不正确。");
        if (key=="NULL") return QJsonValue::Null;
    } else if (key=="M") {
        if (!item.isObject()) fail("DynamoDB M 属性需要对象。");
        return checkDocument(item.toObject(),depth+1);
    } else if (key=="L") {
        if (!item.isArray()) fail("DynamoDB L 属性需要数组。");
        QJsonArray result;
        for (const auto& member : item.toArray()) result.append(checkAttribute(member,depth+1));
        return result;
    } else if (QStringList{"SS","NS","BS"}.contains(key)) {
        if (!item.isArray() || item.toArray().isEmpty()) fail("DynamoDB 集合需要非空数组。");
        QSet<QString> unique;
        for (const auto& member : item.toArray()) {
            if (key=="SS" && !member.isString()) fail("DynamoDB SS 集合需要字符串。");
            if (key=="NS") checkNumber(member);
            if (key=="BS") checkBinary(member);
            if (unique.contains(member.toString())) fail("DynamoDB 集合包含重复值。");
            unique.insert(member.toString());
        }
        return key=="BS" ? value : item;
    } else fail("无法识别 DynamoDB 属性类型："+key);
    return item;
}

QJsonObject requiredObject(const QJsonObject& command,const QString& member) {
    if (!command.value(member).isObject()) fail("DynamoDB 请求需要对象属性 "+member+"。");
    return command.value(member).toObject();
}

QString tableFromCommand(const QJsonObject& command) {
    return dynamoTableName(command.value("table").toString());
}

void validateItem(const QJsonObject& document) {
    if (document.isEmpty() || QJsonDocument(document).toJson(QJsonDocument::Compact).size()>1024*1024)
        fail("DynamoDB 项目为空或超过编辑器的请求上限。");
    checkDocument(document,0);
}

void exactTable(const DynamoTable& table, const QJsonObject& command) {
    if (table.name!=tableFromCommand(command) || table.identity.isEmpty() ||
        command.value("tableId").toString()!=table.identity)
        fail("DynamoDB 表身份已变化，请刷新定义后重试。");
}

bool readPartiql(const QString& statement) {
    const auto source=statement.toStdString();
    if (source.empty() || source.size()>8192 || source.find('\0')!=std::string::npos) return false;
    std::string error;
    if (!sql::isSingleStatement(source,sql::Dialect::PostgreSQL,error)) return false;
    const auto parsed=sql::lex(source,sql::Dialect::PostgreSQL);
    for (const auto& token : parsed.tokens) {
        if (token.kind==sql::TokenKind::Comment) continue;
        return token.kind==sql::TokenKind::Word &&
            QString::fromStdString(source.substr(token.begin,token.end-token.begin)).compare("SELECT",Qt::CaseInsensitive)==0;
    }
    return false;
}

DynamoRequest mutateItem(const QString& operation,const QJsonObject& command,const DynamoTable& table) {
    exactTable(table,command);
    if (table.keys.isEmpty()) fail("DynamoDB 未返回主键。");
    const auto pk=table.keys.front().name;
    if (operation=="insertItem") {
        const auto item=requiredObject(command,"item");
        validateItem(item);
        dynamoKey(table,item,false);
        return {"PutItem",{{"TableName",table.name},{"Item",item},{"ConditionExpression","attribute_not_exists(#key)"},
            {"ExpressionAttributeNames",QJsonObject{{"#key",pk}}}}};
    }
    const auto key=dynamoKey(table,requiredObject(command,"key"));
    const auto original=requiredObject(command,"original");
    validateItem(original);
    if (dynamoKey(table,original,false)!=key) fail("原始项目与所选主键不一致。");
    const bool erase=operation=="deleteItem";
    QJsonObject desired;
    if (erase) {
        if (command.value("confirm").toString()!=table.name) fail("请输入完整表名确认删除此项目。");
    } else {
        desired=requiredObject(command,"item");
        validateItem(desired);
        if (dynamoKey(table,desired,false)!=key) fail("DynamoDB 项目主键固定，不能通过编辑迁移。");
    }
    QSet<QString> namesSet;
    for (const auto& name : original.keys()) namesSet.insert(name);
    for (const auto& name : desired.keys()) namesSet.insert(name);
    for (const auto& component : table.keys) namesSet.remove(component.name);
    auto names=namesSet.values();
    names.sort();
    QJsonObject aliases{{"#key",pk}}, values;
    QStringList conditions{"attribute_exists(#key)"}, set, remove;
    for (const auto& name : names) {
        const auto before=original.value(name), after=desired.value(name);
        if (!erase && before==after) continue;
        if (aliases.size()>64) fail("请分批编辑属性。单次最多校验 64 个属性。");
        const auto suffix=QString::number(aliases.size());
        const auto field="#f"+suffix;
        aliases.insert(field,name);
        if (before.isUndefined()) conditions<<"attribute_not_exists("+field+")";
        else {
            const auto parameter=":before"+suffix;
            conditions<<field+" = "+parameter;
            values.insert(parameter,before);
        }
        if (erase) continue;
        if (after.isUndefined()) remove<<field;
        else {
            const auto parameter=":after"+suffix;
            set<<field+" = "+parameter;
            values.insert(parameter,after);
        }
    }
    QJsonObject body{{"TableName",table.name},{"Key",key},{"ConditionExpression",conditions.join(" AND ")},
                     {"ExpressionAttributeNames",aliases}};
    if (!values.isEmpty()) body.insert("ExpressionAttributeValues",values);
    if (erase) return {"DeleteItem",body};
    QStringList updates;
    if (!set.isEmpty()) updates<<"SET "+set.join(", ");
    if (!remove.isEmpty()) updates<<"REMOVE "+remove.join(", ");
    if (updates.isEmpty()) fail("项目没有修改。");
    body.insert("UpdateExpression",updates.join(' '));
    body.insert("ReturnValues","ALL_NEW");
    return {"UpdateItem",body};
}
}

QString dynamoTableName(const QString& name) {
    static const QRegularExpression valid(R"(\A[A-Za-z0-9_.-]{3,255}\z)");
    if (!valid.match(name).hasMatch()) fail("DynamoDB 表名须为 3 至 255 个字母、数字、点、连字符或下划线。");
    return name;
}

DynamoTable dynamoTable(const QString& name,const QJsonObject& definition) {
    DynamoTable table;
    table.name=dynamoTableName(name);
    if (definition.value("TableName").toString()!=name) fail("DynamoDB 返回了其他表的定义。");
    table.identity=definition.value("TableId").toString();
    table.arn=definition.value("TableArn").toString();
    table.status=definition.value("TableStatus").toString();
    if (table.identity.isEmpty() && !table.arn.isEmpty() && definition.value("CreationDateTime").toDouble()>0) {
        const auto identity=QJsonDocument(QJsonArray{table.arn,definition.value("CreationDateTime")}).toJson(QJsonDocument::Compact);
        table.identity=QString::fromLatin1(QCryptographicHash::hash(identity,QCryptographicHash::Sha256).toHex());
    }
    QJsonObject types;
    for (const auto& entry : definition.value("AttributeDefinitions").toArray()) {
        auto object=entry.toObject();
        types.insert(object.value("AttributeName").toString(),object.value("AttributeType"));
    }
    for (const auto& entry : definition.value("KeySchema").toArray()) {
        const auto object=entry.toObject();
        const auto field=object.value("AttributeName").toString();
        const auto kind=object.value("KeyType").toString();
        const auto type=types.value(field).toString();
        checkName(field);
        if (!QStringList{"S","N","B"}.contains(type) || kind!=(table.keys.isEmpty() ? "HASH" : "RANGE") ||
            table.keys.size()>=2 || (!table.keys.isEmpty() && table.keys.front().name==field))
            fail("DynamoDB 未返回可识别的表主键。");
        table.keys<<DynamoKey{field,type};
    }
    if (table.keys.isEmpty()) fail("DynamoDB 表定义缺少分区键。");
    return table;
}

QJsonObject dynamoKey(const DynamoTable& table,const QJsonObject& item,bool exact) {
    if (table.keys.isEmpty() || (exact && item.size()!=table.keys.size())) fail("请填写完整的 DynamoDB 主键。");
    QJsonObject result;
    for (const auto& key : table.keys) {
        const auto value=item.value(key.name);
        if (!value.isObject() || !value.toObject().contains(key.type)) fail("DynamoDB 主键类型不匹配："+key.name);
        checkAttribute(value,0);
        if (value.toObject().value(key.type).toString().isEmpty()) fail("DynamoDB 主键不能为空。");
        result.insert(key.name,value);
    }
    return result;
}

QJsonObject dynamoDocument(const QJsonObject& item) {
    return checkDocument(item,0);
}

bool dynamoWrites(const QString& operation) {
    return QStringList{"createTable","updateTable","deleteTable","insertItem","updateItem","deleteItem"}.contains(operation);
}

DynamoRequest dynamoRequest(const QJsonObject& command,int maxRows,bool readOnly,const DynamoTable& table) {
    const auto operation=command.value("operation").toString();
    if (readOnly && dynamoWrites(operation)) fail("只读 DynamoDB 连接不能执行项目或表的变更。");
    if (operation=="tables") {
        QJsonObject body{{"Limit",count(command.value("limit"),qBound(1,maxRows,100),100)}};
        if (command.contains("after")) body.insert("ExclusiveStartTableName",dynamoTableName(command.value("after").toString()));
        return {"ListTables",body};
    }
    if (operation=="partiql") {
        const auto statement=command.value("statement").toString();
        if (!readPartiql(statement)) fail("请输入一条 DynamoDB PartiQL SELECT 语句。");
        QJsonObject body{{"Statement",statement},{"Limit",count(command.value("limit"),qBound(1,maxRows,1000),100)}};
        if (command.contains("next")) {
            const auto next=command.value("next").toString();
            if (next.isEmpty() || next.toUtf8().size()>32768) fail("DynamoDB PartiQL 续读标记无效。");
            body.insert("NextToken",next);
        }
        if (command.contains("parameters")) {
            if (!command.value("parameters").isArray()) fail("DynamoDB PartiQL 参数需要数组。");
            const auto parameters=command.value("parameters").toArray();
            for (const auto& item : parameters) checkAttribute(item,0);
            body.insert("Parameters",parameters);
        }
        return {"ExecuteStatement",body};
    }
    const auto name=tableFromCommand(command);
    if (operation=="describe") return {"DescribeTable",{{"TableName",name}}};
    if (operation=="getItem") {
        if (table.name!=name) fail("请选择已读取主键的 DynamoDB 表。");
        return {"GetItem",{{"TableName",name},{"Key",dynamoKey(table,requiredObject(command,"key"))},{"ConsistentRead",true}}};
    }
    if (operation=="scan" || operation=="query") {
        QJsonObject body{{"TableName",name},{"Limit",count(command.value("limit"),qBound(1,maxRows,1000),100)}};
        if (command.contains("cursor")) {
            const auto cursor=requiredObject(command,"cursor");
            validateItem(cursor);
            body.insert("ExclusiveStartKey",cursor);
        }
        if (command.contains("index")) body.insert("IndexName",dynamoTableName(command.value("index").toString()));
        const auto filter=command.value("filter").toString(), keyExpression=command.value("condition").toString();
        if (!filter.isEmpty()) body.insert("FilterExpression",filter);
        if (operation=="query") {
            if (keyExpression.trimmed().isEmpty()) fail("DynamoDB Query 需要主键条件。");
            body.insert("KeyConditionExpression",keyExpression);
            if (command.contains("ascending")) body.insert("ScanIndexForward",command.value("ascending").toBool());
        }
        if (command.contains("names")) body.insert("ExpressionAttributeNames",requiredObject(command,"names"));
        if (command.contains("values")) {
            const auto values=requiredObject(command,"values");
            validateItem(values);
            body.insert("ExpressionAttributeValues",values);
        }
        return {operation=="scan" ? "Scan" : "Query",body};
    }
    if (operation=="createTable") {
        QJsonArray keys, types;
        QString partition;
        for (const auto& role : {"partition","sort"}) {
            if (!command.contains(role)) continue;
            const auto field=requiredObject(command,role);
            const auto key=field.value("name").toString(), type=field.value("type").toString();
            checkName(key);
            if (!QStringList{"S","N","B"}.contains(type) || key==partition) fail("DynamoDB 表主键的名称或类型无效。");
            if (QByteArray(role)=="partition") partition=key;
            keys.append(QJsonObject{{"AttributeName",key},{"KeyType",QByteArray(role)=="partition" ? "HASH" : "RANGE"}});
            types.append(QJsonObject{{"AttributeName",key},{"AttributeType",type}});
        }
        if (partition.isEmpty()) fail("请填写 DynamoDB 分区键。");
        QJsonObject body{{"TableName",name},{"KeySchema",keys},{"AttributeDefinitions",types},{"BillingMode","PAY_PER_REQUEST"}};
        if (command.value("protectDeletion").toBool()) body.insert("DeletionProtectionEnabled",true);
        return {"CreateTable",body};
    }
    if (operation=="updateTable" || operation=="deleteTable") {
        exactTable(table,command);
        if (operation=="deleteTable") {
            if (command.value("confirm").toString()!=name) fail("请输入完整表名确认删除 DynamoDB 表。");
            return {"DeleteTable",{{"TableName",table.arn.isEmpty() ? name : table.arn}}};
        }
        if (!command.value("protectDeletion").isBool()) fail("请选择 DynamoDB 表的删除保护状态。");
        return {"UpdateTable",{{"TableName",name},{"DeletionProtectionEnabled",command.value("protectDeletion")}}};
    }
    if (operation=="insertItem" || operation=="updateItem" || operation=="deleteItem")
        return mutateItem(operation,command,table);
    fail("DynamoDB 支持表目录、Scan、Query、GetItem、项目变更及只读 PartiQL。");
}
}
