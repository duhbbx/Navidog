#pragma once

#include "quesail/types.hpp"

namespace quesail {

struct KafkaCommand {
    enum class Operation { Status, Topics, Partitions, Groups, Lag, Preview, Subscribe, Publish };
    Operation operation = Operation::Status;
    QString topic, group;
    std::optional<QByteArray> key, value;
    int partition = -1;
    qint64 offset = 0;
    int seconds = 5;
    bool latest = false;
};

KafkaCommand parseKafkaCommand(const ConnectionProfile&, const QString&);

}
