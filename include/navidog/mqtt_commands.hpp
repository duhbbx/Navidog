#pragma once

#include "navidog/types.hpp"

#include <QJsonObject>

namespace navidog {

struct MqttCommand {
    enum class Operation { Info, Topics, Subscribe, Publish };
    Operation operation=Operation::Info;
    QByteArray topic, payload;
    int count=20, seconds=5;
    bool retainedOnly=false, retain=false;
};

struct MqttPublication {
    QByteArray topic, payload;
    quint16 id=0;
    bool duplicate=false, retained=false;
};

MqttCommand parseMqttCommand(bool readOnly,const QJsonObject&);
bool mqttTopicMatches(const QByteArray& filter,const QByteArray& topic);
QByteArray mqttPacket(quint8 header,const QByteArray& body);
QByteArray mqttField(const QByteArray&);
MqttPublication parseMqttPublication(quint8 header,const QByteArray&);

}
