#include "intersystems_debugger.hpp"
#include "intersystems_atelier.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/iris_sources.hpp"

#include <QDeadlineTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QTimer>
#include <QXmlStreamReader>
#include <algorithm>
#include <stdexcept>
#include <limits>
#include <utility>

#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
#include <QWebSocket>
#endif

namespace quesail {
namespace {
constexpr qsizetype maxPacket = 4 * 1024 * 1024;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QString objectName(const QString& value, bool qualified) {
    static const QRegularExpression member(R"(\A[%_\p{L}][\p{L}\p{N}_]{0,127}\z)");
    const auto parts=value.split('.');
    if (value.size()>256 || (qualified && (parts.size()<2 || value.startsWith('%'))) ||
        (!qualified && parts.size()!=1) || std::any_of(parts.cbegin(),parts.cend(),[](const auto& part) {
            return !member.match(part).hasMatch();
        })) fail("调试需要可直接调用的用户 ObjectScript 类方法。");
    return value;
}

QString normalizedLines(QString source) {
    return source.replace("\r\n","\n").replace('\r','\n');
}

QString unpaddedBody(QString source) {
    source=normalizedLines(std::move(source));
    while (source.startsWith('\n')) source.remove(0,1);
    while (source.endsWith('\n')) source.chop(1);
    return source;
}

bool inputParameter(const CatalogNode& parameter) {
    const auto mode=parameter.detail.section(' ',0,0).toUpper();
    return parameter.name!="RETURN" && mode=="IN";
}

QString argument(const QVariant& value,const CatalogNode& parameter) {
    const auto text=value.toString();
    if (text.size()>4096 || std::any_of(text.cbegin(),text.cend(),[](QChar ch) {
            return ch.category()==QChar::Other_Control;
        })) fail("调试参数必须是单行文本或数字，每项最多 4096 个字符。");
    static const QRegularExpression numeric(R"(\A-?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)\z)");
    const auto type=parameter.detail.section(' ',1).trimmed().section('(',0,0).trimmed().toUpper();
    const QStringList numericTypes{"INTEGER","INT","SMALLINT","BIGINT","TINYINT","NUMERIC",
        "DECIMAL","DOUBLE","DOUBLE PRECISION","FLOAT","REAL","BIT","BOOLEAN"};
    if (numericTypes.contains(type) && !text.isEmpty()) {
        if (!numeric.match(text).hasMatch()) fail("请输入参数 "+parameter.name+" 的有效数值。");
        return text;
    }
    return '"'+QString(text).replace("\"","\"\"")+'"';
}

struct Packet {
    QString tag, text;
    QMap<QString,QString> attributes;
    QVector<Packet> children;
    QString attr(const QString& key) const { return attributes.value(key); }
};

Packet parseElement(QXmlStreamReader& reader, int depth, int& count) {
    if (depth>16 || ++count>4096) fail("Atelier 调试响应超过结构限制。");
    Packet result;
    result.tag=reader.name().toString();
    for (const auto& attribute:reader.attributes())
        result.attributes.insert(attribute.name().toString(),attribute.value().toString());
    while (!reader.atEnd()) {
        const auto token=reader.readNext();
        if (token==QXmlStreamReader::EndElement) return result;
        if (token==QXmlStreamReader::StartElement) result.children<<parseElement(reader,depth+1,count);
        if (token==QXmlStreamReader::Characters) result.text+=reader.text().toString();
        if (token==QXmlStreamReader::DTD || token==QXmlStreamReader::EntityReference ||
            token==QXmlStreamReader::ProcessingInstruction) fail("Atelier 调试响应包含不支持的 XML 声明。");
    }
    fail("Atelier 调试响应 XML 不完整。");
}

Packet parsePacket(const QByteArray& xml) {
    QXmlStreamReader reader(xml);
    Packet result;
    int count=0;
    while (!reader.atEnd()) {
        const auto token=reader.readNext();
        if (token==QXmlStreamReader::StartElement) {
            if (count) fail("Atelier 返回多个调试数据包。");
            result=parseElement(reader,0,count);
        }
        if (token==QXmlStreamReader::DTD || token==QXmlStreamReader::EntityReference ||
            token==QXmlStreamReader::ProcessingInstruction) fail("Atelier 调试响应包含不支持的 XML 声明。");
    }
    if (reader.hasError() || !count) fail("Atelier 调试响应 XML 无效。");
    return result;
}

QString decodedText(const QString& value) {
    const auto decoded=QByteArray::fromBase64Encoding(value.trimmed().toLatin1(),
        QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) fail("Atelier 调试响应文本编码无效。");
    return QString::fromUtf8(decoded.decoded);
}

int number(const QString& value, int minimum, int maximum, const QString& field) {
    bool parsed=false;
    const auto n=value.toInt(&parsed);
    if (!parsed || n<minimum || n>maximum) fail("Atelier 调试响应的 "+field+" 无效。");
    return n;
}

QByteArray cookies(const native::HttpResponse& response) {
    QMap<QByteArray,QByteArray> pairs;
    for (const auto& [name,raw]:response.headers) {
        if (name.compare("Set-Cookie",Qt::CaseInsensitive)!=0) continue;
        const auto value=raw.left(raw.indexOf(';')<0?raw.size():raw.indexOf(';')).trimmed();
        const auto equals=value.indexOf('=');
        if (equals<=0 || value.size()>4096 || value.contains('\r') || value.contains('\n')) continue;
        pairs.insert(value.left(equals),value);
    }
    QByteArray header;
    for (const auto& pair:pairs) {
        if (!header.isEmpty()) header+="; ";
        header+=pair;
    }
    if (header.size()>8192) fail("Atelier 调试会话 Cookie 超过限制。");
    return header;
}

DebugVariable variable(const Packet& packet, int depth=0) {
    DebugVariable result;
    result.name=packet.attr("name");
    result.type=packet.attr("type");
    const auto memberClass=packet.attr("classname");
    if (!memberClass.isEmpty()) result.type+=" "+memberClass;
    result.value=(packet.attr("encoding")=="base64"?decodedText(packet.text):packet.text).left(8192);
    if (result.value=="<UNDEFINED>" || result.type=="uninitialized") {
        result.isNull=true;
        result.value="未定义";
    }
    if (depth<3) for (const auto& child:packet.children)
        if (child.tag=="property") result.children<<variable(child,depth+1);
    return result;
}
}

QVector<QByteArray> AtelierDebugFrames::push(QByteArray bytes) {
    if (bytes.size()>maxPacket || pending_.size()+bytes.size()>2*maxPacket)
        fail("Atelier 调试响应超过读取上限。");
    pending_+=bytes;
    QVector<QByteArray> results;
    for (;;) {
        if (length_==0) {
            const auto pipe=pending_.indexOf('|');
            if (pipe<0) {
                if (pending_.size()>8) fail("Atelier 调试包长度格式无效。");
                return results;
            }
            const auto prefix=pending_.left(pipe);
            if (prefix.isEmpty() || prefix.size()>7 || std::any_of(prefix.cbegin(),prefix.cend(),[](char ch) {
                    return ch<'0' || ch>'9';
                })) fail("Atelier 调试包长度格式无效。");
            length_=prefix.toInt();
            if (length_<4 || length_>maxPacket) fail("Atelier 调试包长度无效。");
            pending_.remove(0,pipe+1);
        }
        if (pending_.size()<length_) return results;
        const auto decoded=QByteArray::fromBase64Encoding(pending_.left(length_),
            QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || decoded.decoded.isEmpty()) fail("Atelier 调试包编码无效。");
        results<<decoded.decoded;
        if (results.size()>128) fail("Atelier 调试响应包含过多数据包。");
        pending_.remove(0,length_);
        length_=0;
    }
}

QString interSystemsDebugInvocation(const SourceDefinition& source,const QVector<QVariant>& args) {
    const auto& metadata=source.creationContext;
    const auto cls=objectName(metadata.value("className").toString(),true);
    const auto member=objectName(metadata.value("memberName").toString(),false);
    if (metadata.value("sourceFormat")!="iris-body")
        fail("只有带可执行 ObjectScript 方法体的 SQL 投影可以启动调试。");
    if (source.parameters.size()>128) fail("例程参数过多。");
    if (std::any_of(source.parameters.cbegin(),source.parameters.cend(),[](const auto& parameter) {
            return parameter.name!="RETURN" && !inputParameter(parameter);
        })) fail("直接调试支持只有输入参数的 ObjectScript 方法。");
    QStringList values;
    const auto inputs=std::count_if(source.parameters.cbegin(),source.parameters.cend(),inputParameter);
    if (args.size()!=inputs) fail("请填写全部 ObjectScript 输入参数。");
    for (const auto& parameter:source.parameters)
        if (inputParameter(parameter)) values<<argument(args.at(values.size()),parameter);
    return "##class("+cls+")."+member+"("+values.join(",")+")";
}

struct InterSystemsDebugger::Impl {
    ConnectionProfile profile;
    DebugSession::Factory factory;
    AtelierConnection atelier;
    QString nameSpace;
    SourceDefinition target;
    QString targetClass,targetMember,targetBody;
    QVector<DebugBreakpoint> installed;
    QVector<int> ids;
    QVector<Packet> packets;
    DebugSnapshot snapshot;
    int transaction=0, sourcePadding=0, selectedFrame=0;
    QByteArray targetUri;
    QString socketError,output;
    bool ready=false,activated=false;
    AtelierDebugFrames frames;
    Cancellation targetCancel;

#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    // Owned last so the socket closes before the Atelier connection releases its SSH tunnel.
    std::unique_ptr<QWebSocket> socket;

    void wait(const Cancellation& cancel, int timeout) {
        QEventLoop loop;
        QTimer timer;
        timer.setInterval(20);
        const QDeadlineTimer deadline(timeout);
        QObject::connect(&timer,&QTimer::timeout,&loop,[&] {
            if (!packets.isEmpty() || !socketError.isEmpty() || cancel->load() ||
                (targetCancel && targetCancel->load()) || deadline.hasExpired())
                loop.quit();
        });
        if (packets.isEmpty() && socketError.isEmpty() && !cancel->load()) {
            timer.start();
            loop.exec();
        }
        if (cancel->load() || (targetCancel && targetCancel->load())) fail("调试操作已停止。");
        if (packets.isEmpty()) {
            if (!socketError.isEmpty()) fail(socketError);
            socketError="等待 Atelier 调试响应超时。";
            fail(socketError);
        }
    }

    void receive(const QByteArray& wire) {
        if (!socketError.isEmpty()) return;
        try {
            for (const auto& xml:frames.push(wire)) {
                auto packet=parsePacket(xml);
                if (packet.tag=="stream" && packet.attr("type")=="stdout") {
                    output+=decodedText(packet.text);
                    if (output.size()>64*1024) output=output.right(64*1024);
                } else if (packet.tag!="notify") {
                    if (packets.size()>=128) fail("Atelier 调试响应队列已满。");
                    packets<<std::move(packet);
                }
            }
        } catch (const std::exception& e) {
            socketError=QString::fromUtf8(e.what());
        }
    }

    void open(const Cancellation& cancel) {
        const auto response=atelier.request("GET","/api/atelier/",{},{},cancel);
        const auto server=atelierReply(response,cancel).value("content").toObject();
        const int api=server.value("api").toInt();
        if (api<1 || api>999 || !server.value("namespaces").toArray().contains(nameSpace))
            fail("Atelier Web Gateway 没有当前连接的 Namespace。");
        const auto version=server.value("version").toString();
        if ((profile.driver==DatabaseKind::Cache && !version.contains("Cache",Qt::CaseInsensitive) &&
            !version.contains("Caché",Qt::CaseInsensitive)) ||
            (profile.driver==DatabaseKind::Iris && !version.contains("IRIS",Qt::CaseInsensitive)))
            fail("Atelier Web Gateway 的数据库产品与当前连接不一致。");
        native::HttpHeaders headers;
        const auto cookie=cookies(response);
        if (!cookie.isEmpty()) headers.append({"Cookie",cookie});
        const auto request=atelier.websocket("/api/atelier/v"+QByteArray::number(api)+"/%25SYS/debug",headers);
        socket=std::make_unique<QWebSocket>();
        socket->setProxy(QNetworkProxy::NoProxy);
        socket->setSslConfiguration(request.sslConfiguration());
        socket->setMaxAllowedIncomingFrameSize(maxPacket);
        socket->setMaxAllowedIncomingMessageSize(maxPacket);
        QObject::connect(socket.get(),&QWebSocket::binaryMessageReceived,socket.get(),
                         [this](const QByteArray& bytes) { receive(bytes); });
        QObject::connect(socket.get(),&QWebSocket::textMessageReceived,socket.get(),
                         [this](const QString& data) { receive(data.toUtf8()); });
        QObject::connect(socket.get(),&QWebSocket::disconnected,socket.get(),[this] {
            socketError="Atelier 调试连接已断开。";
        });
#if QT_VERSION >= QT_VERSION_CHECK(6,5,0)
        auto signal=&QWebSocket::errorOccurred;
#else
        auto signal=qOverload<QAbstractSocket::SocketError>(&QWebSocket::error);
#endif
        QObject::connect(socket.get(),signal,socket.get(),[this] {
            socketError="Atelier WebSocket 连接失败："+socket->errorString();
        });
        socket->open(request);
        wait(cancel,qBound(2,profile.advanced.connectTimeout,60)*1000);
        if (packets.takeFirst().tag!="init") fail("Atelier 未确认调试会话。");
    }

    Packet command(const QByteArray& name,const QByteArray& arguments,const QByteArray& payload,
                   const Cancellation& cancel,int timeout=8000) {
        if (!socket || socket->state()!=QAbstractSocket::ConnectedState)
            fail("Atelier 调试会话已经关闭。");
        if (cancel->load() || (targetCancel && targetCancel->load())) fail("调试操作已停止。");
        const auto id=QByteArray::number(++transaction);
        QByteArray command=name+" -i "+id;
        if (!arguments.isEmpty()) command+=" "+arguments;
        if (!payload.isEmpty()) command+=" -- "+payload.toBase64();
        command+='\n';
        if (command.size()>512*1024 || socket->sendBinaryMessage(command)!=command.size()) {
            socketError="无法发送完整的 Atelier 调试命令。";
            fail(socketError);
        }
        wait(cancel,timeout);
        auto result=packets.takeFirst();
        if (result.tag!="response" || result.attr("command")!=QString::fromLatin1(name) ||
            result.attr("transaction_id")!=QString::fromLatin1(id)) {
            socketError="Atelier 返回意外的调试响应。";
            fail(socketError);
        }
        for (const auto& child:result.children)
            if (child.tag=="error") {
                auto message=child.text;
                for (const auto& part:child.children) if (part.tag=="message") message+=part.text;
                fail(message.trimmed().isEmpty()?QString("Atelier 拒绝调试命令。"):message.trimmed().left(4000));
            }
        return result;
    }

    void feature(const QByteArray& name,const QByteArray& value,const Cancellation& cancel,bool encoded=false) {
        const auto reply=command("feature_set","-n "+name+(encoded?" -v_base64 ":" -v ")+
            (encoded?value.toBase64():value),{},cancel);
        if (reply.attr("feature")!=QString::fromLatin1(name) || reply.attr("success")=="0")
            fail("服务器未启用所需的 Atelier 调试能力。");
    }

    QString readClass(const Cancellation& cancel, const SourceDefinition& source, Database& db,
                      const AtelierRequest& request) {
        // JDBC determines the target. Compare the exact method body in the Web
        // Gateway's XML before executing the corresponding class projection.
        auto definition=source;
        if (profile.driver==DatabaseKind::Iris) {
            const auto metadata=db.executeBound("SELECT TimeCreated,TimeChanged FROM %Dictionary.ClassDefinition WHERE Name=?",
                {source.creationContext.value("className").toString()},{2,65536,8192},cancel);
            if (metadata.cancelled || cancel->load()) fail("操作已停止。");
            if (!metadata.error.isEmpty() || metadata.truncated || metadata.cellTruncated || metadata.rows.size()!=1)
                fail("无法确认 IRIS 类的版本。");
            definition.creationContext["classCreated"]=metadata.rows.front().value(0).toString();
            definition.creationContext["classChanged"]=metadata.rows.front().value(1).toString();
        }
        const auto member=cacheAtelierMember(definition);
        const auto document=readAtelierClass(request,nameSpace,member,cancel);
        return atelierClassMemberXml(document.xml,member);
    }

    SourceDefinition fetchTarget(const CatalogNode& node,const Cancellation& cancel) {
        if (!isRoutineObject(node.kind) || isSystemCatalogNode(profile.driver,node) || profile.readOnly || profile.http.enabled)
            fail("请选择可写连接中的用户 ObjectScript 函数或存储过程。");
        if (profile.interSystemsAtelierPort==0)
            fail("请在连接的高级设置中填写 Atelier 源码 API 端口。");
        auto scoped=scopeDatabase(profile,node);
        scoped.advanced.initialSql.clear();
        nameSpace=scoped.database.toUpper();
        if (nameSpace.isEmpty()) fail("请选择当前例程所属 Namespace。");
        auto db=factory(scoped);
        auto source=readIrisSource(*db,scoped,node,cancel);
        const auto& data=source.creationContext;
        targetClass=objectName(data.value("className").toString(),true);
        targetMember=objectName(data.value("memberName").toString(),false);
        const auto language=data.value("language").toString().toLower();
        if (data.value("sourceFormat")!="iris-body" || source.sql.trimmed().isEmpty() ||
            (!language.isEmpty() && language!="objectscript" && language!="cache"))
            fail("只有包含 ObjectScript 方法体的 SQL 投影可以交互调试。");
        const auto method=db->executeBound("SELECT ClassMethod,CodeMode,Abstract,Private FROM %Dictionary.MethodDefinition WHERE parent=? AND Name=?",
            {targetClass,targetMember},{2,65536,8192},cancel);
        const auto attributes=method.rows.value(0);
        if (method.cancelled || cancel->load()) fail("操作已停止。");
        if (!method.error.isEmpty() || method.truncated || method.cellTruncated || method.rows.size()!=1 ||
            attributes.size()!=4 || !attributes.value(0).toBool() || attributes.value(1).toString()!="code" ||
            attributes.value(2).toBool() || attributes.value(3).toBool())
            fail("此 SQL 投影没有可调试的具体 ObjectScript 类方法。");
        if (!atelier.request) atelier=connectAtelier(scoped);
        const auto exportedBody=normalizedLines(readClass(cancel,source,*db,atelier.request));
        targetBody=normalizedLines(source.sql);
        const auto unpadded=unpaddedBody(targetBody);
        // Exported class XML includes a newline after the opening brace.
        // Convert offsets against the code lines in the editor.
        const auto exportStart=exportedBody.indexOf(unpadded);
        const auto editorStart=targetBody.indexOf(unpadded);
        if (exportStart<0 || editorStart<0) fail("Atelier 与 JDBC 的方法体位置不一致。");
        sourcePadding=int(exportStart)-int(editorStart)-(exportedBody.startsWith('\n')?1:0);
        targetUri="dbgp://|"+QUrl::toPercentEncoding(nameSpace)+"|"+QUrl::toPercentEncoding(targetClass+".cls");
        return source;
    }

    void updateBreakpoints(const QVector<DebugBreakpoint>& markers,const Cancellation& cancel) {
        if (markers.size()>128) fail("Atelier 最多支持 128 个调试断点。");
        const auto matches=[&](const auto& marker) {
            return marker.enabled && marker.key==target.node.key &&
                marker.routine==target.node.object && marker.schema==target.node.schema;
        };
        QVector<DebugBreakpoint> next;
        for (const auto& marker:markers) if (matches(marker)) next<<marker;
        if (next.size()==installed.size() && std::equal(next.cbegin(),next.cend(),installed.cbegin(),
            [](const auto& a,const auto& b) { return a.line==b.line && a.condition==b.condition && a.hitCount==b.hitCount; }))
            return;
        for (int id:ids) command("breakpoint_remove","-d "+QByteArray::number(id),{},cancel);
        ids.clear();
        installed.clear();
        const auto lines=targetBody.count('\n')+1;
        for (const auto& marker:next) {
            const auto offset=marker.line-1+sourcePadding;
            if (offset<0 || marker.line>lines || marker.condition.toUtf8().size()>4096 ||
                marker.hitCount<0 || marker.condition.contains(QChar::Null)) fail("断点超出方法源码范围。");
            const auto expression=marker.condition.toUtf8();
            QByteArray args=expression.isEmpty()?"-t line":"-t conditional";
            args+=" -s enabled -f "+targetUri+" -m "+targetMember.toUtf8()+" -n "+QByteArray::number(offset);
            if (marker.hitCount>0) args+=" -h "+QByteArray::number(marker.hitCount);
            const auto reply=command("breakpoint_set",args,expression,cancel);
            ids<<number(reply.attr("id"),1,std::numeric_limits<int>::max(),"断点 ID");
            installed<<marker;
        }
    }

    void collect(int frame,const QStringList& watches,const Cancellation& cancel) {
        if (watches.size()>128) fail("最多支持 128 个监视变量。");
        const auto stack=command("stack_get",{}, {},cancel).children;
        if (stack.isEmpty() || stack.size()>256)
            fail("Atelier 未返回完整的调试调用栈。");
        snapshot.frames.clear();
        for (const auto& row:stack) {
            if (row.tag!="stack") fail("Atelier 调用栈格式无效。");
            DebugFrame entry;
            entry.index=int(snapshot.frames.size());
            entry.engineFrame=number(row.attr("level"),0,65535,"调用栈层级");
            entry.routine=row.attr("method");
            const auto uri=row.attr("filename");
            const bool same=QUrl::fromPercentEncoding(uri.toUtf8())==
                QUrl::fromPercentEncoding(targetUri) && entry.routine==targetMember;
            if (same) {
                entry.routine=target.node.object;
                entry.schema=target.node.schema;
                entry.key=target.node.key;
                bool valid=false;
                const auto offset=row.attr("methodoffset").toInt(&valid);
                const auto line=offset+1-sourcePadding;
                if (valid && offset>=0 && line>0 && line<=targetBody.count('\n')+1)
                    entry.line=line;
            } else {
                entry.key=uri;
                entry.schema=QUrl::fromPercentEncoding(uri.section('|',1,1).toUtf8());
                if (entry.routine.isEmpty())
                    entry.routine=QUrl::fromPercentEncoding(uri.section('|',2,2).toUtf8());
                entry.line=row.attr("lineno").toInt();
            }
            snapshot.frames<<entry;
        }
        const auto previousFrame=snapshot.selectedFrame;
        const auto previousSource=snapshot.sourceKey;
        selectedFrame=qBound(0,frame,int(snapshot.frames.size()-1));
        snapshot.selectedFrame=selectedFrame;
        snapshot.line=snapshot.frames.front().line;
        snapshot.routine=snapshot.frames.front().routine;
        snapshot.schema=snapshot.frames.front().schema;
        const auto chosen=snapshot.frames.at(selectedFrame);
        snapshot.sourceKey=chosen.key;
        snapshot.source=targetBody;
        if (chosen.key!=target.node.key) {
            const auto uri=chosen.key.toUtf8();
            // Stack URIs are opaque to Quesail; verify grammar before placing
            // one into a command argument.
            static const QRegularExpression uriPattern(R"(\Adbgp://\|[A-Za-z0-9.%_\-]+\|[^\s\x00-\x1F]{1,512}\z)");
            snapshot.source="\n";
            if (uriPattern.match(chosen.key).hasMatch()) {
                try {
                    const auto data=command("source","-f "+uri,{},cancel);
                    snapshot.source=decodedText(data.text);
                } catch (const std::exception&) {
                    if (cancel->load() || !socketError.isEmpty()) throw;
                }
            }
        }
        const auto arg="-d "+QByteArray::number(chosen.engineFrame);
        const auto contexts=command("context_names",arg,{},cancel).children;
        if (contexts.size()>32) fail("Atelier 返回过多变量作用域。");
        const auto old=snapshot.variables;
        snapshot.variables.clear();
        for (const auto& context:contexts) {
            if (context.tag!="context") continue;
            const auto id=number(context.attr("id"),0,65535,"变量作用域");
            if (id>1) continue;
            const auto values=command("context_get",arg+" -c "+QByteArray::number(id),{},cancel).children;
            for (const auto& item:values) {
                if (item.tag!="property") continue;
                auto value=variable(item);
                if (chosen.key==target.node.key) {
                    value.parameter=std::any_of(target.parameters.cbegin(),target.parameters.cend(),
                        [&](const auto& param){return param.name==value.name;});
                }
                if (selectedFrame==previousFrame && chosen.key==previousSource) {
                    const auto same=std::find_if(old.cbegin(),old.cend(),[&](const auto& previous){
                        return previous.name==value.name && previous.type==value.type;
                    });
                    value.changed=same!=old.cend() && same->value!=value.value;
                }
                snapshot.variables<<value;
            }
        }
        snapshot.watches.clear();
        for (const auto& name:watches) {
            const auto found=std::find_if(snapshot.variables.cbegin(),snapshot.variables.cend(),
                [&](const auto& value){return value.name==name.trimmed();});
            if (found!=snapshot.variables.cend()) snapshot.watches<<*found;
            else {
                DebugVariable watch;
                watch.name=name;
                watch.error="当前帧没有该变量。";
                snapshot.watches<<watch;
            }
        }
    }

    void progressed(const Packet& response,const QStringList& watches,const Cancellation& cancel) {
        const auto status=response.attr("status");
        if (status=="stopping" || status=="stopped") {
            snapshot.state=DebugState::Finished;
            snapshot.frames.clear();
            for (auto& value:snapshot.variables) value.stale=true;
            for (auto& value:snapshot.watches) value.stale=true;
            close();
        } else if (status=="break") {
            snapshot.state=DebugState::Paused;
            collect(0,watches,cancel);
        } else fail("Atelier 返回未知运行状态："+status.left(200));
        snapshot.error.clear();
        for (const auto& item:response.children)
            if (!item.attr("exception").isEmpty())
                snapshot.error=item.attr("exception").left(160)+": "+item.text.left(3500);
        snapshot.output=std::exchange(output,{});
    }

    void close() {
        if (socket) {
            // Disconnect handlers before freeing thread-affine state.
            socket->disconnect();
            socket->abort();
            socket.reset();
        }
        atelier={};
        activated=false;
        ready=false;
        packets.clear();
        frames={};
        ids.clear();
        installed.clear();
        transaction=0;
    }
#endif
    QStringList watches;
};

bool interSystemsDebuggerAvailable() {
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    return true;
#else
    return false;
#endif
}

InterSystemsDebugger::InterSystemsDebugger(ConnectionProfile profile,DebugSession::Factory factory)
    : impl_(std::make_unique<Impl>()) {
    impl_->profile=std::move(profile);
    impl_->factory=std::move(factory);
}
InterSystemsDebugger::~InterSystemsDebugger() = default;

DebugCapabilities InterSystemsDebugger::inspect(const CatalogNode& node,const Cancellation& cancel) {
    auto& d=*impl_;
    auto capabilities=debugCapabilities(d.profile.driver,d.profile.serverVersion);
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    d.close();
    d.targetCancel.reset();
    d.output.clear();
    try {
        d.target=d.fetchTarget(node,cancel);
        d.open(cancel);
        d.feature("max_data","8192",cancel);
        d.feature("max_children","32",cancel);
        d.feature("max_depth","2",cancel);
        d.ready=true;
        capabilities.ready=true;
        capabilities.level=DebugLevel::Interactive;
        capabilities.checks<<DebugCheck{"JDBC 源码与 Atelier 调试会话",{}, {},true};
    } catch (const std::exception& e) {
        d.close();
        capabilities.checks<<DebugCheck{"Atelier 调试环境",QString::fromUtf8(e.what()),{},false};
    }
#else
    Q_UNUSED(node);
    Q_UNUSED(cancel);
    capabilities.checks<<DebugCheck{"Atelier 调试环境","当前安装包缺少 Qt WebSockets。",{},false};
#endif
    return capabilities;
}

DebugSnapshot InterSystemsDebugger::start(const DebugStart& start,const QVector<DebugBreakpoint>& breakpoints,
                                         const QStringList& watches,const Cancellation& cancel,
                                         const Cancellation& targetCancel) {
    auto& d=*impl_;
    d.snapshot={};
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    try {
        if (!d.ready || d.activated || start.inContext || !d.socket)
            fail("请先检查 Atelier 调试环境。");
        const auto oldTarget=d.target;
        const auto savedUri=d.targetUri;
        auto fresh=d.fetchTarget(oldTarget.node,cancel);
        if (start.definition.node.kind!=oldTarget.node.kind ||
            start.definition.node.key!=oldTarget.node.key || start.definition.node.schema!=oldTarget.node.schema ||
            start.definition.node.object!=oldTarget.node.object || start.definition.node.database!=oldTarget.node.database ||
            start.definition.sql!=oldTarget.sql || fresh.node.key!=oldTarget.node.key || fresh.sql!=oldTarget.sql ||
            d.targetUri!=savedUri)
            fail("调试目标已变化，请重新读取定义后检查环境。");
        d.target=std::move(fresh);
        d.watches=watches;
        d.targetCancel=targetCancel;
        const auto invocation=interSystemsDebugInvocation(d.target,start.objectScriptArguments);
        if (!d.socketError.isEmpty()) fail(d.socketError);
        d.activated=true;
        d.feature("debug_target",d.nameSpace.toUtf8()+":"+invocation.toUtf8(),cancel,true);
        d.updateBreakpoints(breakpoints,cancel);
        d.progressed(d.command("step_into",{},{},cancel,60000),d.watches,cancel);
    } catch (const std::exception& e) {
        const auto wasRunning=d.activated;
        d.close();
        d.snapshot.state=cancel->load()?DebugState::Stopped:DebugState::Error;
        d.snapshot.error=QString::fromUtf8(e.what());
        if (wasRunning) d.snapshot.output="调试连接已结束，请核对例程可能产生的变更。";
    }
#else
    Q_UNUSED(start);
    Q_UNUSED(breakpoints);
    Q_UNUSED(watches);
    Q_UNUSED(cancel);
    Q_UNUSED(targetCancel);
    d.snapshot.state=DebugState::Error;
    d.snapshot.error="当前安装包缺少 Qt WebSockets。";
#endif
    return d.snapshot;
}

DebugSnapshot InterSystemsDebugger::advance(DebugCommand action,const Cancellation& cancel) {
    auto& d=*impl_;
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    try {
        if (!d.activated || d.snapshot.state!=DebugState::Paused) fail("调试必须处于暂停状态。");
        const auto command=action==DebugCommand::Continue?"run":action==DebugCommand::StepInto?"step_into":
            action==DebugCommand::StepOver?"step_over":"step_out";
        d.progressed(d.command(command,{},{},cancel,60000),d.watches,cancel);
    } catch (const std::exception& e) {
        d.close();
        d.snapshot.state=cancel->load()?DebugState::Stopped:DebugState::Error;
        d.snapshot.error=QString::fromUtf8(e.what());
        for (auto& value:d.snapshot.variables) value.stale=true;
        for (auto& value:d.snapshot.watches) value.stale=true;
    }
#else
    Q_UNUSED(action);
    Q_UNUSED(cancel);
#endif
    return d.snapshot;
}

DebugSnapshot InterSystemsDebugger::refresh(int frame,const QVector<DebugBreakpoint>& markers,
                                           const QStringList& watches,const Cancellation& cancel) {
    auto& d=*impl_;
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    try {
        if (!d.activated || d.snapshot.state!=DebugState::Paused) fail("调试必须处于暂停状态。");
        d.updateBreakpoints(markers,cancel);
        d.watches=watches;
        d.collect(frame,watches,cancel);
        d.snapshot.error.clear();
        d.snapshot.output=std::exchange(d.output,{});
    } catch (const std::exception& e) {
        d.snapshot.error=QString::fromUtf8(e.what());
        if (!d.socketError.isEmpty() || cancel->load()) {
            d.close();
            d.snapshot.state=cancel->load()?DebugState::Stopped:DebugState::Error;
        }
    }
#else
    Q_UNUSED(frame);
    Q_UNUSED(markers);
    Q_UNUSED(watches);
    Q_UNUSED(cancel);
#endif
    return d.snapshot;
}

DebugSnapshot InterSystemsDebugger::stop() {
    auto& d=*impl_;
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    d.snapshot.error.clear();
    if (d.activated && d.socket && d.socketError.isEmpty() && !(d.targetCancel && d.targetCancel->load())) {
        try { d.command("detach",{},{},cancellation(),2000); }
        catch (const std::exception& e) { d.snapshot.error=QString::fromUtf8(e.what()); }
    }
    d.close();
    d.snapshot.output=std::exchange(d.output,{});
#endif
    d.snapshot.state=DebugState::Stopped;
    for (auto& value:d.snapshot.variables) value.stale=true;
    for (auto& value:d.snapshot.watches) value.stale=true;
    return d.snapshot;
}

std::optional<DebugSnapshot> InterSystemsDebugger::heartbeat() {
#ifdef QUESAIL_HAS_ATELIER_WEBSOCKET
    auto& d=*impl_;
    if (d.activated && !d.socketError.isEmpty()) {
        d.snapshot.error=d.socketError;
        d.snapshot.state=DebugState::Error;
        d.close();
        return d.snapshot;
    }
#endif
    return {};
}
}
