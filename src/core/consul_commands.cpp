#include "quesail/consul_commands.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace quesail {
namespace {
using native::fail;

QString decimal(const QJsonValue& value,const QString& field,bool allowZero) {
    const auto text=value.toString();
    bool valid=false;
    const auto number=text.toULongLong(&valid);
    if (!valid || (!allowZero && !number) || QString::number(number)!=text)
        fail(field+" 需要无符号十进制整数字符串。");
    return text;
}

QString keyPath(const QString& name,bool emptyAllowed) {
    if ((!emptyAllowed && name.isEmpty()) || name.size()>8192 || name.contains(QChar(0)) ||
        name.contains('\r') || name.contains('\n') || name.contains('\\')) fail("Consul 键路径无效。");
    const auto parts=name.split('/');
    for (int i=0; i<parts.size(); ++i) {
        if (parts.at(i)=="." || parts.at(i)==".." || (parts.at(i).isEmpty() && i+1<parts.size()))
            fail("Consul 键路径包含无效的路径段。");
    }
    return name;
}

QByteArray unpack(const QJsonValue& value) {
    if (!value.isString()) fail("Consul 值需要 Base64 字符串。");
    const auto bytes=QByteArray::fromBase64Encoding(value.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!bytes) fail("Consul 返回了无效的 Base64 值。");
    return bytes.decoded;
}

// Consul encodes KV indexes and flags as JSON uint64. Preserve the numeric tokens before Qt parses them.
QByteArray quoteUnsigned(const QByteArray& input) {
    QByteArray output;
    output.reserve(input.size()+64);
    bool quoted=false,escaped=false;
    for (qsizetype i=0; i<input.size(); ++i) {
        const auto c=input.at(i);
        if (quoted) {
            output+=c;
            if (escaped) escaped=false;
            else if (c=='\\') escaped=true;
            else if (c=='"') quoted=false;
            continue;
        }
        if (c=='"') { quoted=true; output+=c; continue; }
        if (c<'0' || c>'9') { output+=c; continue; }
        const auto begin=i;
        while (i+1<input.size() && input.at(i+1)>='0' && input.at(i+1)<='9') ++i;
        const auto next=i+1<input.size() ? input.at(i+1) : '\0';
        const auto before=begin ? input.at(begin-1) : '\0';
        if (before=='-' || before=='.' || next=='.' || next=='e' || next=='E') {
            output+=input.mid(begin,i-begin+1);
            continue;
        }
        output+='"';
        output+=input.mid(begin,i-begin+1);
        output+='"';
    }
    return output;
}

QVariant unsignedValue(const QJsonValue& field) {
    bool ok=false;
    const auto value=field.toString().toULongLong(&ok);
    if (!ok) fail("Consul 返回了无效的 KV 版本或标记。");
    return QVariant::fromValue(value);
}
}

bool isConsulKvMutation(const QString& operation) {
    return operation=="create" || operation=="update" || operation=="delete";
}

ConsulKvRequest consulKvRequest(const ConnectionProfile& profile,const QJsonObject& command) {
    const auto operation=command.value("operation").toString();
    const bool write=isConsulKvMutation(operation);
    const bool prefix=operation=="keys" || operation=="scanKeys" || operation=="list";
    if (!write && !prefix && operation!="get") fail("未知的 Consul KV 命令。");
    if (profile.driver!=DatabaseKind::Consul || (write && profile.readOnly)) fail("该连接未启用 Consul KV 写入。");
    auto allowed=QStringList{"operation","dc","namespace","partition",prefix ? "prefix" : "key"};
    const auto key=keyPath(prefix ? command.value("prefix").toString(profile.database) : command.value("key").toString(),prefix);
    QByteArray path="/v1/kv/"+QUrl::toPercentEncoding(key,"/");
    const auto method=operation=="delete" ? QByteArray("DELETE") : write ? QByteArray("PUT") : QByteArray("GET");
    QByteArray body;
    QStringList query;
    bool explicitScope=false;
    for (const auto* option : {"dc","namespace","partition"}) {
        if (!command.contains(option)) continue;
        explicitScope=true;
        const auto value=command.value(option).toString();
        static const QRegularExpression name(R"(^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}$)");
        if (!name.match(value).hasMatch()) fail("Consul 的数据中心、命名空间或分区无效。");
        query << (QString(option)=="namespace" ? QString("ns") : QString(option))+'='+value;
    }
    if (operation=="keys" || operation=="scanKeys") query << "keys=true";
    if (operation=="keys") query << "separator=%2F";
    if (operation=="list") query << "recurse=true";
    if (!write) query << "consistent";
    if (write) {
        if (operation=="create") query << "cas=0";
        else {
            allowed << "modifyIndex";
            query << "cas="+decimal(command.value("modifyIndex"),"modifyIndex",false);
        }
        if (operation=="delete") {
            allowed << "confirm";
            if (command.value("confirm").toString()!=key) fail("请输入完整的待删除键名。");
        } else {
            allowed << "value" << "value_b64" << "flags";
            const auto plain=command.contains("value");
            if (plain==command.contains("value_b64")) fail("请选择 value 或 value_b64。");
            if (plain && !command.value("value").isString()) fail("value 必须为文本。");
            body=plain ? command.value("value").toString().toUtf8() : unpack(command.value("value_b64"));
            if (body.size()>512*1024) fail("Consul 单个值不能超过 512 KiB。");
            if (command.contains("flags")) query << "flags="+decimal(command.value("flags"),"flags",true);
            else if (operation=="update") fail("更新时请提供当前 flags，或明确填写新值。");
        }
    }
    for (auto it=command.constBegin(); it!=command.constEnd(); ++it)
        if (!allowed.contains(it.key()) || !it.value().isString()) fail("Consul KV 命令不支持参数 " + it.key() + "。");
    if (!query.isEmpty()) path+='?'+query.join('&').toLatin1();
    return {method,path,body,operation,key,write,explicitScope};
}

QueryResult decodeConsulKv(const ConsulKvRequest& request,int status,const QByteArray& bytes,
                           QueryLimits limits,const Cancellation& cancel) {
    native::Collector out(limits);
    const bool keyNames=request.operation=="keys" || request.operation=="scanKeys";
    out.result.cancelled=cancel->load();
    if (out.result.cancelled) return std::move(out.result);
    if (request.writes && status>=200 && status<300) {
        const auto response=bytes.trimmed();
        if (response=="false") out.result.error=request.operation=="create" ?
            "键已存在，请刷新目录。" : "键已变化或已删除，请重新读取后提交。";
        else if (response=="true") {
            out.result.columns=QStringList{"键","操作"};
            out.result.affectedRows=1;
            out.add({request.key,request.operation});
        } else {
            out.result.error="Consul 未返回明确的写入结果。";
            out.result.executionUnknown=true;
        }
        return std::move(out.result);
    }
    if (!request.writes && status==404) {
        out.result.columns=keyNames ? QStringList{"键"} :
            QStringList{"键","值","修改索引","创建索引","标记","会话","锁索引"};
        if (!request.explicitScope && (request.operation=="get" || request.operation=="list")) out.result.cachedRecordKind=CachedRecordKind::ConsulKey;
        return std::move(out.result);
    }
    if (status<200 || status>=300) {
        out.result.error=QString("Consul HTTP %1").arg(status);
        if (status==401 || status==403) out.result.error+=" · 令牌无效或当前令牌缺少权限。";
        out.result.executionUnknown=request.writes && status>=500;
        return std::move(out.result);
    }
    const auto json=QJsonDocument::fromJson(keyNames ? bytes : quoteUnsigned(bytes));
    if (!json.isArray()) fail("Consul 返回了无效的 KV 列表。");
    if (keyNames) {
        out.result.columns=QStringList{"键"};
        for (const auto& value : json.array()) {
            if (cancel->load()) break;
            if (!value.isString()) fail("Consul 返回了无效的键名。");
            const auto key=value.toString();
            if (!key.startsWith(request.key)) fail("Consul 返回了所选前缀之外的键。");
            if (key.toUtf8().size()>limits.maxCellBytes) { out.result.cellTruncated=true; continue; }
            if (!out.add({key})) break;
        }
    } else {
        out.result.columns=QStringList{"键","值","修改索引","创建索引","标记","会话","锁索引"};
        out.result.columnTypes=QStringList{"TEXT","BLOB","UINT64","UINT64","UINT64","TEXT","UINT64"};
        for (const auto& value : json.array()) {
            if (cancel->load()) break;
            const auto item=value.toObject();
            const auto key=item.value("Key").toString();
            if (key.isEmpty() || (request.operation=="get" ? key!=request.key : !key.startsWith(request.key)))
                fail("Consul 返回的键与请求不匹配。");
            auto data=item.value("Value").isNull() ? QVariant{} : QVariant(unpack(item.value("Value")));
            if (key.toUtf8().size()>limits.maxCellBytes) { out.result.cellTruncated=true; continue; }
            if (data.toByteArray().size()>limits.maxCellBytes) {
                out.result.cellTruncated=true;
                data=data.toByteArray().left(limits.maxCellBytes);
            }
            if (!out.add({key,data,unsignedValue(item.value("ModifyIndex")),unsignedValue(item.value("CreateIndex")),
                          unsignedValue(item.value("Flags")),item.value("Session").toString(),unsignedValue(item.value("LockIndex"))}))
                break;
        }
        if (!request.explicitScope && !out.result.cellTruncated) out.result.cachedRecordKind=CachedRecordKind::ConsulKey;
    }
    out.result.cancelled=cancel->load();
    return std::move(out.result);
}

QJsonObject consulKvCommand(const CatalogNode& node) {
    if (node.kind=="consulKey") return {{"operation","get"},{"key",node.object}};
    if (node.kind=="consulKeys" || node.kind=="consulPrefix") return {{"operation","keys"},{"prefix",node.object}};
    return {{"operation","info"}};
}

CatalogResult consulKvCatalog(Database& service,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult out;
    if (parent.kind!="consulKeys" && parent.kind!="consulPrefix") return out;
    const auto script=QString::fromUtf8(QJsonDocument(consulKvCommand(parent)).toJson(QJsonDocument::Compact));
    const auto result=service.execute(script,{4096,8*1024*1024,8192},cancel);
    out.error=result.error;
    out.cancelled=result.cancelled;
    out.truncated=result.truncated || result.cellTruncated;
    if (!out.error.isEmpty() || out.cancelled) return out;
    QSet<QString> groups;
    for (const auto& row : result.rows) {
        const auto name=row.value(0).toString();
        if (name.isEmpty() || !name.startsWith(parent.object)) continue;
        auto child=parent;
        child.name=child.object=name;
        child.kind="consulKey";
        child.expandable=false;
        if (name!=parent.object && name.endsWith('/')) {
            if (groups.contains(name)) continue;
            groups.insert(name);
            child.kind="consulPrefix";
            child.expandable=true;
        }
        out.nodes << std::move(child);
    }
    return out;
}

}
