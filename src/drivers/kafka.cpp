#include "navidog/database.hpp"
#include "navidog/kafka_commands.hpp"
#include "collector.hpp"
#include <librdkafka/rdkafka.h>
#include <QDeadlineTimer>
#include <QUuid>

namespace navidog {
namespace {
using native::fail;
using Kafka = std::unique_ptr<rd_kafka_t, decltype(&rd_kafka_destroy)>;
using Event = std::unique_ptr<rd_kafka_event_t, decltype(&rd_kafka_event_destroy)>;
using Queue = std::unique_ptr<rd_kafka_queue_t, decltype(&rd_kafka_queue_destroy)>;
using TopicPartitions = std::unique_ptr<rd_kafka_topic_partition_list_t,
                                        decltype(&rd_kafka_topic_partition_list_destroy)>;

QString error(rd_kafka_resp_err_t code) { return QString::fromUtf8(rd_kafka_err2str(code)); }
void check(rd_kafka_resp_err_t code) { if (code != RD_KAFKA_RESP_ERR_NO_ERROR) fail(error(code)); }

void option(rd_kafka_conf_t *conf, const char *name, const QByteArray &value) {
    char reason[256];
    if (rd_kafka_conf_set(conf,name,value.constData(),reason,sizeof(reason)) != RD_KAFKA_CONF_OK)
        fail(QString("Kafka 配置无效：%1").arg(QString::fromLatin1(name)));
}

enum class ClientMode { Admin, Consume, Produce };

Kafka openKafka(const ConnectionProfile &profile, ClientMode mode, int timeoutMs=0) {
    const bool preview=mode==ClientMode::Consume;
    std::unique_ptr<rd_kafka_conf_t,decltype(&rd_kafka_conf_destroy)> conf(rd_kafka_conf_new(), &rd_kafka_conf_destroy);
    auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
    if (host.contains(':') && !host.startsWith('[')) host = '[' + host + ']';
    option(conf.get(),"bootstrap.servers",(host + ':' + QString::number(profile.transportPort ? profile.transportPort : profile.port)).toUtf8());
    option(conf.get(),"client.id","Navidog");
    option(conf.get(),"socket.timeout.ms",QByteArray::number(profile.advanced.connectTimeout * 1000));
    option(conf.get(),"receive.message.max.bytes","16777216");
    option(conf.get(),"allow.auto.create.topics","false");
    if (profile.user.isEmpty())
        option(conf.get(),"security.protocol",profile.tls ? "SSL" : "PLAINTEXT");
    else {
        option(conf.get(),"security.protocol",profile.tls ? "SASL_SSL" : "SASL_PLAINTEXT");
        option(conf.get(),"sasl.mechanism",profile.kafkaSasl.isEmpty() ? QByteArray("PLAIN") : profile.kafkaSasl.toLatin1());
        option(conf.get(),"sasl.username",profile.user.toUtf8());
        auto credential = profile.password.toUtf8();
        option(conf.get(),"sasl.password",credential);
        credential.fill('\0');
    }
    if (profile.tls) {
        option(conf.get(),"ssl.endpoint.identification.algorithm","https");
        if (!profile.ssl.caFile.isEmpty()) option(conf.get(),"ssl.ca.location",profile.ssl.caFile.toUtf8());
        if (!profile.ssl.certificateFile.isEmpty()) {
            option(conf.get(),"ssl.certificate.location",profile.ssl.certificateFile.toUtf8());
            option(conf.get(),"ssl.key.location",profile.ssl.keyFile.toUtf8());
        }
    }
    if (preview) {
        option(conf.get(),"group.id", ("navidog-preview-" + QUuid::createUuid().toString(QUuid::Id128)).toLatin1());
        option(conf.get(),"enable.auto.commit","false");
        option(conf.get(),"enable.auto.offset.store","false");
        option(conf.get(),"enable.partition.eof","true");
        option(conf.get(),"auto.offset.reset","error");
        option(conf.get(),"fetch.max.bytes","8388608");
        option(conf.get(),"queued.max.messages.kbytes","8192");
    }
    if (mode==ClientMode::Produce) {
        option(conf.get(),"enable.idempotence","true");
        option(conf.get(),"message.timeout.ms",QByteArray::number(timeoutMs));
        option(conf.get(),"message.max.bytes","1049600");
        rd_kafka_conf_set_events(conf.get(),RD_KAFKA_EVENT_DR);
    }
    char reason[256];
    auto *handle = rd_kafka_new(preview ? RD_KAFKA_CONSUMER : RD_KAFKA_PRODUCER,conf.get(),reason,sizeof(reason));
    if (!handle) fail(QString("无法初始化 Kafka 客户端：%1").arg(QString::fromUtf8(reason)));
    conf.release();
    if (preview) rd_kafka_poll_set_consumer(handle);
    return Kafka(handle, &rd_kafka_destroy);
}

QVariant payload(const void *data, size_t size, native::Collector &collector) {
    if (!data) return {};
    const auto take = qMin(size, size_t(collector.limits.maxCellBytes));
    collector.result.cellTruncated |= take < size;
    return QByteArray(static_cast<const char *>(data), int(take));
}

class KafkaDatabase final : public Database {
    ConnectionProfile profile_;
    Kafka admin_;
    int timeoutMs_;

    using Metadata = std::unique_ptr<const rd_kafka_metadata_t,decltype(&rd_kafka_metadata_destroy)>;
    Metadata clusterMetadata(const Cancellation &cancel) const {
        QDeadlineTimer deadline(timeoutMs_);
        const rd_kafka_metadata_t *raw = nullptr;
        while (!cancel->load() && !deadline.hasExpired()) {
            const auto status = rd_kafka_metadata(admin_.get(),1,nullptr,&raw,
                                                  int(qMin<qint64>(400,deadline.remainingTime())));
            if (status == RD_KAFKA_RESP_ERR_NO_ERROR) return Metadata(raw,&rd_kafka_metadata_destroy);
            if (status != RD_KAFKA_RESP_ERR__TIMED_OUT && status != RD_KAFKA_RESP_ERR__TRANSPORT)
                check(status);
        }
        if (!cancel->load()) fail("Kafka 元数据请求超时");
        return Metadata(nullptr,&rd_kafka_metadata_destroy);
    }

    Event await(Queue &queue, const Cancellation &cancel, QDeadlineTimer &deadline) const {
        while (!cancel->load() && !deadline.hasExpired()) {
            Event event(rd_kafka_queue_poll(queue.get(),int(qMin<qint64>(80,deadline.remainingTime()))),&rd_kafka_event_destroy);
            if (!event) continue;
            check(rd_kafka_event_error(event.get()));
            return event;
        }
        if (!cancel->load()) fail("Kafka 管理请求超时");
        return Event(nullptr,&rd_kafka_event_destroy);
    }

    void list(const QString &operation, const QString &topic, native::Collector &c, const Cancellation &cancel) {
        const auto metadata = clusterMetadata(cancel);
        if (!metadata) return;
        if (operation == "status") {
            c.result.columns = QStringList{"Broker","主机","端口"};
            for (int i=0; i<metadata->broker_cnt && !cancel->load(); ++i) {
                const auto &broker = metadata->brokers[i];
                if (!c.add({broker.id,QString::fromUtf8(broker.host),broker.port})) break;
            }
        } else {
            const bool partitions = operation == "partitions";
            c.result.columns = partitions ? QStringList{"Partition","Leader","副本","同步副本"} :
                                             QStringList{"Topic","Partition 数"};
            for (int i=0; i<metadata->topic_cnt && !cancel->load() && !c.result.truncated; ++i) {
                const auto &entry = metadata->topics[i];
                const auto name = QString::fromUtf8(entry.topic);
                if (entry.err || (partitions && name != topic)) continue;
                if (!partitions) { c.add({name,entry.partition_cnt}); continue; }
                for (int part=0; part<entry.partition_cnt && !cancel->load(); ++part) {
                    const auto &data = entry.partitions[part];
                    QStringList replicas, inSync;
                    for (int k=0; k<data.replica_cnt; ++k) replicas << QString::number(data.replicas[k]);
                    for (int k=0; k<data.isr_cnt; ++k) inSync << QString::number(data.isrs[k]);
                    if (!c.add({data.id,data.leader,replicas.join(','),inSync.join(',')})) break;
                }
                return;
            }
            if (partitions && !cancel->load()) fail("Kafka Topic 不存在或没有访问权限");
        }
    }

    void groups(native::Collector &c, const Cancellation &cancel) {
        Queue queue(rd_kafka_queue_new(admin_.get()),&rd_kafka_queue_destroy);
        rd_kafka_ListConsumerGroups(admin_.get(),nullptr,queue.get());
        QDeadlineTimer deadline(timeoutMs_);
        auto event = await(queue,cancel,deadline);
        if (!event) return;
        const auto *result = rd_kafka_event_ListConsumerGroups_result(event.get());
        if (!result) fail("Kafka 消费组响应无效");
        size_t count=0, errors=0;
        const auto listings = rd_kafka_ListConsumerGroups_result_valid(result,&count);
        const auto errorsList = rd_kafka_ListConsumerGroups_result_errors(result,&errors);
        if (errors && !count) fail(QString::fromUtf8(rd_kafka_error_string(errorsList[0])));
        c.result.columns = QStringList{"消费组","状态"};
        for (size_t i=0; i<count && !cancel->load(); ++i)
            if (!c.add({QString::fromUtf8(rd_kafka_ConsumerGroupListing_group_id(listings[i])),
                        QString::fromUtf8(rd_kafka_consumer_group_state_name(rd_kafka_ConsumerGroupListing_state(listings[i])))})) break;
    }

    void lag(const QString &group, native::Collector &c, const Cancellation &cancel) {
        const auto name = group.toUtf8();
        std::unique_ptr<rd_kafka_ListConsumerGroupOffsets_t,decltype(&rd_kafka_ListConsumerGroupOffsets_destroy)> request(
            rd_kafka_ListConsumerGroupOffsets_new(name.constData(),nullptr), &rd_kafka_ListConsumerGroupOffsets_destroy);
        auto *raw = request.get();
        Queue queue(rd_kafka_queue_new(admin_.get()),&rd_kafka_queue_destroy);
        rd_kafka_ListConsumerGroupOffsets(admin_.get(),&raw,1,nullptr,queue.get());
        QDeadlineTimer deadline(timeoutMs_);
        auto event = await(queue,cancel,deadline);
        if (!event) return;
        const auto *result = rd_kafka_event_ListConsumerGroupOffsets_result(event.get());
        if (!result) fail("Kafka 消费组位点响应无效");
        size_t count=0;
        const auto groupResults = rd_kafka_ListConsumerGroupOffsets_result_groups(result,&count);
        if (count != 1) fail("Kafka 未返回指定消费组");
        if (const auto *err=rd_kafka_group_result_error(groupResults[0]); err && rd_kafka_error_code(err))
            fail(QString::fromUtf8(rd_kafka_error_string(err)));
        const auto *parts = rd_kafka_group_result_partitions(groupResults[0]);
        c.result.columns = QStringList{"Topic","Partition","已提交位点","最新位点","积压"};
        if (!parts) return;
        for (int i=0; i<parts->cnt && !cancel->load(); ++i) {
            if (c.result.rows.size() >= c.limits.maxRows) { c.result.truncated=true; break; }
            const auto &part = parts->elems[i];
            if (deadline.hasExpired()) fail("Kafka 位点请求超时");
            int64_t low=0, high=0;
            check(part.err);
            check(rd_kafka_query_watermark_offsets(admin_.get(),part.topic,part.partition,&low,&high,
                                                 int(deadline.remainingTime())));
            if (!c.add({QString::fromUtf8(part.topic),part.partition,QVariant::fromValue<qlonglong>(part.offset),
                        QVariant::fromValue<qlonglong>(high),
                        part.offset < 0 ? QVariant{} : QVariant::fromValue<qlonglong>(qMax<int64_t>(0,high-part.offset))})) break;
        }
    }

    void receive(const KafkaCommand& command, native::Collector& c, const Cancellation& cancel) {
        using O=KafkaCommand::Operation;
        const bool subscribing=command.operation==O::Subscribe;
        auto consumer=openKafka(profile_,ClientMode::Consume);
        const auto topic=command.topic.toUtf8();
        QDeadlineTimer starting(timeoutMs_);
        TopicPartitions selection(rd_kafka_topic_partition_list_new(1),&rd_kafka_topic_partition_list_destroy);
        qint64 previewEnd=0;
        const auto assign=[&](int partition) {
            if (cancel->load()) return;
            if (starting.hasExpired()) fail("Kafka 位点请求超时。");
            int64_t low=0, high=0;
            check(rd_kafka_query_watermark_offsets(consumer.get(),topic.constData(),partition,
                &low,&high,int(starting.remainingTime())));
            const auto offset=subscribing && command.latest ? high :
                subscribing || command.offset<0 ? low : command.offset;
            if (offset<low || offset>high) fail("Kafka 位点超出当前分区保留范围。");
            if (!subscribing && offset==high) return;
            rd_kafka_topic_partition_list_add(selection.get(),topic.constData(),partition)->offset=offset;
            if (!subscribing) previewEnd=high;
        };
        c.result.columns=QStringList{"Partition","Offset","时间戳（毫秒）","键","值"};
        if (subscribing) {
            const auto metadata=clusterMetadata(cancel);
            if (!metadata) return;
            bool found=false;
            for (int idx=0; idx<metadata->topic_cnt && !cancel->load(); ++idx) {
                const auto& entry=metadata->topics[idx];
                if (topic!=entry.topic) continue;
                check(entry.err);
                if (entry.partition_cnt>256) fail("订阅最多支持 256 个分区，请选择分区后按位点读取。");
                found=true;
                for (int part=0; part<entry.partition_cnt; ++part) {
                    check(entry.partitions[part].err);
                    assign(entry.partitions[part].id);
                    if (cancel->load()) return;
                }
                break;
            }
            if (!found) fail("Kafka Topic 不存在或没有访问权限。");
        } else {
            assign(command.partition);
        }
        if (!selection->cnt || cancel->load()) return;
        // Use manual assignment so browsing never joins or advances a real consumer group.
        check(rd_kafka_assign(consumer.get(),selection.get()));
        QDeadlineTimer deadline(subscribing ? command.seconds*1000 : timeoutMs_);
        while (!cancel->load() && !deadline.hasExpired()) {
            std::unique_ptr<rd_kafka_message_t,decltype(&rd_kafka_message_destroy)> message(
                rd_kafka_consumer_poll(consumer.get(),int(qMin<qint64>(80,deadline.remainingTime()))),
                &rd_kafka_message_destroy);
            if (!message) continue;
            if (message->err==RD_KAFKA_RESP_ERR__PARTITION_EOF) {
                if (!subscribing) break;
                continue;
            }
            check(message->err);
            if (!subscribing && message->offset>=previewEnd) break;
            if (!command.key || (message->key && size_t(command.key->size())==message->key_len &&
                QByteArray::fromRawData(static_cast<const char*>(message->key),int(message->key_len))==*command.key)) {
                const auto timestamp=rd_kafka_message_timestamp(message.get(),nullptr);
                if (!c.add({message->partition,QVariant::fromValue<qlonglong>(message->offset),
                    timestamp<0 ? QVariant{} : QVariant::fromValue<qlonglong>(timestamp),
                    payload(message->key,message->key_len,c),payload(message->payload,message->len,c)})) break;
                if (preview_) preview_(c.result);
            }
            if (!subscribing && message->offset+1>=previewEnd) break;
        }
        if (!subscribing && deadline.hasExpired() && !cancel->load()) {
            if (c.result.rows.isEmpty() && !command.key) fail("Kafka 消息预览超时。");
            c.result.truncated=true;
        }
    }

    void publish(const KafkaCommand& command, native::Collector& c, const Cancellation& cancel) {
        if (cancel->load()) return;
        auto producer=openKafka(profile_,ClientMode::Produce,timeoutMs_);
        Queue queue(rd_kafka_queue_get_main(producer.get()),&rd_kafka_queue_destroy);
        const auto topic=command.topic.toUtf8();
        const auto partition=command.partition<0 ? RD_KAFKA_PARTITION_UA : command.partition;
        const auto* key=command.key ? command.key->constData() : nullptr;
        const auto* value=command.value ? command.value->constData() : nullptr;
        const auto keyLength=command.key ? size_t(command.key->size()) : size_t(0);
        const auto valueLength=command.value ? size_t(command.value->size()) : size_t(0);
        if (cancel->load()) return;
        check(rd_kafka_producev(producer.get(),RD_KAFKA_V_TOPIC(topic.constData()),
            RD_KAFKA_V_PARTITION(partition),RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY),
            RD_KAFKA_V_KEY(key,keyLength),
            RD_KAFKA_V_VALUE(const_cast<char*>(value),valueLength),
            RD_KAFKA_V_END));

        // A delivery result distinguishes a definite rejection from an ambiguous timeout.
        const auto report=[&](int wait) {
            Event event(rd_kafka_queue_poll(queue.get(),wait),&rd_kafka_event_destroy);
            if (!event || rd_kafka_event_type(event.get())!=RD_KAFKA_EVENT_DR) return false;
            const auto* message=rd_kafka_event_message_next(event.get());
            if (!message) return false;
            if (message->err) {
                c.result.executionUnknown=rd_kafka_message_status(message)!=RD_KAFKA_MSG_STATUS_NOT_PERSISTED;
                c.result.error=c.result.executionUnknown ? "Kafka 投递结果未知，请核对后再尝试。 "+error(message->err)
                                                         : error(message->err);
            } else {
                c.result.affectedRows=1;
                c.result.columns=QStringList{"Topic","Partition","Offset"};
                c.add({command.topic,message->partition,QVariant::fromValue<qlonglong>(message->offset)});
            }
            return true;
        };
        QDeadlineTimer deadline(timeoutMs_);
        while (!cancel->load() && !deadline.hasExpired())
            if (report(int(qMin<qint64>(80,deadline.remainingTime())))) return;
        rd_kafka_purge(producer.get(),RD_KAFKA_PURGE_F_QUEUE | RD_KAFKA_PURGE_F_INFLIGHT);
        if (report(100)) return;
        c.result.executionUnknown=true;
        c.result.error="Kafka 投递结果未知，请核对后再尝试。";
    }

public:
    explicit KafkaDatabase(const ConnectionProfile &profile)
        : profile_(profile), admin_(openKafka(profile,ClientMode::Admin)),
          timeoutMs_(1000 * qBound(1,profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 10,120)) {
        clusterMetadata(cancellation());
    }
    ~KafkaDatabase() override { profile_.password.fill(QChar(0)); }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }
    // Kafka exposes API versions, not an unambiguous broker product version.
    QString serverVersion() override { return {}; }
    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        try {
            if (!cancel->load()) {
                using O=KafkaCommand::Operation;
                const auto command=parseKafkaCommand(profile_,text);
                switch (command.operation) {
                case O::Status: list("status",{},collector,cancel); break;
                case O::Topics: list("topics",{},collector,cancel); break;
                case O::Partitions: list("partitions",command.topic,collector,cancel); break;
                case O::Groups: groups(collector,cancel); break;
                case O::Lag: lag(command.group,collector,cancel); break;
                case O::Preview:
                case O::Subscribe: receive(command,collector,cancel); break;
                case O::Publish: publish(command,collector,cancel); break;
                }
            }
        } catch (const std::exception &e) {
            if (!cancel->load()) collector.result.error=QString::fromUtf8(e.what());
        }
        collector.result.cancelled=cancel->load() && !collector.result.affectedRows && !collector.result.executionUnknown;
        return collector.result;
    }
};
}

QString kafkaClientVersion() { return QString::fromUtf8(rd_kafka_version_str()); }
std::unique_ptr<Database> connectKafka(const ConnectionProfile &profile) {
    return std::make_unique<KafkaDatabase>(profile);
}
}
