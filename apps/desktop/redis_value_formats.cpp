#include "redis_value_formats.hpp"

#include <QJsonArray>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#ifdef NAVIDOG_REDIS_ZLIB
#include <zlib.h>
#endif
#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>

namespace navidog::ui {
namespace {
constexpr qsizetype outputLimit = 256 * 1024;

QByteArray decompress([[maybe_unused]] const QByteArray &bytes, [[maybe_unused]] int window) {
#ifdef NAVIDOG_REDIS_ZLIB
    z_stream stream{};
    if (inflateInit2(&stream, window) != Z_OK) throw std::runtime_error("无法初始化解压");
    QByteArray output(outputLimit + 1, '\0');
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(bytes.constData()));
    stream.avail_in = uInt(bytes.size());
    stream.next_out = reinterpret_cast<Bytef *>(output.data());
    stream.avail_out = uInt(output.size());
    const auto status = inflate(&stream, Z_FINISH);
    const auto length = stream.total_out;
    const bool complete = stream.avail_in == 0;
    inflateEnd(&stream);
    if (length > size_t(outputLimit)) throw std::runtime_error("解压值超过 256 KiB 预览上限");
    if (status != Z_STREAM_END || !complete) throw std::runtime_error("压缩格式不匹配或数据不完整");
    output.truncate(length);
    return output;
#else
    throw std::runtime_error("当前构建未包含压缩格式支持");
#endif
}

QString textBytes(const QByteArray &bytes, bool ascii) {
    if (!ascii) {
        const auto text = QString::fromUtf8(bytes);
        if (text.toUtf8() == bytes && !bytes.contains('\0')) return text;
    }
    QString formatted;
    for (const unsigned char byte : bytes) {
        if (byte == '\n' || byte == '\r' || byte == '\t' || (byte >= 32 && byte <= 126))
            formatted += QChar(byte);
        else
            formatted += QStringLiteral("\\x%1").arg(byte, 2, 16, QLatin1Char('0'));
    }
    return formatted;
}

QString byteGrid(const QByteArray &bytes, bool binary) {
    QString output;
    const auto width = binary ? 8 : 16;
    for (qsizetype i = 0; i < bytes.size(); i += width) {
        if (i) output += QLatin1Char('\n');
        output += QStringLiteral("%1  ").arg(i, 8, 16, QLatin1Char('0'));
        const auto row = bytes.mid(i, width);
        if (binary) {
            for (unsigned char byte : row)
                output += QStringLiteral("%1 ").arg(byte, 8, 2, QLatin1Char('0'));
        } else {
            output += QString::fromLatin1(row.toHex(' ')).leftJustified(48, QLatin1Char(' '));
            for (unsigned char byte : row) output += QChar(byte >= 32 && byte <= 126 ? byte : '.');
        }
    }
    return output;
}

QByteArray withoutJavaLongSuffixes(const QByteArray &input) {
    QByteArray result = input;
    bool quoted = false;
    for (qsizetype i = 0; i < input.size(); ++i) {
        const auto ch = input.at(i);
        if (quoted && ch == '\\') { ++i; continue; }
        if (ch == '"') { quoted = !quoted; continue; }
        if (quoted || (ch != 'L' && ch != 'l') || i == 0) continue;

        auto begin = i;
        while (begin > 0 && input.at(begin - 1) >= '0' && input.at(begin - 1) <= '9') --begin;
        if (begin == i) continue;
        if (begin > 0 && input.at(begin - 1) == '-') --begin;
        const auto before = begin == 0 ? ' ' : input.at(begin - 1);
        const auto after = i + 1 == input.size() ? ' ' : input.at(i + 1);
        const auto space = [](char value) {
            return value == ' ' || value == '\t' || value == '\r' || value == '\n';
        };
        if ((space(before) || before == '[' || before == ':' || before == ',') &&
            (space(after) || after == ',' || after == ']' || after == '}'))
            result.data()[i] = ' ';
    }
    return result;
}

std::optional<QJsonValue> parseJsonValue(QByteArray bytes) {
    if (bytes.startsWith("\xef\xbb\xbf")) bytes.remove(0, 3);
    const auto parse = [](const QByteArray &candidate) -> std::optional<QJsonValue> {
        const auto doc = QJsonDocument::fromJson('[' + candidate + ']');
        if (!doc.isArray() || doc.array().size() != 1) return std::nullopt;
        return doc.array().first();
    };
    if (auto value = parse(bytes)) return value;
    const auto normalized = withoutJavaLongSuffixes(bytes);
    return normalized == bytes ? std::nullopt : parse(normalized);
}

QJsonValue readJson(const QByteArray &bytes) {
    auto value = parseJsonValue(bytes);
    if (!value) throw std::runtime_error("内容不是有效的 JSON");
    if (value->isString()) {
        const auto nested = value->toString().trimmed().toUtf8();
        if (nested.startsWith('{') || nested.startsWith('[')) {
            if (auto decoded = parseJsonValue(nested); decoded && (decoded->isObject() || decoded->isArray()))
                return *decoded;
        }
    }
    return *value;
}

QByteArray jsonText(const QJsonValue &json, bool compact = false) {
    const auto style = compact ? QJsonDocument::Compact : QJsonDocument::Indented;
    if (json.isArray()) return QJsonDocument(json.toArray()).toJson(style).trimmed();
    if (json.isObject()) return QJsonDocument(json.toObject()).toJson(style).trimmed();
    const auto wrapped = QJsonDocument(QJsonArray{json}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

QString yamlText(const QJsonValue &value, int depth = 0) {
    if (depth >= 24 || (value.isArray() && value.toArray().isEmpty()) ||
        (value.isObject() && value.toObject().isEmpty()) || (!value.isArray() && !value.isObject()))
        return QString::fromUtf8(jsonText(value, true));
    QStringList lines;
    const QString indent(depth * 2, QLatin1Char(' '));
    const auto append = [&](const QString &prefix, const QJsonValue &child) {
        const auto text = yamlText(child, depth + 1);
        const bool nested = text.startsWith(indent + "  ");
        lines << indent + prefix + (nested ? "\n" : " ") + text;
    };
    if (value.isArray()) {
        for (const auto &child : value.toArray()) append("-", child);
    } else {
        const auto object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            append(QString::fromUtf8(jsonText(QJsonValue(it.key()), true)) + ':', it.value());
    }
    return lines.join('\n');
}

QString xmlText(const QByteArray &bytes) {
    QXmlStreamReader reader(bytes);
    QString output;
    QXmlStreamWriter writer(&output);
    writer.setAutoFormatting(true);
    while (!reader.atEnd()) {
        auto token = reader.readNext();
        if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference)
            throw std::runtime_error("XML 预览不解析 DTD 或外部实体");
        if (token == QXmlStreamReader::Characters && reader.isWhitespace()) continue;
        if (!reader.hasError()) writer.writeCurrentToken(reader);
        if (output.size() > outputLimit * 2) throw std::runtime_error("XML 格式化结果超过预览上限");
    }
    if (reader.hasError()) throw std::runtime_error("内容不是有效的 XML");
    return output;
}

class PackedValue {
public:
    explicit PackedValue(const QByteArray &bytes) : bytes_(bytes) {}

    QByteArray messagePack() {
        const auto value = packed(0);
        if (offset_ != bytes_.size()) invalid();
        return jsonText(value, true);
    }

    QByteArray protobuf() {
        QJsonArray fields;
        while (offset_ < bytes_.size()) {
            if (fields.size() == 2048) invalid();
            const auto tag = varint();
            const auto number = tag >> 3;
            const auto wire = tag & 7;
            if (!number || number > 536870911) invalid();
            QJsonValue value;
            switch (wire) {
            case 0: value = QString::number(varint()); break;
            case 1: value = QString::fromLatin1(take(8).toHex()); break;
            case 2: {
                const auto data = take(varint());
                const auto decoded = QString::fromUtf8(data);
                value = decoded.toUtf8() == data && !data.contains('\0')
                    ? decoded : QStringLiteral("hex:") + QString::fromLatin1(data.toHex());
                break;
            }
            case 5: value = QString::fromLatin1(take(4).toHex()); break;
            default: invalid();
            }
            fields.append(QJsonObject{{"field", int(number)}, {"wire", int(wire)}, {"value", value}});
        }
        return jsonText(fields, true);
    }

    QByteArray php() {
        const auto value = phpValue(0);
        if (offset_ != bytes_.size()) invalid();
        return jsonText(value, true);
    }

    QByteArray java() {
        if (integer(4) != 0xaced0005) invalid();
        QJsonArray result;
        while (offset_ < bytes_.size()) {
            if (result.size() >= 2048) invalid();
            const auto tag = integer(1);
            if (tag == 0x70) result.append(QJsonValue(QJsonValue::Null));
            else if (tag == 0x74 || tag == 0x7c) result.append(javaString(take(integer(tag == 0x74 ? 2 : 8))));
            else if (tag != 0x79) throw std::runtime_error("Java 预览支持字符串和空值，当前记录需要对象描述");
        }
        return jsonText(result.size() == 1 ? result.first() : QJsonValue(result), true);
    }

    QByteArray pickle() {
        QVector<QJsonValue> stack;
        QVector<int> marks;
        QHash<quint64, QJsonValue> memo;
        quint64 nextMemo = 0;
        qsizetype repeatedBytes = 0;
        const auto pop = [&] {
            if (stack.isEmpty()) invalid();
            const auto value = stack.last();
            stack.removeLast();
            return value;
        };
        const auto collect = [&] {
            if (marks.isEmpty() || marks.last() > stack.size()) invalid();
            QVector<QJsonValue> elements = stack.mid(marks.last());
            stack.resize(marks.takeLast());
            return elements;
        };
        const auto list = [](const QVector<QJsonValue> &elements) {
            QJsonArray output;
            for (const auto &entry : elements) output.append(entry);
            return output;
        };
        const auto map = [&](const QVector<QJsonValue> &elements, QJsonObject output = {}) {
            if (elements.size() % 2) invalid();
            for (qsizetype index = 0; index < elements.size(); index += 2) {
                const auto key = elements[index];
                output.insert(key.isString() ? key.toString() : QString::fromUtf8(jsonText(key, true)), elements[index + 1]);
            }
            return output;
        };
        while (offset_ < bytes_.size()) {
            if (++nodes_ > 4096 || marks.size() > 24 || stack.size() > 2048) invalid();
            const auto tag = integer(1);
            switch (tag) {
            case 0x80: if (integer(1) > 5) invalid(); break;
            case 0x95: if (littleEndian(8) > quint64(bytes_.size() - offset_)) invalid(); break;
            case '.':
                if (stack.size() != 1 || offset_ != bytes_.size() || !marks.isEmpty()) invalid();
                return jsonText(pop(), true);
            case '(': marks.append(stack.size()); break;
            case 'N': stack.append(QJsonValue(QJsonValue::Null)); break;
            case 0x88: stack.append(true); break;
            case 0x89: stack.append(false); break;
            case 'K': stack.append(int(integer(1))); break;
            case 'M': stack.append(int(littleEndian(2))); break;
            case 'J': stack.append(int(qint32(littleEndian(4)))); break;
            case 'G': {
                const auto bits = integer(8);
                double number;
                std::memcpy(&number, &bits, sizeof number);
                stack.append(std::isfinite(number) ? QJsonValue(number) : QJsonValue(QString::number(number)));
                break;
            }
            case 'X': case 0x8c: case 0x8d:
                stack.append(QString::fromUtf8(take(littleEndian(tag == 'X' ? 4 : tag == 0x8c ? 1 : 8))));
                break;
            case 'B': case 'C': case 0x8e: case 0x96:
                stack.append(QStringLiteral("base64:") + QString::fromLatin1(
                    take(littleEndian(tag == 'B' ? 4 : tag == 'C' ? 1 : 8)).toBase64()));
                break;
            case ']': case ')': case 0x8f: stack.append(QJsonArray{}); break;
            case '}': stack.append(QJsonObject{}); break;
            case 'l': case 't': case 0x91: stack.append(list(collect())); break;
            case 0x85: case 0x86: case 0x87: {
                QVector<QJsonValue> elements;
                for (quint64 index = 0; index < tag - 0x84; ++index) elements.prepend(pop());
                stack.append(list(elements));
                break;
            }
            case 'd': stack.append(map(collect())); break;
            case 'a': {
                const auto entry = pop();
                auto target = pop();
                if (!target.isArray()) invalid();
                auto array = target.toArray();
                array.append(entry);
                stack.append(array);
                break;
            }
            case 'e': case 0x90: {
                auto elements = collect();
                auto target = pop();
                if (!target.isArray()) invalid();
                auto array = target.toArray();
                for (const auto &entry : elements) array.append(entry);
                stack.append(array);
                break;
            }
            case 's': {
                const auto value = pop();
                const auto key = pop();
                const auto target = pop();
                if (!target.isObject()) invalid();
                stack.append(map({key, value}, target.toObject()));
                break;
            }
            case 'u': {
                const auto elements = collect();
                const auto target = pop();
                if (!target.isObject()) invalid();
                stack.append(map(elements, target.toObject()));
                break;
            }
            case 'q': case 'r': case 0x94: {
                if (stack.isEmpty()) invalid();
                const auto index = tag == 0x94 ? nextMemo++ : littleEndian(tag == 'q' ? 1 : 4);
                // Save scalar memo entries only, so cyclic references cannot expand in a JSON view.
                const auto &value = stack.last();
                if (!value.isArray() && !value.isObject()) memo.insert(index, value);
                break;
            }
            case 'h': case 'j': {
                const auto index = littleEndian(tag == 'h' ? 1 : 4);
                if (!memo.contains(index)) invalid();
                const auto item = memo.value(index);
                repeatedBytes += item.toString().size() * 4;
                if (repeatedBytes > outputLimit) invalid();
                stack.append(item);
                break;
            }
            default: throw std::runtime_error("此 Pickle 指令超出纯数据预览范围");
            }
        }
        invalid();
    }

private:
    [[noreturn]] static void invalid() { throw std::runtime_error("序列化格式不匹配或超出预览上限"); }

    QByteArray take(quint64 count) {
        if (count > quint64(bytes_.size() - offset_)) invalid();
        const auto out = bytes_.mid(offset_, qsizetype(count));
        offset_ += qsizetype(count);
        return out;
    }

    quint64 integer(int width) {
        if (width > bytes_.size() - offset_) invalid();
        quint64 value = 0;
        for (int i = 0; i < width; ++i) value = (value << 8) | quint8(bytes_.at(offset_++));
        return value;
    }

    quint64 littleEndian(int width) {
        if (width > bytes_.size() - offset_) invalid();
        quint64 value = 0;
        for (int i = 0; i < width; ++i) value |= quint64(quint8(bytes_.at(offset_++))) << (i * 8);
        return value;
    }

    QByteArray until(char delimiter) {
        const auto end = bytes_.indexOf(delimiter, offset_);
        if (end < 0) invalid();
        const auto value = take(end - offset_);
        ++offset_;
        return value;
    }

    void expect(char byte) {
        if (integer(1) != quint8(byte)) invalid();
    }

    QJsonValue phpValue(int depth) {
        if (depth > 24 || ++nodes_ > 4096) invalid();
        const auto tag = integer(1);
        if (tag == 'N') { expect(';'); return QJsonValue(QJsonValue::Null); }
        expect(':');
        if (tag == 'b' || tag == 'i' || tag == 'd') {
            const auto token = until(';');
            if (token.size() > 64) invalid();
            if (tag == 'b') {
                if (token != "0" && token != "1") invalid();
                return token == "1";
            }
            bool ok = false;
            if (tag == 'i') {
                const auto number = token.toLongLong(&ok);
                if (!ok) invalid();
                return number <= 9007199254740991LL && number >= -9007199254740991LL
                    ? QJsonValue(double(number)) : QJsonValue(QString::fromLatin1(token));
            }
            const auto number = token.toDouble(&ok);
            if (!ok) return QString::fromLatin1(token);
            return std::isfinite(number) ? QJsonValue(number) : QJsonValue(QString::fromLatin1(token));
        }
        if (tag != 'a' && tag != 's') throw std::runtime_error("此 PHP 记录超出纯数据预览范围");
        bool ok = false;
        const auto count = until(':').toULongLong(&ok);
        if (!ok) invalid();
        if (tag == 's') {
            expect('"');
            const auto value = take(count);
            expect('"');
            expect(';');
            const auto decoded = QString::fromUtf8(value);
            return decoded.toUtf8() == value ? decoded : QStringLiteral("base64:") + QString::fromLatin1(value.toBase64());
        }
        if (count > 2048) invalid();
        expect('{');
        QJsonObject object;
        QJsonArray list;
        bool sequential = true;
        for (quint64 index = 0; index < count; ++index) {
            const auto key = phpValue(depth + 1);
            if (!key.isString() && !key.isDouble()) invalid();
            const auto value = phpValue(depth + 1);
            sequential &= key.isDouble() && key.toDouble() == double(index);
            list.append(value);
            object.insert(key.isString() ? key.toString() : QString::number(key.toDouble(), 'f', 0), value);
        }
        expect('}');
        return sequential ? QJsonValue(list) : QJsonValue(object);
    }

    static QString javaString(const QByteArray &data) {
        QString result;
        qsizetype cursor = 0;
        while (cursor < data.size()) {
            const auto first = quint8(data.at(cursor++));
            if (first < 128) {
                if (!first) invalid();
                result += QChar(first);
                continue;
            }
            const int additional = (first & 0xe0) == 0xc0 ? 1 : (first & 0xf0) == 0xe0 ? 2 : 0;
            if (!additional || additional > data.size() - cursor) invalid();
            quint16 code = first & (additional == 1 ? 0x1f : 0xf);
            for (int index = 0; index < additional; ++index) {
                const auto byte = quint8(data.at(cursor++));
                if ((byte & 0xc0) != 0x80) invalid();
                code = quint16((code << 6) | (byte & 0x3f));
            }
            result += QChar(code);
        }
        return result;
    }

    quint64 varint() {
        quint64 value = 0;
        for (int shift = 0; shift <= 63; shift += 7) {
            const auto byte = integer(1);
            if (shift == 63 && byte > 1) invalid();
            value |= (byte & 0x7f) << shift;
            if (!(byte & 0x80)) return value;
        }
        invalid();
    }

    QJsonValue collection(quint64 count, bool map, int depth) {
        if (count > 2048) invalid();
        QJsonArray result;
        QJsonObject object;
        bool stringKeys = true;
        for (quint64 i = 0; i < count; ++i) {
            auto value = packed(depth + 1);
            if (!map) {
                result.append(value);
                continue;
            }
            auto element = packed(depth + 1);
            stringKeys &= value.isString() && !object.contains(value.toString());
            if (stringKeys) object.insert(value.toString(), element);
            result.append(QJsonArray{value, element});
        }
        if (map && stringKeys) return object;
        return result;
    }

    QJsonValue packed(int depth) {
        if (depth > 24 || ++nodes_ > 4096) invalid();
        const auto code = integer(1);
        if (code <= 0x7f) return int(code);
        if (code >= 0xe0) return int(code) - 256;
        if (code >= 0xa0 && code <= 0xbf) return QString::fromUtf8(take(code & 31));
        if (code >= 0x90 && code <= 0x9f) return collection(code & 15, false, depth);
        if (code >= 0x80 && code <= 0x8f) return collection(code & 15, true, depth);
        if (code == 0xc0) return {};
        if (code == 0xc2 || code == 0xc3) return code == 0xc3;
        if (code >= 0xc4 && code <= 0xc6)
            return QStringLiteral("base64:") + QString::fromLatin1(take(integer(1 << (code - 0xc4))).toBase64());
        if (code == 0xca || code == 0xcb) {
            double number;
            if (code == 0xca) {
                const auto bits = quint32(integer(4));
                float single;
                std::memcpy(&single, &bits, sizeof single);
                number = single;
            } else {
                const auto bits = integer(8);
                std::memcpy(&number, &bits, sizeof number);
            }
            if (!std::isfinite(number)) return QString::number(number);
            return number;
        }
        if (code >= 0xcc && code <= 0xd3) {
            const int width = 1 << ((code - 0xcc) % 4);
            const auto value = integer(width);
            if (code >= 0xd0) {
                const auto signBit = quint64(1) << (width * 8 - 1);
                if (width == 8) {
                    const auto number = (value & signBit) ? -1 - qint64(~value) : qint64(value);
                    return QString::number(number);
                }
                return double(qint64(value ^ signBit) - qint64(signBit));
            }
            if (value > 9007199254740991ULL) return QString::number(value);
            return double(value);
        }
        if (code >= 0xd9 && code <= 0xdb) return QString::fromUtf8(take(integer(1 << (code - 0xd9))));
        if (code >= 0xdc && code <= 0xdf) return collection(integer(code % 2 ? 4 : 2), code >= 0xde, depth);
        invalid();
    }

    const QByteArray &bytes_;
    qsizetype offset_ = 0;
    int nodes_ = 0;
};
}

bool redisCompressionAvailable() {
#ifdef NAVIDOG_REDIS_ZLIB
    return true;
#else
    return false;
#endif
}

RedisValueText formatRedisValue(const QByteArray &raw, RedisDecoding decoding, RedisValueFormat format) {
    try {
        if (raw.size() > outputLimit) throw std::runtime_error("值超过 256 KiB 预览上限");
        auto bytes = raw;
        switch (decoding) {
        case RedisDecoding::None: break;
        case RedisDecoding::Gzip: bytes = decompress(bytes, 31); break;
        case RedisDecoding::Zlib: bytes = decompress(bytes, 15); break;
        case RedisDecoding::Deflate: bytes = decompress(bytes, -15); break;
        case RedisDecoding::Base64: {
            const auto decoded = QByteArray::fromBase64Encoding(bytes, QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) throw std::runtime_error("内容不是有效的 Base64");
            bytes = decoded.decoded;
            break;
        }
        case RedisDecoding::MessagePack: bytes = PackedValue(raw).messagePack(); break;
        case RedisDecoding::Protobuf: bytes = PackedValue(raw).protobuf(); break;
        case RedisDecoding::PhpSerialize: bytes = PackedValue(raw).php(); break;
        case RedisDecoding::Pickle: bytes = PackedValue(raw).pickle(); break;
        case RedisDecoding::JavaSerialized: bytes = PackedValue(raw).java(); break;
        }
        if (bytes.size() > outputLimit) throw std::runtime_error("解码值超过 256 KiB 预览上限");
        switch (format) {
        case RedisValueFormat::Utf8: return {textBytes(bytes, false), {}};
        case RedisValueFormat::Ascii: return {textBytes(bytes, true), {}};
        case RedisValueFormat::Binary: return {byteGrid(bytes, true), {}};
        case RedisValueFormat::Hex: return {byteGrid(bytes, false), {}};
        case RedisValueFormat::Base64: return {QString::fromLatin1(bytes.toBase64()), {}};
        case RedisValueFormat::Xml: return {xmlText(bytes), {}};
        case RedisValueFormat::Yaml: return {yamlText(readJson(bytes)), {}};
        case RedisValueFormat::Json:
            return {QString::fromUtf8(jsonText(readJson(bytes))), {}};
        case RedisValueFormat::UnicodeJson: {
            QString escaped;
            for (const auto ch : QString::fromUtf8(jsonText(readJson(bytes)))) {
                if (ch.unicode() < 128) escaped += ch;
                else escaped += QStringLiteral("\\u%1").arg(int(ch.unicode()), 4, 16, QLatin1Char('0'));
            }
            return {escaped, {}};
        }
        }
    } catch (const std::exception &error) {
        return {{}, QString::fromUtf8(error.what())};
    }
    return {};
}
}
