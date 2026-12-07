#include "quesail/nats_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonDocument>
#include <QRegularExpression>

namespace quesail {
namespace {
using native::fail;

int bounded(const QJsonValue& value,const QString& field,int maximum) {
    const auto number=value.toInt();
    if (number<1 || number>maximum || value.toDouble()!=number)
        fail(field+" 超出允许的整数范围。");
    return number;
}

}

bool natsSubjectMatches(const QByteArray& pattern,const QByteArray& subject) {
    if (pattern.isEmpty() || subject.isEmpty()) return false;
    const auto masks=pattern.split('.'), tokens=subject.split('.');
    for (qsizetype i=0;i<masks.size();++i) {
        if (i>=tokens.size()) return false;
        if (masks.at(i)==">") return i==masks.size()-1;
        if (masks.at(i)!="*" && masks.at(i)!=tokens.at(i)) return false;
    }
    return masks.size()==tokens.size();
}

QByteArray natsMessageGetBody(quint64 sequence,const QByteArray& nextSubject) {
    auto body=QByteArray("{\"seq\":")+QByteArray::number(sequence);
    if (!nextSubject.isEmpty()) {
        auto filter=QJsonDocument(QJsonObject{{"next_by_subj",QString::fromUtf8(nextSubject)}})
            .toJson(QJsonDocument::Compact);
        filter.remove(0,1);
        return body+','+filter;
    }
    return body+'}';
}

std::optional<NatsStoredMessage> parseNatsStoredMessage(const QByteArray& response) {
    // JetStream sequence numbers are unsigned. Preserve their decimal digits
    // before Qt's JSON numeric conversion, which is signed or floating-point.
    static const QRegularExpression sequenceField(R"seq((?<!\\)"seq"\s*:\s*([0-9]{1,20})(?=\s*[,}]))seq");
    auto preserved=QString::fromUtf8(response);
    preserved.replace(sequenceField,QStringLiteral("\"seq\":\"\\1\""));
    const auto doc=QJsonDocument::fromJson(preserved.toUtf8());
    if (!doc.isObject()) fail("JetStream 消息响应无效。");
    const auto object=doc.object();
    if (object.contains("error")) {
        const auto code=object.value("error").toObject().value("err_code").toInt();
        if (code==10037) return {};
        fail(QString("JetStream 消息读取失败（%1）。").arg(code));
    }
    const auto message=object.value("message").toObject();
    bool valid=false;
    const auto sequence=message.value("seq").toString().toULongLong(&valid);
    const auto subject=message.value("subject").toString().toUtf8();
    if (!valid || !sequence || subject.isEmpty() || subject.contains('\0')) fail("JetStream 消息标识无效。");
    const auto decode=[&](const QString& field) -> QByteArray {
        const auto value=message.value(field);
        if (value.isUndefined() || value.isNull()) return {};
        if (!value.isString()) fail("JetStream 消息编码无效。");
        const auto ascii=value.toString().toLatin1();
        const auto decoded=QByteArray::fromBase64Encoding(ascii,QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=value.toString())
            fail("JetStream 消息编码无效。");
        return decoded.decoded;
    };
    return NatsStoredMessage{quint64(sequence),subject,message.value("time").toString().toUtf8(),
        decode("hdrs"),decode("data")};
}

NatsMessageCommand parseNatsMessageCommand(bool readOnly,const QJsonObject& request) {
    using O=NatsMessageCommand::Operation;
    NatsMessageCommand out;
    const auto op=request.value("operation").toString();
    if (op=="publish") out.operation=O::Publish;
    else if (op=="follow") out.operation=O::Follow;
    else if (op!="preview") fail("未知的 JetStream 消息操作。");
    static const QRegularExpression streamName(R"(\A[A-Za-z0-9_-]{1,128}\z)");
    const auto stream=request.value("stream").toString();
    if (!streamName.match(stream).hasMatch()) fail("请输入有效的 JetStream Stream。");
    out.stream=stream.toUtf8();
    QStringList allowed{"operation","stream","subject"};
    if (request.contains("subject")) {
        const auto field=request.value("subject");
        const auto subject=field.toString();
        static const QRegularExpression exact(R"(\A[^\s\p{Cc}.*>]+(?:\.[^\s\p{Cc}.*>]+)*\z)");
        if (!field.isString() || !exact.match(subject).hasMatch() || subject.toUtf8().size()>1024)
            fail("请输入完整的 NATS Subject。");
        out.subject=subject.toUtf8();
    }
    if (out.operation==O::Publish) {
        if (readOnly) fail("此 NATS 连接处于只读模式。");
        if (out.subject.isEmpty() || out.subject.startsWith('$') || out.subject.startsWith("_INBOX."))
            fail("请选择业务消息 Subject。");
        if (request.value("confirm").toString()!=QString::fromUtf8(out.subject))
            fail("请在 confirm 中输入完整的 Subject。");
        allowed<<"confirm"<<"data"<<"data_b64"<<"messageId";
        const auto text=request.value("data"), encoded=request.value("data_b64");
        if (text.isUndefined()==encoded.isUndefined() || (!text.isUndefined() && !text.isString()) ||
            (!encoded.isUndefined() && !encoded.isString())) fail("请提供 data 或 data_b64 字符串。");
        if (encoded.isString()) {
            const auto decoded=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=encoded.toString())
                fail("data_b64 必须是标准 Base64。");
            out.payload=decoded.decoded;
        } else out.payload=text.toString().toUtf8();
        if (out.payload.size()>1024*1024) fail("JetStream 消息不能超过 1 MiB。");
        if (request.contains("messageId")) {
            static const QRegularExpression identifier(R"(\A[A-Za-z0-9_.-]{1,128}\z)");
            const auto value=request.value("messageId").toString();
            if (!identifier.match(value).hasMatch()) fail("请输入有效的发布去重 ID。");
            out.messageId=value.toUtf8();
        }
    } else {
        const bool follow=out.operation==O::Follow;
        allowed<<"sequence"<<"count";
        const auto value=request.value("sequence");
        if (!value.isUndefined()) {
            // Preserve the previous numeric form for exactly representable values.
            const auto text=value.isString()?value.toString():value.toVariant().toString();
            bool valid=false;
            out.sequence=text.toULongLong(&valid);
            if (!valid || out.sequence==0 || QString::number(out.sequence)!=text ||
                (!value.isString() && (!value.isDouble() || out.sequence>9007199254740991ULL)))
                fail("sequence 须为 64 位无符号正整数，大序号使用十进制字符串。");
        }
        if (request.contains("count")) out.count=bounded(request.value("count"),"count",100);
        if (follow) {
            allowed<<"seconds";
            if (request.contains("seconds")) out.seconds=bounded(request.value("seconds"),"seconds",60);
        } else if (request.contains("sequence") && !request.contains("count")) {
            out.count=1;
        }
    }
    for (auto it=request.constBegin();it!=request.constEnd();++it)
        if (!allowed.contains(it.key())) fail("JetStream 消息操作不支持参数 "+it.key()+"。");
    return out;
}

}
