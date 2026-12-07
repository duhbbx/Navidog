#include "quesail/database.hpp"
#include "quesail/rocketmq_commands.hpp"
#include "quesail/json_integer.hpp"
#include "collector.hpp"

#include <QDateTime>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cctype>
#include <tuple>

namespace quesail {
namespace {
using native::fail;
using native::Collector;

// Apache RocketMQ 5.3.2 remoting RequestCode and JSON serialization.
enum class Request : int {
    Send = 10, Messages = 12, ViewMessage = 33, Route = 105, Brokers = 106, Groups = 201,
    QueueOffsets = 202, Topics = 206, GroupOffsets = 208, QueueIndex = 321, TopicConfig = 351
};
constexpr int maxFrame = 8 * 1024 * 1024;
constexpr int maxHeader = 64 * 1024;
constexpr int maxBrokers = 64;

class Cancelled final {};
int waitTime(const QDeadlineTimer &deadline, const Cancellation &token) {
    if (token->load()) throw Cancelled{};
    if (deadline.hasExpired()) fail("RocketMQ 管理请求超时");
    return int(qMin<qint64>(100,deadline.remainingTime()));
}

QByteArray receive(QTcpSocket &socket, int size, const QDeadlineTimer &deadline, const Cancellation &token) {
    QByteArray result;
    result.reserve(size);
    while (result.size() < size) {
        const int wait = waitTime(deadline,token);
        if (socket.bytesAvailable() == 0 && !socket.waitForReadyRead(wait)) {
            if (socket.state() == QAbstractSocket::UnconnectedState) fail("RocketMQ 响应提前结束");
            continue;
        }
        result += socket.read(size-result.size());
    }
    return result;
}

struct Endpoint {
    QString host;
    int port;
};

Endpoint brokerEndpoint(const QString &address) {
    const QUrl url("rocketmq://" + address,QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || url.port() < 1 || url.port() > 65535 ||
        !url.path().isEmpty() || url.hasQuery() || url.hasFragment() || !url.userInfo().isEmpty())
        fail("RocketMQ 返回无效的 Broker 地址");
    return {url.host(),url.port()};
}

struct Frame {
    int protocolVersion;
    QByteArray body;
    int code = 0;
    QJsonObject fields;
    QString remark;
};

Frame request(const Endpoint &endpoint, Request operation, const QJsonObject &fields,
              const QDeadlineTimer &deadline, const Cancellation &token, const QByteArray& payload={},
              bool* submitted=nullptr) {
    QTcpSocket socket;
    socket.setReadBufferSize(maxFrame + 4);
    waitTime(deadline,token);
    QEventLoop connecting;
    QTimer poll;
    poll.setInterval(30);
    QObject::connect(&poll,&QTimer::timeout,&connecting,[&] {
        if (token->load() || deadline.hasExpired()) connecting.quit();
    });
    QObject::connect(&socket,&QAbstractSocket::stateChanged,&connecting,[&](QAbstractSocket::SocketState state) {
        if (state == QAbstractSocket::ConnectedState || state == QAbstractSocket::UnconnectedState) connecting.quit();
    });
    socket.connectToHost(endpoint.host,quint16(endpoint.port));
    if (socket.state() != QAbstractSocket::ConnectedState && socket.state() != QAbstractSocket::UnconnectedState) {
        poll.start();
        connecting.exec(QEventLoop::ExcludeUserInputEvents);
        poll.stop();
    }
    waitTime(deadline,token);
    if (socket.state() != QAbstractSocket::ConnectedState) fail("无法连接 RocketMQ：" + socket.errorString());

    constexpr int opaque = 1; // One request per TCP connection.
    const auto header = QJsonDocument(QJsonObject{
        {"code",int(operation)},{"language","CPP"},{"version",0},{"opaque",opaque},
        {"flag",0},{"serializeTypeCurrentRPC","JSON"},{"extFields",fields}}).toJson(QJsonDocument::Compact);
    QByteArray outbound(8,Qt::Uninitialized);
    qToBigEndian(quint32(header.size()+payload.size()+4),outbound.data());
    qToBigEndian(quint32(header.size()),outbound.data()+4);
    outbound += header;
    outbound += payload;
    const auto written=socket.write(outbound);
    if (submitted && written>0) *submitted=true;
    if (written != outbound.size()) fail("无法发送 RocketMQ 请求");
    while (socket.bytesToWrite() > 0) {
        if (!socket.waitForBytesWritten(waitTime(deadline,token)) && socket.state() == QAbstractSocket::UnconnectedState)
            fail("RocketMQ 已断开连接");
    }

    const auto length = qFromBigEndian<quint32>(receive(socket,4,deadline,token).constData());
    if (length < 5 || length > maxFrame) fail("RocketMQ 响应长度超出限制");
    const auto flag = qFromBigEndian<quint32>(receive(socket,4,deadline,token).constData());
    const auto headerLength = flag & 0x00ffffff;
    if ((flag >> 24) != 0 || headerLength == 0 || headerLength >= length - 3 || headerLength > maxHeader)
        fail("RocketMQ 响应头格式无效");
    const auto response = QJsonDocument::fromJson(receive(socket,int(headerLength),deadline,token)).object();
    if (response.value("opaque").toInt(-1) != opaque || (response.value("flag").toInt() & 1) == 0)
        fail("RocketMQ 响应与请求不匹配");
    const int code = response.value("code").toInt(-1);
    if (operation==Request::Messages && code==22)
        return {response.value("version").toInt(-1),{},code,{},{}};
    if (code<0) fail("RocketMQ 响应缺少状态码。");
    const auto remark=response.value("remark").toString().left(512);
    if (code!=0 && operation!=Request::Send)
        fail(QString("RocketMQ 管理请求失败（%1）%2").arg(code).arg(remark));
    return {response.value("version").toInt(-1),receive(socket,int(length-4-headerLength),deadline,token),
        code,response.value("extFields").toObject(),remark};
}

// Fastjson writes map keys as JSON tokens instead of strings for Broker IDs
// and MessageQueue records. Convert only keys before using Qt's JSON parser.
QByteArray normalizedJson(const QByteArray &data) {
    struct Container { char end; bool key; };
    QVector<Container> containers;
    QByteArray json;
    json.reserve(data.size());
    const auto blank = [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); };
    const auto quotedEnd = [&](int start) {
        for (int i = start + 1; i < data.size(); ++i) {
            if (data.at(i) == '"') return i + 1;
            if (data.at(i) == '\\') ++i;
        }
        fail("RocketMQ 返回未闭合的 JSON 字符串");
    };
    for (int index = 0; index < data.size();) {
        const char ch = data.at(index);
        if (!containers.isEmpty() && containers.last().key && !blank(ch) && ch != '}') {
            containers.last().key = false;
            if (ch != '"') {
                const int start = index;
                if (ch == '{') {
                    int depth = 0;
                    do {
                        const char keyChar = data.at(index);
                        if (keyChar == '{') ++depth;
                        if (keyChar == '}') --depth;
                        index = keyChar == '"' ? quotedEnd(index) : index + 1;
                    } while (depth > 0 && index < data.size());
                    if (depth != 0) fail("RocketMQ 返回未闭合的队列标识");
                } else {
                    while (index < data.size() && data.at(index) >= '0' && data.at(index) <= '9') ++index;
                    if (index == start) fail("RocketMQ 返回未知的目录字段");
                }
                const auto escaped = QJsonDocument(QJsonArray{QString::fromUtf8(data.mid(start,index-start))}).toJson(QJsonDocument::Compact);
                json += escaped.mid(1,escaped.size()-2);
                continue;
            }
        }
        if (ch == '"') {
            const auto end = quotedEnd(index);
            json += data.mid(index,end-index);
            index = end;
            continue;
        }
        if (ch == '{' || ch == '[') {
            if (containers.size() >= 48) fail("RocketMQ 目录层级超出限制");
            containers << Container{ch == '{' ? '}' : ']',ch == '{'};
        } else if (ch == '}' || ch == ']') {
            if (containers.isEmpty() || containers.last().end != ch) fail("RocketMQ 目录格式无效");
            containers.removeLast();
        } else if (ch == ',' && !containers.isEmpty()) {
            containers.last().key = containers.last().end == '}';
        }
        json += ch;
        ++index;
    }
    if (json.size() > 2 * maxFrame) fail("RocketMQ 目录解码超出限制");
    return json;
}

QJsonObject bodyJson(const Frame &frame) {
    const auto document = QJsonDocument::fromJson(normalizedJson(frame.body));
    if (!document.isObject()) fail("RocketMQ 返回的目录不是有效的 JSON 对象");
    return document.object();
}

bool resourceName(const QString &value) {
    static const QRegularExpression name(R"(^[%A-Za-z0-9_+|-]{1,127}$)");
    return name.match(value).hasMatch();
}

QString boundText(const QString &text, Collector &output) {
    const auto limit = output.limits.maxCellBytes/2;
    output.result.cellTruncated |= text.size() > limit;
    return text.left(limit);
}

struct Broker {
    QString name, cluster, address;
};
QVector<Broker> brokerList(const QJsonObject &root) {
    QVector<Broker> brokers;
    const auto addresses = root.value("brokerAddrTable").toObject();
    if (addresses.size() > maxBrokers) fail("RocketMQ 可浏览的 Broker 数量超出限制");
    for (auto it = addresses.constBegin(); it != addresses.constEnd(); ++it) {
        const auto broker = it.value().toObject();
        const auto address = broker.value("brokerAddrs").toObject().value("0").toString();
        if (!address.isEmpty())
            brokers << Broker{it.key(),broker.value("cluster").toString(),address};
    }
    return brokers;
}

class MessageRecord {
    QByteArrayView data_;
    qsizetype position_ = 0;
public:
    explicit MessageRecord(QByteArrayView data):data_(data) {}
    QByteArrayView take(qsizetype size) {
        if (size < 0 || size > data_.size()-position_) fail("RocketMQ 消息记录长度无效");
        const auto value = data_.sliced(position_,size);
        position_ += size;
        return value;
    }
    quint8 byte() { return quint8(take(1)[0]); }
    quint16 shortInt() { return qFromBigEndian<quint16>(take(2).data()); }
    quint32 integer() { return qFromBigEndian<quint32>(take(4).data()); }
    quint64 longInt() { return qFromBigEndian<quint64>(take(8).data()); }
    bool empty() const { return position_ == data_.size(); }
};

void readMessages(const QByteArray &bytes, const QString &topic, const QString &key, Collector &output,
                  const Cancellation &cancel, int expectedQueue=-1, qint64 minimumOffset=0, qint64 endOffset=0) {
    MessageRecord body(bytes);
    while (!body.empty() && !cancel->load() && !output.result.truncated) {
        const auto size = body.integer();
        if (size < 4) fail("RocketMQ 消息大小无效");
        MessageRecord message(body.take(size-4));
        const auto magic = qint32(message.integer());
        if (magic != -626843481 && magic != -626843477) fail("RocketMQ 消息编码版本无效");
        message.take(4); // Body CRC from the commit-log record.
        const auto queue = message.integer();
        message.take(4); // Message flags.
        const auto offset = message.longInt();
        const auto physical = message.take(8);
        const auto flags = message.integer();
        message.take(8 + ((flags & (1 << 4)) ? 20 : 8)); // Creation time and host.
        const auto timestamp = message.longInt();
        const auto storeHost = message.take((flags & (1 << 5)) ? 20 : 8);
        message.take(12); // Retry count and transaction offset.
        const auto payload = message.take(message.integer());
        const auto namedTopic = QString::fromUtf8(message.take(magic == -626843481 ? message.byte() : message.shortInt()));
        const auto properties = message.take(message.shortInt());
        if (!message.empty()) fail("RocketMQ 消息包含未识别的尾部字段");

        QStringList keys;
        QString tags;
        for (const auto &property : properties.toByteArray().split(char(2))) {
            const auto separator = property.indexOf(char(1));
            if (separator <= 0) continue;
            const auto name = property.left(separator);
            if (name == "KEYS") keys = QString::fromUtf8(property.mid(separator+1)).split(' ',Qt::SkipEmptyParts);
            if (name == "TAGS") tags = QString::fromUtf8(property.mid(separator+1));
        }
        if (namedTopic!=topic || (expectedQueue>=0 && (queue!=quint32(expectedQueue) ||
            offset<quint64(minimumOffset) || offset>=quint64(endOffset)))) continue;
        if (!key.isEmpty() && !keys.contains(key)) continue; // The key index matches a hash.
        const auto id = (storeHost.toByteArray() + physical.toByteArray()).toHex().toUpper();
        const auto displayed = payload.first(qMin(payload.size(),qsizetype(output.limits.maxCellBytes)));
        output.result.cellTruncated |= displayed.size() != payload.size();
        QString encoding = "raw";
        if (flags & 1) {
            const auto method = (flags >> 8) & 7;
            encoding = method == 1 ? "lz4" : method == 2 ? "zstd" : (method == 0 || method == 3) ? "zlib" : "compressed";
        }
        output.add({boundText(QString::fromLatin1(id),output),boundText(namedTopic,output),queue,
                    QVariant::fromValue<qulonglong>(offset),QVariant::fromValue<qulonglong>(timestamp),
                    boundText(tags,output),encoding,displayed.toByteArray()});
    }
}

class RocketMqDatabase final : public Database {
    Endpoint server_;
    int timeoutMs_;
    int protocolVersion_;
    bool readOnly_;

    QJsonObject admin(Request code, const QJsonObject &fields, const QDeadlineTimer &deadline, const Cancellation &cancel) const {
        return bodyJson(request(server_,code,fields,deadline,cancel));
    }

    void topicQueues(const QString &topic, Collector &out, const QDeadlineTimer &deadline, const Cancellation &cancel) const {
        out.result.columns = QStringList{"Broker","读队列","写队列","权限"};
        const auto route = admin(Request::Route,{{"topic",topic}},deadline,cancel);
        for (const auto &entry : route.value("queueDatas").toArray()) {
            const auto data = entry.toObject();
            if (cancel->load() || !out.add({boundText(data.value("brokerName").toString(),out),
                                         data.value("readQueueNums").toInt(),data.value("writeQueueNums").toInt(),
                                         data.value("perm").toInt()})) break;
        }
    }

    QVector<Broker> topicBrokers(const QString &topic, const QDeadlineTimer &deadline, const Cancellation &cancel) const {
        const auto route = admin(Request::Route,{{"topic",topic}},deadline,cancel);
        const auto entries = route.value("brokerDatas").toArray();
        if (entries.size() > maxBrokers) fail("RocketMQ 可浏览的 Broker 数量超出限制");
        QVector<Broker> brokers;
        for (const auto &entry : entries) {
            const auto data = entry.toObject();
            const auto address = data.value("brokerAddrs").toObject().value("0").toString();
            if (!address.isEmpty()) brokers << Broker{data.value("brokerName").toString(),data.value("cluster").toString(),address};
        }
        return brokers;
    }

    void offsets(const Broker &broker, const QString &topic, const QString &group, Collector &out,
                 const QDeadlineTimer &deadline, const Cancellation &cancel) const {
        QJsonObject fields;
        if (!topic.isEmpty()) fields.insert("topic",topic);
        if (!group.isEmpty()) fields.insert("consumerGroup",group);
        const auto code = group.isEmpty() ? Request::QueueOffsets : Request::GroupOffsets;
        const auto result = bodyJson(request(brokerEndpoint(broker.address),code,fields,deadline,cancel));
        const auto queueOffsets = result.value("offsetTable").toObject();
        for (auto it = queueOffsets.constBegin(); it != queueOffsets.constEnd() && !cancel->load(); ++it) {
            const auto queue = QJsonDocument::fromJson(it.key().toUtf8()).object();
            const auto id = queue.value("queueId").toInt(-1);
            if (id < 0) fail("RocketMQ 返回无效的队列编号");
            const auto data = it.value().toObject();
            const auto queueTopic = queue.value("topic").toString();
            if (queueTopic.isEmpty()) fail("RocketMQ 队列缺少 Topic");
            QVector<QVariant> row{boundText(broker.name,out),boundText(queueTopic,out),id};
            if (group.isEmpty()) {
                row << data.value("minOffset").toInteger() << data.value("maxOffset").toInteger();
            } else {
                const auto stored = data.value("consumerOffset").toInteger();
                const auto head = data.value("brokerOffset").toInteger();
                if (stored < 0 || head < 0) fail("RocketMQ 返回无效的消息位点");
                row << stored << head << qMax<qint64>(0,head-stored);
            }
            if (!out.add(std::move(row))) break;
        }
    }

    Broker commandBroker(const RocketMqMessageCommand& command,bool write,const QDeadlineTimer& deadline,
                         const Cancellation& cancel) const {
        const auto route=admin(Request::Route,{{"topic",command.topic}},deadline,cancel);
        int count=0;
        for (const auto& value:route.value("queueDatas").toArray()) {
            const auto queue=value.toObject();
            if (queue.value("brokerName").toString()!=command.broker) continue;
            if (++count>1 || command.queue>=queue.value(write?"writeQueueNums":"readQueueNums").toInt(0) ||
                (queue.value("perm").toInt()&(write?2:4))==0)
                fail("RocketMQ 队列已变化或缺少所需权限，请刷新目录。");
        }
        if (count!=1) fail("RocketMQ Topic 未在此 Broker 上注册。");
        const auto brokers=route.value("brokerDatas").toArray();
        if (brokers.size()>maxBrokers) fail("RocketMQ Broker 数量超出限制。");
        for (const auto& entry:brokers) {
            const auto broker=entry.toObject();
            if (broker.value("brokerName").toString()!=command.broker) continue;
            const auto address=broker.value("brokerAddrs").toObject().value("0").toString();
            if (!address.isEmpty()) return {command.broker,broker.value("cluster").toString(),address};
        }
        fail("RocketMQ 主 Broker 不可用。");
    }

    void publish(const RocketMqMessageCommand& command,Collector& out,const QDeadlineTimer& deadline,
                 const Cancellation& cancel) const {
        const auto broker=commandBroker(command,true,deadline,cancel);
        const auto endpoint=brokerEndpoint(broker.address);
        const auto topic=bodyJson(request(endpoint,Request::TopicConfig,{{"topic",command.topic},{"lo","true"}},deadline,cancel));
        const auto attributes=topic.value("attributes").toObject();
        const auto type=attributes.value("message.type").toString("NORMAL");
        if (topic.value("topicName").toString()!=command.topic || topic.value("order").toBool() ||
            (type!="NORMAL" && type!="MIXED") || !topic.value("mappingDetail").toObject().isEmpty() ||
            command.queue>=topic.value("writeQueueNums").toInt())
            fail("请选择本 Broker 上支持普通消息的现有队列。");

        const auto messageId=QUuid::createUuid().toString(QUuid::Id128).toUpper();
        QString properties;
        const auto property=[&](const QString& name,const QString& value) {
            if (!value.isEmpty()) properties+=name+QChar(1)+value+QChar(2);
        };
        property("UNIQ_KEY",messageId);
        property("KEYS",command.key);
        property("TAGS",command.tag);
        property("WAIT","true");
        // A per-request nonexistent default topic disables broker-side auto creation.
        const QJsonObject fields{{"topic",command.topic},{"producerGroup","Quesail"},
            {"defaultTopic","QUESAIL_NO_AUTOCREATE_"+messageId},{"defaultTopicQueueNums","0"},
            {"queueId",QString::number(command.queue)},{"sysFlag","0"},{"flag","0"},
            {"bornTimestamp",QString::number(QDateTime::currentMSecsSinceEpoch())},{"properties",properties},
            {"reconsumeTimes","0"},{"unitMode","false"},{"batch","false"},{"bname",command.broker}};
        bool submitted=false;
        try {
            const auto reply=request(endpoint,Request::Send,fields,deadline,cancel,command.payload,&submitted);
            const auto storedId=reply.fields.value("msgId").toString();
            bool validOffset=false,validQueue=false;
            const auto offset=reply.fields.value("queueOffset").toString().toLongLong(&validOffset);
            const auto queue=reply.fields.value("queueId").toString().toInt(&validQueue);
            if (reply.code!=0) {
                if (reply.code==13 || reply.code==16 || reply.code==17 || reply.code==29) submitted=false;
                fail(QString("RocketMQ 发布返回状态 %1。 %2").arg(reply.code).arg(reply.remark));
            }
            if (storedId.isEmpty() || !validOffset || offset<0 || !validQueue || queue!=command.queue)
                fail("RocketMQ 未返回完整的投递确认。");
            out.result.columns=QStringList{"Topic","Broker","队列","位点","消息 ID","客户端消息 ID"};
            out.result.affectedRows=1;
            out.add({boundText(command.topic,out),boundText(broker.name,out),queue,offset,
                boundText(storedId,out),boundText(messageId,out)});
        } catch (const Cancelled&) {
            if (!submitted) throw;
            out.result.executionUnknown=true;
            out.result.error="RocketMQ 投递结果未知，请核对后再尝试。客户端消息 ID "+messageId;
        } catch (const std::exception& exception) {
            if (!submitted) throw;
            out.result.executionUnknown=true;
            out.result.error="RocketMQ 投递结果未知，请核对后再尝试。客户端消息 ID "+messageId+
                "。"+QString::fromUtf8(exception.what());
        }
    }

    void consumeQueue(const RocketMqMessageCommand& command,Collector& out,const QDeadlineTimer& deadline,
                      const Cancellation& cancel) {
        using O=RocketMqMessageCommand::Operation;
        const auto broker=commandBroker(command,false,deadline,cancel);
        const auto endpoint=brokerEndpoint(broker.address);
        const auto config=bodyJson(request(endpoint,Request::TopicConfig,{{"topic",command.topic},{"lo","true"}},deadline,cancel));
        if (config.value("topicName").toString()!=command.topic || !config.value("mappingDetail").toObject().isEmpty() ||
            command.queue>=config.value("readQueueNums").toInt() ||
            config.value("attributes").toObject().value("queue.type").toString("SimpleCQ")!="SimpleCQ")
            fail("此入口需要可读取的本地 RocketMQ 队列。");
        const auto range=[&](const QDeadlineTimer& timeout) {
            const auto stats=bodyJson(request(endpoint,Request::QueueOffsets,{{"topic",command.topic}},timeout,cancel));
            const auto offsets=stats.value("offsetTable").toObject();
            for (auto it=offsets.constBegin();it!=offsets.constEnd();++it) {
                const auto queue=QJsonDocument::fromJson(it.key().toUtf8()).object();
                if (queue.value("topic").toString()!=command.topic || queue.value("queueId").toInt(-1)!=command.queue ||
                    queue.value("brokerName").toString()!=command.broker) continue;
                const auto low=jsonInteger(it.value().toObject().value("minOffset"),-1);
                const auto high=jsonInteger(it.value().toObject().value("maxOffset"),-1);
                if (low>=0 && high>=low) return std::pair{low,high};
            }
            fail("RocketMQ 未返回此队列的有效位点范围。");
        };
        out.result.columns=QStringList{"消息 ID","Topic","队列","位点","存储时间 (ms)","标签","编码","消息体"};
        auto [low,high]=range(deadline);
        auto offset=command.latest?high:command.offset<0?low:command.offset;
        const bool follow=command.operation==O::Follow;
        const int count=qMin(command.count,out.limits.maxRows);
        int examined=0;
        QDeadlineTimer polling(follow?command.seconds*1000:deadline.remainingTime());
        while (!cancel->load() && examined<count && !out.result.truncated) {
            if (offset<low || offset>high) fail("RocketMQ 位点超出当前队列保留范围。");
            if (offset<high) {
                const auto requested=qMin<qint64>(count-examined,high-offset);
                const auto entries=bodyJson(request(endpoint,Request::QueueIndex,{{"topic",command.topic},
                    {"queueId",QString::number(command.queue)},{"index",QString::number(offset)},
                    {"count",QString::number(requested)}},polling,cancel));
                if (!entries.value("queueData").isArray()) fail("RocketMQ 未返回队列索引。");
                const auto records=entries.value("queueData").toArray();
                if (records.size()>requested) fail("RocketMQ 返回过多队列索引。");
                if (records.isEmpty()) {
                    out.result.truncated=true;
                    break;
                }
                for (const auto& value:records) {
                    if (cancel->load() || out.result.truncated) break;
                    const auto row=value.toObject();
                    const auto physical=jsonInteger(row.value("physicOffset"),-1);
                    const auto size=row.value("physicSize").toInt(-1);
                    if (physical<0 || size<4 || size>maxFrame) fail("RocketMQ 队列索引包含无效的消息位置。");
                    const auto frame=request(endpoint,Request::ViewMessage,
                        {{"offset",QString::number(physical)},{"topic",command.topic}},polling,cancel);
                    const auto before=out.result.rows.size();
                    readMessages(frame.body,command.topic,command.key,out,cancel,command.queue,offset,offset+requested);
                    if (preview_ && out.result.rows.size()>before) preview_(out.result);
                    ++examined;
                }
                offset+=requested;
                continue;
            }
            if (!follow || polling.remainingTime()<450) break;
            // Follow the queue's own offsets without registering a consumer group.
            QEventLoop wait;
            QTimer wake;
            wake.setInterval(50);
            int ticks=0;
            QObject::connect(&wake,&QTimer::timeout,&wait,[&] {
                if (cancel->load() || ++ticks==5) wait.quit();
            });
            wake.start();
            wait.exec(QEventLoop::ExcludeUserInputEvents);
            if (cancel->load() || polling.remainingTime()<150) break;
            std::tie(low,high)=range(polling);
        }
        if (examined>=count && (offset<high || follow)) out.result.truncated=true;
    }


public:
    explicit RocketMqDatabase(const ConnectionProfile &profile)
        :server_{profile.host,profile.port},timeoutMs_(profile.advanced.connectTimeout * 1000),
          protocolVersion_(request(server_,Request::Brokers,{},QDeadlineTimer(timeoutMs_),cancellation()).protocolVersion),
          readOnly_(profile.readOnly) {}

    QStringList tables() override { return {}; }
    QString serverVersion() override {
        return protocolVersion_ == 477 ? QString("RocketMQ 5.3.2") : QString("RocketMQ Remoting %1").arg(protocolVersion_);
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QueryResult execute(const QString &command, QueryLimits limits, const Cancellation &cancel) override {
        Collector out(limits);
        QDeadlineTimer deadline(timeoutMs_);
        try {
            QJsonParseError error;
            const auto input = command.toUtf8();
            if (input.size()>256*1024) fail("RocketMQ 命令过长。");
            const auto operation=QJsonDocument::fromJson(input,&error).object();
            const auto op=operation.value("op").toString();
            if (op=="publish" || op=="preview" || op=="follow") {
                const auto message=parseRocketMqMessageCommand(readOnly_,operation);
                if (message.operation==RocketMqMessageCommand::Operation::Publish) publish(message,out,deadline,cancel);
                else consumeQueue(message,out,deadline,cancel);
                out.result.cancelled|=cancel->load() && !out.result.executionUnknown && !out.result.affectedRows;
                return std::move(out.result);
            }
            if (input.size()>4096) fail("RocketMQ 管理命令过长。");
            const auto topic = operation.value("topic").toString();
            const auto group = operation.value("group").toString();
            if ((!topic.isEmpty() && !resourceName(topic)) || (!group.isEmpty() && !resourceName(group)))
                fail("RocketMQ Topic 或消费组名称无效");
            if (op == "topics") {
                out.result.columns = QStringList{"Topic"};
                const auto topics = admin(Request::Topics,{},deadline,cancel);
                for (const auto &name : topics.value("topicList").toArray())
                    if (cancel->load() || !out.add({boundText(name.toString(),out)})) break;
            } else if (op == "queues" && !topic.isEmpty()) {
                topicQueues(topic,out,deadline,cancel);
            } else if (op == "messages" && !topic.isEmpty()) {
                const auto key = operation.value("key").toString();
                if (key.isEmpty() || key.size() > 255 || key.contains(QRegularExpression("[\\s\\p{Cc}]")))
                    fail("请填写单个 RocketMQ 消息 Key");
                const auto brokers = topicBrokers(topic,deadline,cancel);
                const QJsonObject fields{{"topic",topic},{"key",key},{"maxNum",QString::number(qMin(64,limits.maxRows+1))},
                                         {"beginTimestamp","0"},{"endTimestamp",QString::number(QDateTime::currentMSecsSinceEpoch())}};
                out.result.columns = QStringList{"消息 ID","Topic","队列","位点","存储时间 (ms)","标签","编码","消息体"};
                for (const auto &broker : brokers) {
                    if (out.result.truncated || cancel->load()) break;
                    const auto frame = request(brokerEndpoint(broker.address),Request::Messages,fields,deadline,cancel);
                    readMessages(frame.body,topic,key,out,cancel);
                }
            } else if (op == "status" || op == "groups" || (op == "offsets" && (!topic.isEmpty() || !group.isEmpty()))) {
                const auto brokers = op == "offsets" && !topic.isEmpty() ? topicBrokers(topic,deadline,cancel) :
                    brokerList(admin(Request::Brokers,{},deadline,cancel));
                if (op == "status") out.result.columns = QStringList{"Broker","集群","地址"};
                else if (op == "groups") out.result.columns = QStringList{"消费组","Broker","可消费","重试队列"};
                else if (group.isEmpty()) out.result.columns = QStringList{"Broker","Topic","队列","最早位点","最新位点"};
                else out.result.columns = QStringList{"Broker","Topic","队列","已提交位点","最新位点","积压"};
                for (const auto &broker : brokers) {
                    if (cancel->load() || out.result.truncated) break;
                    if (op == "status") {
                        out.add({boundText(broker.name,out),boundText(broker.cluster,out),boundText(broker.address,out)});
                    } else if (op == "groups") {
                        const auto result = bodyJson(request(brokerEndpoint(broker.address),Request::Groups,{},deadline,cancel));
                        const auto groups = result.value("subscriptionGroupTable").toObject();
                        for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
                            const auto data = it.value().toObject();
                            if (cancel->load() || !out.add({boundText(it.key(),out),boundText(broker.name,out),
                                data.value("consumeEnable").toBool(),data.value("retryQueueNums").toInt()})) break;
                        }
                    } else {
                        offsets(broker,topic,group,out,deadline,cancel);
                    }
                }
            } else {
                fail(R"(请输入 RocketMQ 命令，例如 {"op":"topics"}；消息操作请从 Topic 的队列菜单进入。)");
            }
        } catch (const Cancelled &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        out.result.cancelled |= cancel->load();
        return std::move(out.result);
    }
};
}

std::unique_ptr<Database> connectRocketMq(const ConnectionProfile &profile) {
    return std::make_unique<RocketMqDatabase>(profile);
}
}
