#include "quesail/cql_values.hpp"

#include <QHostAddress>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

const QRegularExpression decimal(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
const QRegularExpression uuid(R"(\A[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}\z)");
const QRegularExpression blob(R"(\A0x(?:[0-9a-fA-F]{2})*\z)");
const QRegularExpression duration(R"(\A[+-]?[0-9]+mo[0-9]+d[0-9]+ns\z)");

bool atomicLiteral(const QString& text) {
    return decimal.match(text).hasMatch() || uuid.match(text).hasMatch() || blob.match(text).hasMatch() ||
        duration.match(text).hasMatch() ||
        QStringList{"true","false","null","nan","infinity","-infinity"}.contains(text.toLower());
}

class CollectionLiteral {
public:
    explicit CollectionLiteral(const QString& text) : text_(text) {}

    bool complete() {
        const auto parsed=term(0);
        whitespace();
        return parsed && position_==text_.size();
    }
private:
    void whitespace() {
        while (position_ < text_.size() && text_.at(position_).isSpace()) ++position_;
    }
    bool take(QChar character) {
        whitespace();
        if (position_>=text_.size() || text_.at(position_)!=character) return false;
        ++position_;
        return true;
    }
    bool quoted(QChar quote) {
        if (!take(quote)) return false;
        while (position_<text_.size()) {
            if (text_.at(position_++)!=quote) continue;
            if (position_>=text_.size() || text_.at(position_)!=quote) return true;
            ++position_;
        }
        return false;
    }
    bool term(int depth) {
        whitespace();
        if (depth>16 || position_>=text_.size()) return false;
        const auto head=text_.at(position_);
        if (head=='\'') return quoted(head);
        const auto close=head=='{' ? QChar('}') : head=='[' ? QChar(']') : head=='(' ? QChar(')') : QChar{};
        if (!close.isNull()) {
            ++position_;
            if (take(close)) return true;
            do {
                whitespace();
                if (head=='{' && position_<text_.size() && text_.at(position_)=='"') {
                    if (!quoted('"') || !take(':') || !term(depth+1)) return false;
                } else {
                    if (!term(depth+1)) return false;
                    if (head=='{' && take(':') && !term(depth+1)) return false;
                }
            } while (take(','));
            return take(close);
        }
        const auto start=position_;
        while (position_<text_.size() && !text_.at(position_).isSpace() &&
               !QStringLiteral(",}]:)").contains(text_.at(position_))) ++position_;
        return position_>start && atomicLiteral(text_.mid(start,position_-start));
    }
    const QString& text_;
    qsizetype position_=0;
};
}

QString cqlValueSql(const QVariant& value, const QString& type) {
    if (!value.isValid() || value.isNull()) return "null";
    auto base=type.trimmed().toLower();
    while (base.startsWith("frozen<")) base=base.mid(7);
    base=base.section('<',0,0).remove('>');
    const auto text=value.toString();
    if (value.userType()==QMetaType::QByteArray) {
        if (!base.isEmpty() && base!="blob") fail("此 CQL 二进制类型需要数据库原生导出。");
        return "0x"+QString::fromLatin1(value.toByteArray().toHex());
    }
    if (text.contains(QChar(0)) || text.toUtf8().size()>1024*1024) fail("CQL 值含空字符或超过 1 MiB。");
    if (base=="counter") fail("CQL 计数器不能使用 INSERT 恢复。");
    if (base=="blob") {
        if (!blob.match(text).hasMatch()) fail("CQL BLOB 缓存需要十六进制字节。");
        return text;
    }
    if (base=="uuid" || base=="timeuuid") {
        if (!uuid.match(text).hasMatch()) fail("CQL UUID 缓存格式无效。");
        return text;
    }
    if (base=="boolean" || value.userType()==QMetaType::Bool) {
        const auto spelling=text.toLower();
        if (spelling!="true" && spelling!="false") fail("CQL 布尔值格式无效。");
        return spelling;
    }
    if (base=="duration") {
        if (!duration.match(text).hasMatch()) fail("CQL duration 缓存格式无效。");
        return text;
    }
    static const QSet<QString> numbers{"tinyint","smallint","int","bigint","varint","decimal","double","float"};
    if (numbers.contains(base)) {
        if (!decimal.match(text).hasMatch()) {
            const auto special=text.toLower();
            if (base=="float" || base=="double") {
                if (special=="nan") return "NaN";
                if (special=="inf" || special=="infinity") return "Infinity";
                if (special=="-inf" || special=="-infinity") return "-Infinity";
            }
            fail("CQL 数值缓存格式无效。");
        }
        return text;
    }
    static const QSet<QString> collections{"list","set","map","tuple","udt","vector"};
    if (collections.contains(base)) {
        const auto begin=(base=="list" || base=="vector") ? '[' : base=="tuple" ? '(' : '{';
        if (!text.startsWith(begin) || !CollectionLiteral(text).complete())
            fail("CQL 集合或元组缓存不完整，请重新查询后导出。");
        return text;
    }
    if (base=="inet" && QHostAddress(text).isNull()) fail("CQL inet 地址无效。");
    if (!QStringList{"","ascii","text","varchar","inet","date","time","timestamp"}.contains(base))
        fail("此 CQL 类型需要使用原生数据导出。");
    return "'"+QString(text).replace("'","''")+"'";
}
}
