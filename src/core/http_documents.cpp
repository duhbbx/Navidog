#include "quesail/http_documents.hpp"
#include "quesail/catalog.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString required(const QJsonObject& command,const QString& key,int maxBytes=1500) {
    const auto value=command.value(key).toString();
    if (value.isEmpty() || value.toUtf8().size()>maxBytes || value.contains(QChar::Null) ||
        value.contains('\r') || value.contains('\n')) fail("缺少有效的 "+key+"。");
    return value;
}

QByteArray segment(const QString& name,bool allowSlash=false) {
    if (name.isEmpty() || name=="." || name==".." || (!allowSlash && name.contains('/')) || name.contains('\\'))
        fail("文档或集合名称无效。");
    return QUrl::toPercentEncoding(name);
}

QString couchbaseName(const QString& name) {
    auto escaped=name;
    return QString("\x60")+escaped.replace(QChar(96),QString(2,QChar(96)))+QChar(96);
}
}

bool supportsHttpDocumentEditor(K kind,const QString& node) {
    return (kind==K::CosmosDb && node=="cosmosContainer") ||
        (kind==K::Couchbase && node=="couchbaseCollection") ||
        (kind==K::CouchDb && node=="couchdbDatabase") ||
        (kind==K::Firestore && node=="firestoreCollection") ||
        (kind==K::RavenDb && node=="ravenCollection");
}

bool isHttpDocumentOperation(const QString& operation) {
    return operation=="readDocument" || operation=="createDocument" ||
        operation=="replaceDocument" || operation=="deleteDocument";
}

QJsonObject httpDocumentScope(K kind,const CatalogNode& node) {
    if (!supportsHttpDocumentEditor(kind,node.kind)) return {};
    if (kind==K::CosmosDb) return {{"database",node.database},{"container",node.object}};
    if (kind==K::Couchbase) return {{"bucket",node.database},{"scope",node.schema},{"collection",node.object}};
    if (kind==K::CouchDb) return {{"database",node.object}};
    return {{"collection",node.object}};
}

HttpDocumentRequest httpDocumentRequest(const ConnectionProfile& profile,const QJsonObject& command) {
    const auto operation=command.value("operation").toString();
    if (!isHttpDocumentOperation(operation)) fail("未知的文档操作。");
    const bool read=operation=="readDocument", create=operation=="createDocument", erase=operation=="deleteDocument";
    if (!read && profile.readOnly) fail("只读连接不能修改文档。");
    const auto id=required(command,"id");
    QString revision;
    if (!read && !create) revision=required(command,"revision",4096);
    auto document=command.value("document").toObject();
    if (!read && !erase && !command.value("document").isObject()) fail("文档内容必须是 JSON 对象。");
    if (QJsonDocument(document).toJson(QJsonDocument::Compact).size()>2*1024*1024) fail("文档超过 2 MiB。");
    HttpDocumentRequest request;
    request.method=read?"GET":erase?"DELETE":"PUT";

    switch (profile.driver) {
    case K::CosmosDb: {
        if (id.contains('?') || id.contains('#')) fail("Cosmos DB 文档 ID 不能含问号或井号。");
        request.path="/dbs/"+segment(required(command,"database",255))+"/colls/"+
            segment(required(command,"container",255))+"/docs";
        if (create) request.method="POST";
        else request.path+="/"+segment(id);
        const auto partition=command.value("partitionKey");
        if (!partition.isArray() || partition.toArray().isEmpty() || partition.toArray().size()>3)
            fail("请填写完整的 Cosmos DB 分区键 JSON 数组。");
        for (const auto& component:partition.toArray())
            if (component.isArray() || (component.isObject() && !component.toObject().isEmpty()))
                fail("Cosmos DB 分区键只接受标量或表示未定义的空对象。");
        const auto key=QJsonDocument(partition.toArray()).toJson(QJsonDocument::Compact);
        if (key.size()>8192) fail("分区键过长。");
        request.headers.append(QPair<QByteArray,QByteArray>{"x-ms-documentdb-partitionkey",key});
        if (!revision.isEmpty()) request.headers.append(QPair<QByteArray,QByteArray>{"If-Match",revision.toUtf8()});
        if (!read && !erase) {
            if (document.contains("id") && document.value("id")!=id) fail("JSON 中的 id 必须与目标文档一致。");
            document["id"]=id;
            for (const auto& field:{"_rid","_self","_etag","_attachments","_ts"}) document.remove(field);
            request.body=document;
        }
        break;
    }
    case K::CouchDb:
        if (id.startsWith('_')) fail("保留 ID 请通过 CouchDB 专用工具管理。");
        request.path="/"+segment(required(command,"database",255))+"/"+segment(id,true);
        if (!revision.isEmpty()) request.headers.append(QPair<QByteArray,QByteArray>{"If-Match",QByteArray("\"")+revision.toUtf8()+"\""});
        if (!read && !erase) {
            if (document.contains("_id") && document.value("_id")!=id) fail("JSON 中的 _id 必须与目标文档一致。");
            if (document.contains("_deleted")) fail("删除文档请使用删除操作。");
            document["_id"]=id;
            document.remove("_rev");
            if (!create) document["_rev"]=revision;
            request.body=document;
        }
        break;
    case K::Firestore: {
        const auto project=profile.database.section('/',0,0);
        auto database=profile.database.section('/',1,1);
        if (database.isEmpty()) database="(default)";
        request.path="/v1/projects/"+segment(project)+"/databases/"+segment(database)+"/documents/"+
            segment(required(command,"collection"));
        if (create) {
            request.method="POST";
            request.path+="?documentId="+segment(id);
        } else {
            request.path+="/"+segment(id);
            if (!read) request.path+="?currentDocument.updateTime="+QUrl::toPercentEncoding(revision);
            if (!read && !erase) request.method="PATCH";
        }
        if (!read && !erase) request.body={{"fields",document}};
        break;
    }
    case K::RavenDb: {
        const auto collection=required(command,"collection",255);
        request.path="/databases/"+segment(profile.database);
        if (read) {
            request.path+="/docs?id="+QUrl::toPercentEncoding(id);
        } else {
            request.method="POST";
            request.path+="/bulk_docs";
            QJsonObject mutation{{"Id",id},{"Type",erase?"DELETE":"PUT"},{"ChangeVector",revision}};
            if (!erase) {
                auto metadata=document.value("@metadata").toObject();
                if (metadata.contains("@collection") && metadata.value("@collection")!=collection)
                    fail("文档集合必须与导航中选择的集合一致。");
                for (const auto& field:{"@id","@change-vector","@last-modified","@flags"}) metadata.remove(field);
                metadata["@collection"]=collection;
                document["@metadata"]=metadata;
                mutation["Document"]=document;
            }
            request.body={{"Commands",QJsonArray{mutation}}};
        }
        break;
    }
    case K::Couchbase: {
        static const QRegularExpression valid(R"(^[A-Za-z0-9_%.-]{1,251}$)");
        QStringList scope;
        for (const auto& field:{"bucket","scope","collection"}) {
            const auto part=required(command,field,251);
            if (!valid.match(part).hasMatch()) fail("Couchbase keyspace 名称无效。");
            scope<<couchbaseName(part);
        }
        if (id.toUtf8().size()>250) fail("Couchbase 文档 ID 超过 250 字节。");
        const auto keyspace=scope.join('.');
        QString sql;
        QJsonObject args{{"$id",id},{"readonly",read}};
        if (read) sql="SELECT TO_STRING(META(d).cas) AS revision, d AS document FROM "+keyspace+" AS d USE KEYS $id";
        else if (create) {
            sql="INSERT INTO "+keyspace+" (KEY, VALUE) VALUES ($id, $body) RETURNING META().id AS id";
            args["$body"]=document;
        } else {
            args["$revision"]=revision;
            const auto condition=QString(" WHERE TO_STRING(META(d).cas) = $revision RETURNING META(d).id AS id");
            if (erase) sql="DELETE FROM "+keyspace+" AS d USE KEYS $id"+condition;
            else {
                if (!command.value("original").isObject()) fail("请重新读取原文档后再编辑。");
                const auto original=command.value("original").toObject();
                QStringList changes, removals;
                for (const auto& field:document.keys()) {
                    if (field.isEmpty() || field.contains(QChar::Null) || field.contains('\r') || field.contains('\n'))
                        fail("Couchbase 字段名称无法安全写入。");
                    const auto path=couchbaseName(field);
                    changes<<"d."+path+" = $body."+path;
                }
                for (const auto& field:original.keys()) {
                    if (document.contains(field)) continue;
                    if (field.isEmpty() || field.contains(QChar::Null) || field.contains('\r') || field.contains('\n'))
                        fail("Couchbase 字段名称无法安全写入。");
                    removals<<"d."+couchbaseName(field);
                }
                if (changes.isEmpty() && removals.isEmpty()) fail("没有可保存的字段。");
                sql="UPDATE "+keyspace+" AS d USE KEYS $id";
                if (!changes.isEmpty()) sql+=" SET "+changes.join(", ");
                if (!removals.isEmpty()) sql+=" UNSET "+removals.join(", ");
                sql+=condition;
                if (!changes.isEmpty()) args["$body"]=document;
                args["preserve_expiry"]=true;
            }
        }
        request.method="POST";
        request.path="/query/service";
        args["statement"]=sql;
        request.body=args;
        break;
    }
    default:
        fail("此连接没有文档编辑接口。");
    }
    return request;
}

QueryResult decodeHttpDocumentResult(K kind,const QJsonObject& command,int status,const QByteArray& body,QueryLimits limits) {
    const auto operation=command.value("operation").toString();
    const auto id=command.value("id").toString();
    const bool read=operation=="readDocument";
    const auto payload=QJsonDocument::fromJson(body).object();
    QueryResult result;
    if (status<200 || status>=300) {
        if (status==409 || status==412 || payload.value("error").toObject().value("status")=="FAILED_PRECONDITION")
            fail("文档版本冲突，请重新读取后再试。");
        if (status==404) fail("文档或所在集合不存在。");
        fail(status==0 && !read ? QString("未收到写入确认，请重新读取文档核对。")
                               : QString("文档请求失败，服务返回 HTTP %1。").arg(status));
    }
    auto document=payload;
    QString revision;
    if (kind==K::Couchbase) {
        if (payload.value("status")!="success" || !payload.value("results").isArray()) fail("Couchbase 文档操作失败。");
        const auto rows=payload.value("results").toArray();
        if (rows.size()!=1) fail("找不到匹配的文档版本，请重新读取。");
        auto row=rows.first().toObject();
        if (read && !row.value("document").isObject()) fail("文档编辑器只支持 JSON 对象。");
        revision=row.value("revision").toString();
        document=row.value("document").toObject();
        if (!read && row.value("id")!=id) fail("Couchbase 未确认指定文档。");
    } else if (kind==K::RavenDb) {
        const auto rows=payload.value("Results").toArray();
        if (rows.size()!=1 || !rows.first().isObject()) fail("RavenDB 未返回单个文档结果。");
        document=rows.first().toObject();
        if (read) {
            const auto metadata=document.value("@metadata").toObject();
            if (metadata.value("@collection")!=command.value("collection"))
                fail("该文档属于另一个集合。");
            revision=metadata.value("@change-vector").toString();
        } else if (document.value("Id")!=id && document.value("@id")!=id) {
            fail("RavenDB 未确认指定文档。");
        }
    } else if (read && kind==K::CosmosDb) revision=payload.value("_etag").toString();
    else if (read && kind==K::CouchDb) revision=payload.value("_rev").toString();
    else if (read && kind==K::Firestore) {
        revision=payload.value("updateTime").toString();
        document=payload.value("fields").toObject();
    }
    if (read) {
        if (revision.isEmpty()) fail("服务未返回文档版本，无法安全编辑。");
        const auto bytes=QJsonDocument(document).toJson(QJsonDocument::Indented);
        if (bytes.size()>limits.maxCellBytes || bytes.size()+revision.toUtf8().size()>limits.maxBytes)
            fail("文档过大，无法完整载入编辑器。");
        result.columns=QStringList{"文档 ID","JSON","版本"};
        result.rows.append({id,QString::fromUtf8(bytes),revision});
    } else {
        result.affectedRows=1;
    }
    return result;
}
}
