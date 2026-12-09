#include "intersystems_atelier.hpp"
#include "quesail/ssh_tunnel.hpp"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <stdexcept>

namespace quesail {
namespace {
constexpr qsizetype maxClassBytes = 4 * 1024 * 1024;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QByteArray scope(const QString& nameSpace) {
    static const QRegularExpression namespaceName(R"(\A[%_\p{L}\p{N}][\p{L}\p{N}_-]{0,127}\z)");
    if (!namespaceName.match(nameSpace).hasMatch() || nameSpace.compare("%SYS",Qt::CaseInsensitive)==0)
        fail("请选择 Caché 用户 Namespace。");
    return QUrl::toPercentEncoding(nameSpace);
}

QByteArray classPath(const QString& nameSpace, const AtelierClassMember& expected) {
    return "/api/atelier/v2/"+scope(nameSpace)+"/doc/"+QUrl::toPercentEncoding(expected.document);
}

void validateVersion(const QByteArray& value) {
    if (value.size()>128 || value.isEmpty() || value.contains('\r') || value.contains('\n') ||
        value.contains('\0')) fail("Atelier 源码响应缺少有效的版本标记。");
}

QJsonObject replyObject(const native::HttpResponse& reply, const Cancellation& cancel) {
    if (reply.cancelled || cancel->load()) fail("Atelier 操作已停止。");
    if (reply.status==409 || reply.status==412)
        fail("Caché 所属类版本已变化，请重新读取后核对。");
    if (reply.status==423 || reply.status==425)
        fail("Caché 所属类正在使用或已被锁定，请稍后重试。");
    QJsonParseError parseError;
    const auto document=QJsonDocument::fromJson(reply.body,&parseError);
    const auto value=document.object();
    const auto status=value.value("status").toObject();
    const auto summary=status.value("summary").toString().left(4000);
    const auto errors=status.value("errors").toArray();
    if (!summary.isEmpty() || !errors.isEmpty()) {
        QStringList messages;
        if (!summary.isEmpty()) messages<<summary;
        for (const auto& error:errors) {
            const auto message=error.toString().left(1000);
            if (!message.isEmpty() && !messages.contains(message)) messages<<message;
            if (messages.size()>=8) break;
        }
        fail(messages.isEmpty()?QString("Atelier 返回服务器错误。"):messages.join('\n'));
    }
    if (reply.status!=200) fail(QString("Atelier 请求失败（HTTP %1）。").arg(reply.status));
    if (parseError.error!=QJsonParseError::NoError || !status.value("errors").isArray())
        fail("Atelier 响应格式无效。");
    return value.value("result").toObject();
}

void verifyDocument(const QJsonObject& document, const AtelierClassMember& expected) {
    const auto status=document.value("status");
    if (document.value("name").toString()!=expected.document || !status.isString())
        fail("Atelier 响应与当前源码类不一致。");
    if (!status.toString().isEmpty()) fail(status.toString().left(4000));
}

QString normalizeBody(QString body) {
    body.replace("\r\n","\n");
    body.replace('\r','\n');
    // Exported class XML can add blank lines around code coming from the SQL dictionary.
    while (body.startsWith('\n')) body.remove(0,1);
    while (body.endsWith('\n')) body.chop(1);
    return body;
}
}

AtelierClassMember cacheAtelierMember(const SourceDefinition& source) {
    const auto context=source.creationContext;
    AtelierClassMember member;
    member.owner=context.value("className").toString();
    member.name=context.value("memberName").toString();
    member.created=context.value("classCreated").toString();
    member.changed=context.value("classChanged").toString();
    member.body=source.sql;
    static const QRegularExpression className(R"(\A[_\p{L}][\p{L}\p{N}_]*(\.[%_\p{L}][\p{L}\p{N}_]*)+\z)");
    if (member.owner.size()>256 || !className.match(member.owner).hasMatch() || member.name.isEmpty() ||
        member.name.size()>256 || member.name.contains(QChar::Null) ||
        member.created.isEmpty() || member.changed.isEmpty())
        fail("无法确认 Caché 用户类和成员的版本。");
    member.document=member.owner+".cls";
    if (source.node.kind=="trigger") {
        member.category="Trigger";
        member.bodyElement="Code";
    } else if (context.value("sourceFormat").toString()=="iris-query") {
        member.category="Query";
        member.bodyElement="SqlQuery";
    } else {
        member.category="Method";
        member.bodyElement="Implementation";
    }
    return member;
}

QString atelierClassMemberXml(const QString& xml, const AtelierClassMember& expected,
                              const std::optional<QString>& replacement) {
    if (xml.toUtf8().size()>maxClassBytes) fail("Caché 所属类源码超过 4 MiB。");
    QXmlStreamReader reader(xml);
    QString code, created, changed;
    int depth=0, members=0, versionsCreated=0, versionsChanged=0;
    bool owner=false, selected=false;
    qsizetype first=-1, last=-1;
    while (!reader.atEnd()) {
        const auto token=reader.readNext();
        if (token==QXmlStreamReader::DTD || token==QXmlStreamReader::EntityReference ||
            token==QXmlStreamReader::ProcessingInstruction)
            fail("Caché 类源码 XML 包含不支持的声明。");
        if (token==QXmlStreamReader::StartElement) {
            ++depth;
            const auto name=reader.qualifiedName();
            if (depth==1 && (name!=QLatin1String("Export") || !reader.namespaceUri().isEmpty()))
                fail("Atelier 未返回类源码 XML。");
            if (depth==2) {
                if (owner || name!=QLatin1String("Class") || !reader.namespaceUri().isEmpty() ||
                    reader.attributes().value("name")!=expected.owner)
                    fail("Caché 类源码 XML 与当前对象所属类不一致。");
                owner=true;
            }
            if (depth==3) {
                selected=name==expected.category && reader.namespaceUri().isEmpty() &&
                    reader.attributes().value("name")==expected.name;
                if (selected) ++members;
                if (name==QLatin1String("TimeCreated") || name==QLatin1String("TimeChanged")) {
                    const bool isCreated=name==QLatin1String("TimeCreated");
                    (isCreated?versionsCreated:versionsChanged)++;
                    (isCreated?created:changed)=reader.readElementText();
                    --depth;
                }
            }
            if (depth==4 && selected && name==expected.bodyElement && reader.namespaceUri().isEmpty()) {
                if (first>=0 || !reader.attributes().isEmpty()) fail("Caché 类包含多个成员源码定义。");
                first=reader.characterOffset();
                code=reader.readElementText();
                const auto close="</"+expected.bodyElement+">";
                last=reader.characterOffset()-close.size();
                if (first<1 || last<first || xml.at(first-1)!='>' || xml.mid(last,close.size())!=close)
                    fail("无法确定 Caché 成员源码在类定义中的范围。");
                --depth;
            }
        } else if (token==QXmlStreamReader::EndElement) {
            --depth;
        }
    }
    if (reader.hasError() || !owner || members!=1 || first<0 ||
        versionsCreated!=1 || versionsChanged!=1 || created!=expected.created || changed!=expected.changed ||
        normalizeBody(code)!=normalizeBody(expected.body))
        fail("Atelier 类版本或成员源码与 JDBC 目录不一致，请重新读取。");
    if (!replacement) return code;
    auto text=*replacement;
    if (text.trimmed().isEmpty() || text.toUtf8().size()>1024*1024 || text.contains(QChar::Null))
        fail("请输入有效且不超过 1 MiB 的 Caché 成员源码。");
    text.replace("]]>","]]]]><![CDATA[>");
    auto edited=xml;
    edited.replace(first,last-first,"<![CDATA["+text+"]]>");
    auto updated=expected;
    updated.body=*replacement;
    if (normalizeBody(atelierClassMemberXml(edited,updated))!=normalizeBody(*replacement))
        fail("生成的 Caché 类源码未通过验证。");
    return edited;
}

AtelierConnection connectAtelier(const ConnectionProfile& profile) {
    if (!isInterSystems(profile.driver) || profile.http.enabled || profile.interSystemsAtelierPort<1 ||
        profile.interSystemsAtelierPort>65535 || profile.port==profile.interSystemsAtelierPort)
        fail("请在连接的高级设置中填写 Atelier 源码 API 端口。");
    if (profile.user.trimmed().isEmpty() || profile.user.contains(':') || profile.user.contains(QChar::Null))
        fail("Atelier 需要有效的 Caché 用户凭据。");
    auto target=profile;
    target.port=profile.interSystemsAtelierPort;
    target.tls=profile.interSystemsAtelierTls;
    target.transportHost.clear();
    target.transportPort=0;
    auto host=target.host;
    if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
    if (!target.tls && !target.ssh.enabled && !QHostAddress(host).isLoopback() &&
        host.compare("localhost",Qt::CaseInsensitive)!=0)
        fail("远程 Atelier 需要 HTTPS 或 SSH 隧道。");
    std::shared_ptr<SshTunnel> tunnel;
    if (target.ssh.enabled) {
        tunnel=openSshTunnel(target);
        target.transportHost="127.0.0.1";
        target.transportPort=tunnel->port();
    }
    auto http=std::make_shared<native::HttpJsonTransport>(target);
    const auto authentication=native::HttpJsonTransport::basicAuth(target.user,target.password);
    const auto timeout=qBound(2,target.advanced.writeTimeout>0?target.advanced.writeTimeout:30,300)*1000;
    AtelierConnection result;
    result.request=[http,tunnel,authentication,timeout](const QByteArray& method, const QByteArray& path,
            const QByteArray& body, native::HttpHeaders const& headers, const Cancellation& cancel) {
        Q_UNUSED(tunnel); // Keep the forwarded port available throughout the request.
        auto requestHeaders=headers;
        requestHeaders.append({"Authorization",authentication});
        return http->request(method,path,body,requestHeaders,cancel,timeout);
    };
    result.websocket=[http,tunnel,authentication](const QByteArray& path,const native::HttpHeaders& headers) {
        Q_UNUSED(tunnel);
        auto requestHeaders=headers;
        requestHeaders.append({"Authorization",authentication});
        return http->webSocketRequest(path,requestHeaders);
    };
    return result;
}

QJsonObject atelierReply(const native::HttpResponse& response,const Cancellation& cancel) {
    return replyObject(response,cancel);
}

AtelierClassSource readAtelierClass(const AtelierRequest& request, const QString& nameSpace,
                                   const AtelierClassMember& expected, const Cancellation& cancel) {
    const auto response=request("GET",classPath(nameSpace,expected)+"?format=xml",{}, {},cancel);
    const auto value=replyObject(response,cancel);
    verifyDocument(value,expected);
    if (!value.value("enc").isBool() || value.value("enc").toBool() ||
        !value.value("content").isArray()) fail("Atelier 未返回完整的文本类源码。");
    QStringList contents;
    for (const auto& line:value.value("content").toArray()) {
        if (!line.isString()) fail("Atelier 类源码内容无效。");
        contents<<line.toString();
    }
    AtelierClassSource source{contents.join('\n'),response.header("ETag")};
    if (source.version.isEmpty()) {
        // Older gateways may expose the timestamp only in the document envelope.
        const auto timestamp=value.value("ts").toString();
        static const QRegularExpression timestampPattern(R"(\A\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}\z)");
        if (timestampPattern.match(timestamp).hasMatch()) source.version=timestamp.toLatin1();
    }
    validateVersion(source.version);
    atelierClassMemberXml(source.xml,expected);
    return source;
}

void writeAtelierClass(const AtelierRequest& request, const QString& nameSpace, const AtelierClassMember& expected,
                       const AtelierClassSource& source, const QString& xml, const Cancellation& cancel) {
    validateVersion(source.version);
    const QJsonObject payload{{"enc",false},{"content",QJsonArray::fromStringList(xml.split('\n'))}};
    const auto response=request("PUT",classPath(nameSpace,expected),QJsonDocument(payload).toJson(QJsonDocument::Compact),
        {{"Content-Type","application/json"},{"If-None-Match",source.version}},cancel);
    if (response.status==201) fail("Atelier 返回了新建状态，请立即核对所属类。");
    verifyDocument(replyObject(response,cancel),expected);
}

void compileAtelierClass(const AtelierRequest& request, const QString& nameSpace, const AtelierClassMember& expected,
                         const Cancellation& cancel) {
    const auto response=request("POST","/api/atelier/v1/"+scope(nameSpace)+"/action/compile?flags=ckl&source=0",
        QJsonDocument(QJsonArray{expected.document}).toJson(QJsonDocument::Compact),
        {{"Content-Type","application/json"}},cancel);
    const auto objects=replyObject(response,cancel).value("content").toArray();
    if (objects.size()!=1) fail("Atelier 未返回所选类的编译结果。");
    verifyDocument(objects.first().toObject(),expected);
}
}
