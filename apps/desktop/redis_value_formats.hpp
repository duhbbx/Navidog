#pragma once

#include <QByteArray>
#include <QString>

namespace quesail::ui {
enum class RedisDecoding { None, Gzip, Zlib, Deflate, Base64, MessagePack, Protobuf, PhpSerialize, Pickle, JavaSerialized };
enum class RedisValueFormat { Utf8, Ascii, Binary, Json, UnicodeJson, Yaml, Xml, Hex, Base64 };

struct RedisValueText {
    QString text;
    QString error;
};

bool redisCompressionAvailable();
RedisValueText formatRedisValue(const QByteArray &, RedisDecoding, RedisValueFormat);
}
