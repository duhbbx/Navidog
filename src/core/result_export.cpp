#include "quesail/intersystems.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/questdb.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "quesail/result_export.hpp"
#include "quesail/vector_service.hpp"
#include "jdbc_catalog.hpp"
#include "ignite3_objects.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/cql_values.hpp"
#include "quesail/table_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include <algorithm>
#include <QBuffer>
#include <QDateTime>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <cmath>
#include <stdexcept>
namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message){throw std::runtime_error(message.toStdString());}
QString text(const QVariant& value){return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value.toString();}
QString literal(const QVariant& value,DatabaseKind kind){if(!value.isValid() || value.isNull())return "NULL";if(value.userType()==QMetaType::QByteArray){auto bytes=value.toByteArray();auto hex=QString::fromLatin1(bytes.toHex());if(usesPostgresResultValues(kind))return "decode('"+hex+"','hex')";if(kind==DatabaseKind::SQLServer || kind==DatabaseKind::Dameng)return "0x"+hex;if(usesOracleSql(kind) || kind==DatabaseKind::YashanDb){if(bytes.size()>2000)fail("Oracle SQL 导出二进制单元格超过 2000 字节，请使用 JSON / CSV 或数据库原生导出");return "HEXTORAW('"+hex+"')";}return "X'"+hex+"'";}
    if(value.userType()==QMetaType::Bool)return usesPostgresResultValues(kind)?(value.toBool()?"TRUE":"FALSE"):(value.toBool()?"1":"0");if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::UInt || value.userType()==QMetaType::ULongLong)return value.toString();if(value.userType()==QMetaType::Double){if(!std::isfinite(value.toDouble()))fail("SQL 导出不支持非有限浮点数");return QString::number(value.toDouble(),'g',17);}auto s=value.toString();if(s.contains(QChar(0)))fail("SQL 文本中含空字符，请使用二进制 / JSON 导出");if(quesail::isMySqlFamily(kind))return "CONVERT(X'"+QString::fromLatin1(s.toUtf8().toHex())+"' USING utf8mb4)";if((usesOracleSql(kind) || kind==DatabaseKind::YashanDb) && s.toUtf8().size()>4000)fail("Oracle SQL 导出文本单元格超过 4000 字节，请使用 JSON / CSV 或数据库原生导出");if(usesPostgresResultValues(kind))s.replace("\\","\\\\");s.replace("'","''");return (usesPostgresResultValues(kind)?"E'":kind==DatabaseKind::SQLServer?"N'":"'")+s+"'";}
QString informixInsertValue(const QVariant& value, const QString& columnType) {
    if (!value.isValid() || value.isNull()) return "NULL";
    TableColumn column;
    column.type=columnType;
    if (!informixScalarColumn(column) || value.userType()==QMetaType::QByteArray)
        fail("Informix 缓存 SQL 导出只支持可以无损还原的标量字段。");
    const auto scalar=value.toString();
    const auto type=columnType.section('(',0,0).simplified().toUpper();
    if (type=="BOOLEAN") {
        if (QStringList{"true","t","1"}.contains(scalar.toLower())) return "'t'";
        if (QStringList{"false","f","0"}.contains(scalar.toLower())) return "'f'";
        fail("无法还原 Informix BOOLEAN 值。");
    }
    if (type=="DATE") {
        const auto date=QDate::fromString(scalar,Qt::ISODate);
        if (!date.isValid()) fail("无法还原 Informix DATE 值。");
        return QString("MDY(%1,%2,%3)").arg(date.month()).arg(date.day()).arg(date.year());
    }
    if (type.startsWith("DATETIME")) {
        static const QRegularExpression dateTime(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2})[ T]([0-9]{2}:[0-9]{2}:[0-9]{2})(?:\.([0-9]{1,5}))?\z)");
        const auto parts = dateTime.match(scalar);
        if (!parts.hasMatch() || !QDate::fromString(parts.captured(1),Qt::ISODate).isValid() ||
            !QTime::fromString(parts.captured(2),Qt::ISODate).isValid()) fail("无法无损还原 Informix DATETIME 值。");
        const auto fraction=parts.captured(3);
        return "DATETIME("+parts.captured(1)+" "+parts.captured(2)+(fraction.isEmpty() ?
            ") YEAR TO SECOND" : "."+fraction+") YEAR TO FRACTION("+QString::number(fraction.size())+")");
    }
    if (!type.contains("CHAR")) {
        static const QRegularExpression number(R"(\A[+-]?[0-9]+(?:\.[0-9]+)?(?:[Ee][+-]?[0-9]+)?\z)");
        if (!number.match(scalar).hasMatch()) fail("无法还原 Informix 数值。");
        return scalar;
    }
    return literal(value,DatabaseKind::Informix);
}
QString sqliteInsertValue(const QVariant& value) {
    constexpr auto driver = DatabaseKind::SQLite;
    if (value.userType() == QMetaType::QByteArray)
        return "X'" + QString::fromLatin1(value.toByteArray().toHex()) + "'";
    if (!value.isValid() || value.isNull()) return "NULL";
    if (value.userType() == QMetaType::Float || value.userType() == QMetaType::Double) {
        const auto numeric = value.toDouble();
        if (std::isinf(numeric)) return numeric < 0 ? "-9.0e999" : "9.0e999";
        if (std::isnan(numeric)) return "NULL";
        auto spelling = QString::number(numeric, 'g', 17);
        if (!spelling.contains('.') && !spelling.contains('e')) spelling += ".0";
        return spelling;
    }
    const auto text = value.toString();
    if (text.contains(QChar(0)))
        return "CAST(X'" + QString::fromLatin1(text.toUtf8().toHex()) + "' AS TEXT)";
    return literal(value, driver);
}
QString oracleString(QString value) {
    if (value.contains(QChar(0))) fail("Oracle SQL 文本含空字符，请使用 JSON 导出");
    value.replace("'", "''");
    return "'" + value + "'";
}

QString embeddedJdbcInsertValue(const QVariant& value,const QString& type,DatabaseKind driver) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto spelling=type.simplified().toUpper();
    const auto base=spelling.section('(',0,0).trimmed();
    const auto scalar=value.toString();
    if (base=="BOOLEAN" || value.userType()==QMetaType::Bool) {
        const auto boolean=scalar.toUpper();
        if (boolean=="TRUE" || boolean=="1") return "TRUE";
        if (boolean=="FALSE" || boolean=="0") return "FALSE";
        fail("无法还原布尔缓存值。");
    }
    static const QSet<QString> numbers{"TINYINT","SMALLINT","INTEGER","INT","BIGINT","DECIMAL","DEC","NUMERIC",
        "DOUBLE","DOUBLE PRECISION","REAL","FLOAT"};
    if (numbers.contains(base)) {
        static const QRegularExpression numeric(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?\z)");
        if (!numeric.match(scalar).hasMatch()) fail("无法精确还原数值缓存。");
        return scalar;
    }
    if (QStringList{"DATE","TIME","TIMESTAMP","TIME WITH TIME ZONE","TIMESTAMP WITH TIME ZONE","TIMESTAMP WITH LOCAL TIME ZONE"}.contains(base)) {
        static const QRegularExpression temporal(R"(\A(?:DATE|(?:TIME|TIMESTAMP)(?:\([0-9]{1,2}\))?(?: WITH (?:LOCAL )?TIME ZONE)?)\z)");
        if (!temporal.match(spelling).hasMatch()) fail("无法验证日期时间字段类型。");
        if (driver==DatabaseKind::Ignite3) {
            if (!ignite3SqlTemporalPrecisionSupported(spelling))
                fail("Ignite 3 SQL 导出会截断亚毫秒日期时间，请使用原生记录 API。");
            auto timestamp=scalar;
            if (timestamp.size()>10 && timestamp[10]=='T') timestamp[10]=' ';
            if (timestamp.endsWith('Z')) timestamp.chop(1);
            static const QRegularExpression trailingZeroes(R"((\.\d{3})0+\z)");
            timestamp.replace(trailingZeroes,QStringLiteral("\\1"));
            static const QRegularExpression subMilliseconds(R"(\.\d{4,}\z)");
            if (subMilliseconds.match(timestamp).hasMatch()) fail("Ignite 3 SQL 导出只支持毫秒时间精度。");
            auto target=spelling;
            if (target.startsWith("TIMESTAMP") && !target.contains('(')) target.insert(9,"(3)");
            if (target=="TIME") target="TIME(3)";
            return "CAST("+literal(timestamp,driver)+" AS "+target+")";
        }
        return "CAST("+literal(scalar,driver)+" AS "+spelling+")";
    }
    if ((driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) && base=="UUID")
        return "CAST("+literal(scalar,driver)+" AS UUID)";
    if (driver==DatabaseKind::Ignite3 && (base=="PERIOD" || base=="DURATION"))
        fail("Ignite 3 区间缓存值请使用 CSV 或 JSON 导出。");
    if (spelling.contains("ARRAY") || spelling.contains("OBJECT") || spelling.startsWith("ROW") ||
        spelling=="XML") fail("SQL 导出需要能精确还原的标量字段。");
    return literal(value,driver);
}

QString db2InsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto driver = DatabaseKind::Db2;
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type = spelling.trimmed().toUpper();
    const auto base = type.section('(',0,0).trimmed();
    if (value.userType() == QMetaType::QByteArray) {
        const auto bytes = value.toByteArray();
        if (bytes.size() > 16336) fail("Db2 二进制字面量超过 16,336 字节，请使用 CSV 或 JSON。");
        const auto expression = QString(type.endsWith("FOR BIT DATA") ? "X'" : "BX'") +
            QString::fromLatin1(bytes.toHex()) + "'";
        return base == "BLOB" ? "BLOB("+expression+")" : expression;
    }
    const auto text = value.toString();
    if (text.toUtf8().size() > 32672) fail("Db2 文本字面量超过 32,672 字节，请使用 CSV 或 JSON。");
    if (base == "BOOLEAN" || value.userType()==QMetaType::Bool) {
        const auto boolean = text.toUpper();
        if (boolean=="TRUE" || boolean=="1") return "TRUE";
        if (boolean=="FALSE" || boolean=="0") return "FALSE";
        fail("Db2 BOOLEAN 缓存格式无效。");
    }
    if (base == "DECFLOAT") return "DECFLOAT("+literal(text,driver)+", 34)";
    if (base == "XML") return "XMLPARSE(DOCUMENT "+literal(text,driver)+" PRESERVE WHITESPACE)";
    static const QSet<QString> numeric{"SMALLINT","INTEGER","INT","BIGINT","DECIMAL","DEC","NUMERIC","DOUBLE","REAL","FLOAT"};
    if (numeric.contains(base)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (!number.match(text).hasMatch()) fail("Db2 数字缓存无法生成精确 SQL。");
        return text;
    }
    return literal(value,driver);
}

QString mysqlInsertValue(const QVariant& value, const QString& spelling, DatabaseKind kind) {
    if (!value.isValid() || value.isNull()) return "NULL";
    auto type = spelling.trimmed().toUpper().section('(', 0, 0).trimmed();
    if (type.endsWith(" UNSIGNED")) type.chop(9);
    static const QSet<QString> numeric{"TINYINT","SMALLINT","MEDIUMINT","INT","INTEGER","BIGINT",
        "DECIMAL","NUMERIC","FLOAT","DOUBLE","REAL","YEAR"};
    if (numeric.contains(type)) {
        if (value.userType() == QMetaType::Double) return literal(value, kind);
        const auto digits = value.toString();
        static const QRegularExpression number(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
        if (!number.match(digits).hasMatch()) fail("数字缓存格式无法生成精确 SQL");
        return digits;
    }
    if (type == "BIT" && value.userType() == QMetaType::QByteArray) {
        const auto bytes = value.toByteArray();
        if (bytes.isEmpty() || bytes.size() > 8) fail("BIT 缓存格式无效");
        return "0x" + QString::fromLatin1(bytes.toHex());
    }
    if (type == "GEOMETRY") {
        if (value.userType() != QMetaType::QByteArray) fail("空间数据需要完整的二进制缓存");
        const auto bytes = value.toByteArray();
        if (bytes.size() < 9 || bytes[4] != 1) fail("空间数据的 WKB 格式无效");
        const auto srid = qFromLittleEndian<quint32>(bytes.constData());
        const auto wkb = QString::fromLatin1(bytes.mid(4).toHex());
        const auto order = srid != 0 && usesStandardMySqlDialect(kind)
            ? QString(" /*!80012 , 'axis-order=long-lat' */") : QString{};
        return QString("ST_GeomFromWKB(X'%1', %2%3)").arg(wkb, QString::number(srid), order);
    }
    return literal(value, kind);
}

QString postgresInsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto kind = DatabaseKind::PostgreSQL;
    if (!value.isValid() || value.isNull()) return "NULL";
    auto type = spelling.trimmed().toLower().section('(', 0, 0).trimmed();
    // PostgreSQL JDBC reports native type aliases instead of format_type().
    if (type=="int2") type="smallint";
    else if (type=="int4") type="integer";
    else if (type=="int8") type="bigint";
    else if (type=="float4") type="real";
    else if (type=="float8") type="double precision";
    else if (type=="bool") type="boolean";
    static const QSet<QString> numeric{"smallint","integer","bigint","numeric","decimal","real","double precision","oid"};
    static const QRegularExpression digits(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
    if (numeric.contains(type)) {
        const auto number = value.toString();
        if (digits.match(number).hasMatch()) {
            if (type == "real" || type == "double precision")
                return literal(number, kind) + "::" + type;
            return number;
        }
        if ((type == "real" || type == "double precision" || type == "numeric") &&
            QStringList{"NaN","Infinity","-Infinity"}.contains(number))
            return literal(number, kind) + "::" + type;
        fail("PostgreSQL 数字缓存格式无法生成精确 SQL。");
    }
    if (type == "boolean") {
        const auto boolean = value.toString().toLower();
        if (boolean == "t" || boolean == "true" || boolean == "1") return "TRUE";
        if (boolean == "f" || boolean == "false" || boolean == "0") return "FALSE";
        fail("PostgreSQL boolean 缓存格式无效。");
    }
    if (type == "money") fail("money 缓存受来源地区格式影响，请在查询中转为 numeric 后导出。");
    return literal(value, kind);
}

QString duckDbInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type=spelling.simplified().toUpper();
    if (type=="BLOB" && value.userType()==QMetaType::QByteArray)
        return "from_hex('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    const auto content=value.toString();
    if (type=="VARCHAR")
        return "decode(from_hex('"+QString::fromLatin1(content.toUtf8().toHex())+"'))";
    static const QSet<QString> scalars{"BOOLEAN","TINYINT","SMALLINT","INTEGER","BIGINT","UTINYINT","USMALLINT","UINTEGER","UBIGINT",
        "HUGEINT","UHUGEINT","FLOAT","DOUBLE","DATE","TIME","TIME WITH TIME ZONE","TIMESTAMP","TIMESTAMP_S",
        "TIMESTAMP_MS","TIMESTAMP_NS","TIMESTAMP WITH TIME ZONE","INTERVAL"};
    static const QRegularExpression decimal(R"(^DECIMAL\([0-9]{1,2},[0-9]{1,2}\)$)");
    if ((!scalars.contains(type) && !decimal.match(type).hasMatch()) || value.userType()==QMetaType::QByteArray ||
        content.contains(QChar::Null)) fail("此 DuckDB 缓存字段需要显式转换为可导出类型。");
    return "CAST("+literal(content,DatabaseKind::DuckDb)+" AS "+type+")";
}

QString sqlServerInsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto kind = DatabaseKind::SQLServer;
    auto type = spelling.trimmed().section('(', 0, 0).trimmed().toUpper();
    if (type=="BOOLEAN") type="BIT";
    if (type == "ROWVERSION" || type == "TIMESTAMP")
        fail("SQL Server 自动生成 rowversion，请在导出 SQL 前从结果中移除此列。");
    if (!value.isValid() || value.isNull()) return "NULL";
    static const QSet<QString> exact{"TINYINT","SMALLINT","INT","INTEGER","BIGINT","DEC","DECIMAL","NUMERIC","MONEY","SMALLMONEY"};
    static const QSet<QString> approx{"FLOAT","REAL"};
    static const QRegularExpression fixed(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)\z)");
    static const QRegularExpression scientific(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
    const auto data = value.toString();
    if (exact.contains(type) || approx.contains(type)) {
        if (approx.contains(type) && value.userType() == QMetaType::Double) return literal(value, kind);
        if (!(exact.contains(type) ? fixed : scientific).match(data).hasMatch())
            fail("SQL Server 数字缓存格式无法生成精确 SQL。");
        return approx.contains(type) ? "CONVERT(" + type + ", " + literal(data, kind) + ")" : data;
    }
    if (type == "BIT") {
        if (data == "1" || data.compare("true", Qt::CaseInsensitive) == 0) return "1";
        if (data == "0" || data.compare("false", Qt::CaseInsensitive) == 0) return "0";
        fail("SQL Server BIT 缓存格式无效。");
    }
    if (type == "GEOMETRY" || type == "GEOGRAPHY" || type == "HIERARCHYID") {
        if (value.userType() != QMetaType::QByteArray) fail("SQL Server 专用类型需要完整的二进制缓存。");
        return "CONVERT(" + type + ", " + literal(value, kind) + ")";
    }
    if (value.userType() == QMetaType::QByteArray) {
        if (type == "BINARY" || type == "VARBINARY" || type == "IMAGE")
            return literal(value, kind);
        fail("SQL Server 未知二进制类型无法生成可还原的 INSERT。");
    }
    static const QSet<QString> dateTimes{"DATETIME","SMALLDATETIME","DATETIME2","DATETIMEOFFSET"};
    if (dateTimes.contains(type) || type == "DATE" || type == "TIME") {
        static const QRegularExpression date(R"(\A[0-9]{4}-[0-9]{2}-[0-9]{2}\z)");
        static const QRegularExpression time(R"(\A[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,7})?\z)");
        static const QRegularExpression dateTime(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2})[ T]([0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,7})?)(?: ?([+-][0-9]{2}:[0-9]{2}|Z))?\z)");
        auto iso = data.trimmed();
        if (dateTimes.contains(type)) {
            const auto match = dateTime.match(iso);
            if (!match.hasMatch() || match.captured(3).isEmpty() == (type == "DATETIMEOFFSET"))
                fail("SQL Server 日期时间缓存格式无效。");
            iso = match.captured(1) + 'T' + match.captured(2) + match.captured(3);
        } else if (!(type == "DATE" ? date : time).match(iso).hasMatch()) {
            fail("SQL Server 日期或时间缓存格式无效。");
        }
        auto castType = type;
        if (type == "DATETIME2" || type == "DATETIMEOFFSET" || type == "TIME") castType += "(7)";
        return "CONVERT(" + castType + ", " + literal(iso, kind) + ", 126)";
    }
    if (type == "SQL_VARIANT" || type.startsWith("ODBC TYPE ") || type.isEmpty())
        fail("SQL Server 缓存缺少可还原的原生字段类型。");
    // Encode control characters without placing SQL client batch markers on new lines.
    if (data.contains('\n') || data.contains('\r') || data.contains(QChar(0))) {
        QByteArray utf16(data.size() * 2, Qt::Uninitialized);
        for (qsizetype i = 0; i < data.size(); ++i)
            qToLittleEndian<quint16>(data.at(i).unicode(), utf16.data() + 2 * i);
        return "CONVERT(nvarchar(max), 0x" + QString::fromLatin1(utf16.toHex()) + ")";
    }
    return literal(value, kind);
}

QString databricksInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    if (value.userType()==QMetaType::QByteArray)
        return "UNHEX('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    const auto type=spelling.trimmed().toUpper();
    const auto base=type.section('(',0,0).trimmed();
    const auto text=value.toString();
    if (base=="BOOLEAN" || value.userType()==QMetaType::Bool) {
        if (text.compare("true",Qt::CaseInsensitive)==0 || text=="1") return "TRUE";
        if (text.compare("false",Qt::CaseInsensitive)==0 || text=="0") return "FALSE";
        fail("Databricks 布尔缓存格式无效。");
    }
    if (base=="BINARY" || base=="VARBINARY") {
        static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
        if (!hex.match(text).hasMatch()) fail("Databricks 二进制缓存需要十六进制值。");
        return "UNHEX("+databricksLiteral(text)+")";
    }
    const auto str=[&] {return "DECODE(UNHEX('"+QString::fromLatin1(text.toUtf8().toHex())+"'),'UTF-8')";};
    if (QStringList{"BYTE","SHORT","INT","INTEGER","LONG","BIGINT","TINYINT","SMALLINT","REAL","FLOAT","DOUBLE","DECIMAL","NUMERIC"}.contains(base)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (number.match(text).hasMatch()) return text;
        if ((base=="DOUBLE" || base=="FLOAT" || base=="REAL") &&
            QStringList{"NAN","INFINITY","-INFINITY"}.contains(text.toUpper()))
            return "CAST("+databricksLiteral(text)+" AS DOUBLE)";
        fail("Databricks 数值缓存格式无效。");
    }
    if (base=="DATE" || base=="TIMESTAMP" || base=="TIMESTAMP_NTZ" || base=="TIMESTAMP_LTZ")
        return "CAST("+str()+" AS "+base+")";
    if (base=="VARIANT") return "PARSE_JSON("+str()+")";
    if (base.startsWith("ARRAY") || base.startsWith("MAP") || base.startsWith("STRUCT")) {
        if (!type.contains('<') || QJsonDocument::fromJson(text.toUtf8()).isNull())
            fail("复合字段需要完整的 JSON 值和类型，请使用表导出。");
        return "FROM_JSON("+str()+","+databricksLiteral(spelling)+")";
    }
    if (value.userType()==QMetaType::Double || value.userType()==QMetaType::LongLong ||
        value.userType()==QMetaType::Int || value.userType()==QMetaType::ULongLong || value.userType()==QMetaType::UInt)
        return literal(value,DatabaseKind::DatabricksSql);
    return str();
}

QString snowflakeInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type=spelling.trimmed().section('(',0,0).trimmed().toUpper();
    if (value.userType()==QMetaType::QByteArray)
        return "TO_BINARY('"+QString::fromLatin1(value.toByteArray().toHex())+"','HEX')";
    const auto data=value.toString();
    if (data.contains(QChar(0))) fail("Snowflake 文本含空字符，请使用 JSON 导出。");
    const auto quoted=snowflakeLiteral(data);
    if (type=="VARIANT") return "PARSE_JSON("+quoted+")";
    if (type=="OBJECT" || type=="ARRAY") return "CAST(PARSE_JSON("+quoted+") AS "+type+")";
    if (type=="GEOGRAPHY" || type=="GEOMETRY") return "TO_"+type+"("+quoted+")";
    if (type=="BINARY" || type=="VARBINARY") {
        static const QRegularExpression hex(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
        if (!hex.match(data).hasMatch()) fail("Snowflake 二进制缓存需要完整的十六进制值。");
        return "TO_BINARY("+quoted+",'HEX')";
    }
    if (type=="BOOLEAN") {
        if (data=="1" || data.compare("true",Qt::CaseInsensitive)==0) return "TRUE";
        if (data=="0" || data.compare("false",Qt::CaseInsensitive)==0) return "FALSE";
        fail("Snowflake 布尔缓存格式无效。");
    }
    if (QStringList{"NUMBER","INTEGER","BIGINT","DECIMAL","NUMERIC","DOUBLE","DOUBLE PRECISION","FLOAT","REAL"}.contains(type)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (number.match(data).hasMatch()) return data;
        if (QStringList{"nan","inf","-inf","infinity","-infinity"}.contains(data.toLower()))
            return "CAST("+quoted+" AS FLOAT)";
        fail("Snowflake 数字缓存格式无效。");
    }
    if (QStringList{"DATE","TIME","TIMESTAMP_NTZ","TIMESTAMP_LTZ","TIMESTAMP_TZ"}.contains(type))
        return "TO_"+type+"("+quoted+")";
    if (type=="VECTOR") fail("请将向量转换为可重建的表达式后导出 SQL。");
    return quoted;
}

QString oracleLobText(const QString& text, bool national) {
    if (text.isEmpty()) return national ? "TO_NCLOB(EMPTY_CLOB())" : "EMPTY_CLOB()";
    QStringList parts;
    // Each UTF-16 unit can take up to 3 UTF-8 bytes; leave room for quoting.
    for (qsizetype start = 0; start < text.size();) {
        auto length = qMin<qsizetype>(1000, text.size() - start);
        if (start + length < text.size() && text.at(start + length - 1).isHighSurrogate()) --length;
        parts << (national ? "TO_NCLOB(N" : "TO_CLOB(") + oracleString(text.mid(start, length)) + ")";
        start += length;
    }
    return parts.join(" || ");
}

QString typedInsertRow(const QString& prefix, const QVector<QVariant>& row, const QStringList& types, DatabaseKind kind) {
    const bool dameng = kind == DatabaseKind::Dameng;
    const bool yashan = kind == DatabaseKind::YashanDb;
    static const QRegularExpression number(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
    static const QRegularExpression date(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}(?: [0-9]{2}:[0-9]{2}:[0-9]{2})?$)");
    static const QRegularExpression timestamp(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?(?: [+-][0-9]{2}:[0-9]{2})?$)");
    static const QSet<QString> numericTypes{"NUMBER", "NUMERIC", "DECIMAL", "DEC", "TINYINT",
        "SMALLINT", "INT", "INTEGER", "BIGINT", "REAL", "DOUBLE", "DOUBLE PRECISION", "FLOAT",
        "BINARY_FLOAT", "BINARY_DOUBLE", "PLS_INTEGER", "BINARY_INTEGER"};
    QStringList fields, declarations, prepare, release;
    for (int col = 0; col < row.size(); ++col) {
        const auto& value = row[col];
        const auto type = types.value(col).trimmed().toUpper();
        const auto base = type.section('(', 0, 0).trimmed();
        if (!value.isValid() || value.isNull()) {
            fields << "NULL";
            continue;
        }
        const auto data = value.toString();
        if ((type == "BLOB" || (dameng && type == "IMAGE")) && value.userType() == QMetaType::QByteArray) {
            const auto bytes = value.toByteArray();
            if (bytes.isEmpty()) fields << "EMPTY_BLOB()";
            else if (!dameng && bytes.size() <= 2000) fields << "TO_BLOB(HEXTORAW('" + QString::fromLatin1(bytes.toHex()) + "'))";
            else {
                const auto lob = "quesail_blob_" + QString::number(col + 1);
                declarations << "  " + lob + " BLOB;";
                prepare << "  SYS.DBMS_LOB.CREATETEMPORARY(" + lob + ", TRUE" +
                    (dameng || yashan ? QString{} : QString(", SYS.DBMS_LOB.CALL")) + ");";
                for (qsizetype start = 0; start < bytes.size(); start += 2000) {
                    const auto chunk = bytes.mid(start, 2000);
                    const auto hex = QString::fromLatin1(chunk.toHex());
                    const auto binary = dameng ? "0x" + hex : "HEXTORAW('" + hex + "')";
                    prepare << "  SYS.DBMS_LOB.WRITEAPPEND(" + lob + ", " + QString::number(chunk.size()) +
                        ", " + binary + ");";
                }
                release << "  SYS.DBMS_LOB.FREETEMPORARY(" + lob + ");";
                fields << lob;
            }
        } else if (dameng && (type == "CLOB" || type == "TEXT") && !data.isEmpty()) {
            const auto lob = "quesail_clob_" + QString::number(col + 1);
            declarations << "  " + lob + " CLOB;";
            prepare << "  SYS.DBMS_LOB.CREATETEMPORARY(" + lob + ", TRUE);";
            for (qsizetype start = 0; start < data.size();) {
                auto count = qMin<qsizetype>(1000,data.size()-start);
                if (start + count < data.size() && data.at(start + count - 1).isHighSurrogate()) --count;
                const auto chunk = oracleString(data.mid(start,count));
                prepare << "  SYS.DBMS_LOB.WRITEAPPEND(" + lob + ", LENGTH(" + chunk + "), " + chunk + ");";
                start += count;
            }
            release << "  SYS.DBMS_LOB.FREETEMPORARY(" + lob + ");";
            fields << lob;
        } else if (type == "CLOB" || type == "NCLOB" || (dameng && type == "TEXT")) {
            fields << oracleLobText(data, type == "NCLOB");
        } else if (type == "DATE") {
            if (!date.match(data).hasMatch()) fail("Oracle DATE 缓存格式无法生成精确 SQL");
            fields << (data.size() == 10 ? "DATE " + oracleString(data) : "CAST(TIMESTAMP " + oracleString(data) + " AS DATE)");
        } else if (type.startsWith("TIMESTAMP") || (dameng && type.startsWith("DATETIME"))) {
            if (!timestamp.match(data).hasMatch()) fail("Oracle TIMESTAMP 缓存格式无法生成精确 SQL");
            fields << "TIMESTAMP " + oracleString(data);
        } else if (numericTypes.contains(base)) {
            if (!number.match(data).hasMatch()) fail("数字缓存格式无法生成精确 SQL");
            fields << data + (!dameng && !yashan && type == "BINARY_FLOAT" ? "f" : !dameng && !yashan && type == "BINARY_DOUBLE" ? "d" : "");
        } else if (type == "BOOLEAN" || (dameng && type == "BIT")) {
            const auto v = data.toUpper();
            if (v != "TRUE" && v != "FALSE" && v != "1" && v != "0") fail("Oracle BOOLEAN 缓存格式无法生成精确 SQL");
            const bool enabled = v == "TRUE" || v == "1";
            fields << (type == "BIT" ? (enabled ? "1" : "0") : (enabled ? "TRUE" : "FALSE"));
        } else if (type == "INTERVAL DAY TO SECOND" || type == "INTERVAL YEAR TO MONTH") {
            fields << (type == "INTERVAL DAY TO SECOND" ? "TO_DSINTERVAL(" : "TO_YMINTERVAL(") + oracleString(data) + ")";
        } else if (type == "NCHAR" || type == "NVARCHAR2" || type.startsWith("NCHAR(") || type.startsWith("NVARCHAR2(")) {
            if (data.toUtf8().size() > 4000) fail("Oracle SQL 导出国家字符列超过 4000 字节");
            fields << "N" + oracleString(data);
        } else {
            fields << literal(value, kind);
        }
    }
    const auto insert = prefix + fields.join(", ") + ");";
    if (declarations.isEmpty()) return insert + '\n';
    return "DECLARE\n" + declarations.join('\n') + "\nBEGIN\n" + prepare.join('\n') + "\n  " +
        insert + '\n' + release.join('\n') + "\nEND;\n/\n";
}

void writeResult(QIODevice& target, const QueryResult& result, ResultExportFormat format,
                 DatabaseKind kind, const QString& tableName, const TaskContext& context,
                 const QString& schema = {}, bool header = true, bool postgresIdentity = false,
                 const QString& database = {}) {
    if (result.columns.isEmpty()) fail("结果没有可导出的列");
    const bool customSql=format==ResultExportFormat::Sql && isGenericJdbc(kind);
    if (customSql) {
        kind=cachedSqlDialect(kind,result);
        if (kind==DatabaseKind::Unknown)
            fail("此 JDBC 结果没有已确认的 SQL 方言，请使用 CSV 或 JSON。");
        if (result.columnTypes.size()!=result.columns.size() ||
            std::any_of(result.columnTypes.cbegin(),result.columnTypes.cend(),[](const auto& type) {
                return type.trimmed().isEmpty();
            }))
            fail("JDBC 结果未提供完整的列类型，请使用 CSV 或 JSON。");
        if (result.cellTruncated) fail("含有截断单元格的 JDBC 缓存无法生成 SQL。");
    }
    const auto check = [&] { if (context.cancel->load()) fail("导出已停止"); };
    const auto write = [&](const QByteArray& bytes) {
        check();
        if (target.write(bytes) != bytes.size()) fail(target.errorString());
    };
    const auto csv = [](QString value) {
        value.replace('"', "\"\"");
        return '"' + value + '"';
    };
    QString prefix;
    bool postgresSettings = false;
    if (format == ResultExportFormat::Json) {
        write("{\"columns\":" + QJsonDocument(QJsonArray::fromStringList(result.columns)).toJson(QJsonDocument::Compact)
              + ",\n\"rows\":[");
    } else if (format == ResultExportFormat::Csv) {
        QStringList headers;
        for (const auto& name : result.columns) headers << csv(name);
        write((headers.join(',') + "\r\n").toUtf8());
    } else {
        if (tableName.trimmed().isEmpty()) fail("SQL 导出需要目标表名");
        const bool manticore=kind==DatabaseKind::ManticoreSearch;
        const bool quest=kind==DatabaseKind::QuestDb;
        const bool access=kind==DatabaseKind::Access;
        const bool bigquery=kind==DatabaseKind::BigQuery;
        const bool spanner=isSpanner(kind);
        const bool clickhouse=kind==DatabaseKind::ClickHouse;
        const bool databend=kind==DatabaseKind::Databend;
        const bool olap=hasOlapWorkbench(kind);
        const bool typed=isStreamingSql(kind) || isInterSystems(kind) || kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2 || isTrinoFamily(kind) || quest || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift || usesInformixObjectCatalog(kind) || kind==DatabaseKind::Firebird || kind==DatabaseKind::KwDb || kind==DatabaseKind::CnosDb || kind==DatabaseKind::Tdengine || kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind) || isMySqlFamily(kind) || isCqlFamily(kind) ||
            kind==DatabaseKind::SQLServer || kind==DatabaseKind::Db2 || kind==DatabaseKind::DuckDb || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql ||
            kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ||
            usesPostgresResultValues(kind) || kind==DatabaseKind::Phoenix || manticore || access || bigquery || spanner || clickhouse || databend || olap || kind==DatabaseKind::SapHana;
        if (typed && result.cellTruncated)
            fail("请重新读取完整字段。含有截断单元格的缓存无法生成 SQL。");
        QStringList columns;
        QSet<QString> columnNames;
        for (const auto& name : result.columns) {
            if (typed) {
                const auto folded = manticore ? manticoreCreatedName(name) :
                    kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind) ? QString::fromUtf8(name.toUtf8().toLower()) :
                    usesPostgresResultValues(kind) || kind==DatabaseKind::SpannerPostgres || isStreamingSql(kind) || isInterSystems(kind) || usesInformixObjectCatalog(kind) || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift || kind==DatabaseKind::Firebird || isCqlFamily(kind) || clickhouse || kind==DatabaseKind::Db2 || kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2 || kind==DatabaseKind::Snowflake ? name : name.toCaseFolded();
                if (name.isEmpty() || columnNames.contains(folded))
                    fail("SQL 导出需要不同的列名，请为结果中的重复列设置别名");
                columnNames.insert(folded);
            }
            columns << (manticore ? manticoreName(name,true) : access ? accessIdentifier(name) : bigquery ? bigQueryIdentifier(name) : quoteIdentifier(name, kind));
        }
        if (header) {
            write("-- Quesail: cached result only; binary values preserved.\n");
            if (kind==DatabaseKind::Ignite3 &&
                std::any_of(result.columnTypes.cbegin(),result.columnTypes.cend(),[](const auto& type) {
                    return type.contains("WITH LOCAL TIME ZONE");
                }))
                write("-- Ignite 3: execute with the client statement time zone set to UTC.\n");
            if (kind == DatabaseKind::Oracle)
                write("-- SQL*Plus: run SET DEFINE OFF and SET SQLBLANKLINES ON before importing.\n");
            if (result.truncated || result.cellTruncated)
                write("-- WARNING: result/cells are truncated; this is not a full data backup.\n");
        }
        const auto catalog=(isTrinoFamily(kind) || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql || usesSparkObjectDialect(kind)) && !database.isEmpty() && !schema.isEmpty()
            ? quoteIdentifier(database,kind)+'.' : QString{};
        if (manticore && (!schema.isEmpty() || !database.isEmpty())) fail("Manticore 目标表没有数据库或 Schema 限定。");
        if (access && !schema.isEmpty()) fail("Access 文件内没有独立 Schema。");
        QString bigQueryTable;
        if (bigquery) {
            if (!database.isEmpty() && !schema.isEmpty()) bigQueryDatasetName(database,schema);
            QStringList parts;
            if (!database.isEmpty() && !schema.isEmpty()) parts<<database;
            if (!schema.isEmpty()) parts<<schema;
            parts<<tableName;
            if (tableName.contains('.') || tableName.contains('*')) fail("请输入单个 BigQuery 目标表名。");
            bigQueryTable=bigQueryIdentifier(parts.join('.'));
        }
        const auto table = manticore ? manticoreName(tableName) : access ? accessIdentifier(tableName) :
            bigquery ? bigQueryTable : kind==DatabaseKind::Dremio ?
            dremioQualifiedPath(dremioPathParts(schema) + QStringList{tableName}) : catalog+((schema.isEmpty() || quest) ? QString{} : quoteIdentifier(schema, kind) + '.') + quoteIdentifier(tableName, kind);
        if (header && kind==DatabaseKind::Phoenix) write("-- Phoenix UPSERT changes rows with an existing key.\n");
        prefix = QString(kind==DatabaseKind::Phoenix?"UPSERT INTO ":"INSERT INTO ") + table + " (" + columns.join(", ") + ")" +
            (kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Snowflake || kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ? " SELECT " : postgresIdentity ? " OVERRIDING SYSTEM VALUE VALUES (" : " VALUES (");
        if (header && usesPostgresResultValues(kind) && !result.postgresOutputSettings.isEmpty()) {
            postgresSettings = true;
            write("BEGIN;\n");
            for (const auto* key : {"DateStyle", "IntervalStyle", "TimeZone"}) {
                const auto setting = result.postgresOutputSettings.value(QString::fromLatin1(key));
                if (!setting.isEmpty())
                    write((QString("SET LOCAL ") + QString::fromLatin1(key) + " TO " + literal(setting, kind) + ";\n").toUtf8());
            }
        }
    }
    qint64 done = 0;
    if (context.report) context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    for (const auto& row : result.rows) {
        check();
        if (row.size() != result.columns.size()) fail("结果列数不一致");
        if (format == ResultExportFormat::Json) {
            QJsonArray values;
            for (qsizetype column = 0; column < row.size(); ++column) {
                const auto& value = row.at(column);
                if (!value.isValid() || value.isNull()) values << QJsonValue(QJsonValue::Null);
                else if (supportsVectorService(kind) && result.columnTypes.value(column) == "JSON") {
                    const auto nested = QJsonDocument::fromJson(value.toString().toUtf8());
                    if (nested.isArray()) values << nested.array();
                    else if (nested.isObject()) values << nested.object();
                    else values << QJsonValue::fromVariant(value);
                }
                else if (value.userType() == QMetaType::QByteArray)
                    values << QJsonObject{{"base64", QString::fromLatin1(value.toByteArray().toBase64())}};
                else if ((value.userType() == QMetaType::LongLong &&
                          (value.toLongLong() > 9007199254740991LL || value.toLongLong() < -9007199254740991LL)) ||
                         value.userType() == QMetaType::ULongLong)
                    values << QJsonObject{{"integer", value.toString()}};
                else values << QJsonValue::fromVariant(value);
            }
            if (done) write(",\n");
            write(QJsonDocument(values).toJson(QJsonDocument::Compact));
        } else if (format == ResultExportFormat::Sql && (usesOracleSql(kind) || usesSchemaOnlyJdbc(kind))) {
            write(typedInsertRow(prefix, row, result.columnTypes, kind).toUtf8());
        } else {
            QStringList fields;
            for (int column = 0; column < row.size(); ++column) {
                const auto& value = row[column];
                if (format == ResultExportFormat::Csv)
                    fields << (!value.isValid() || value.isNull() ? QString{} : csv(text(value)));
                else if (kind==DatabaseKind::ManticoreSearch) {
                    TableColumn field;
                    field.name=result.columns[column];
                    field.type=result.columnTypes.value(column);
                    fields<<manticoreValue(value,field);
                } else if (kind==DatabaseKind::Tdengine) {
                    fields<<tdengineLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::CnosDb) {
                    fields<<cnosDbLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::QuestDb) {
                    fields<<questDbInsertLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2) {
                    fields<<embeddedJdbcInsertValue(value,result.columnTypes.value(column),kind);
                } else if (isH2Family(kind)) {
                    const auto type=result.columnTypes.value(column).trimmed().toUpper();
                    if (!value.isValid() || value.isNull()) fields<<"NULL";
                    else if (type=="JSON") {
                        const auto bytes=value.userType()==QMetaType::QByteArray ? value.toByteArray() : value.toString().toUtf8();
                        fields<<"X'"+QString::fromLatin1(bytes.toHex())+"' FORMAT JSON";
                    } else if (type.contains("ARRAY") || type.startsWith("ROW") || type=="JAVA_OBJECT") {
                        fail("H2 缓存 SQL 导出需要标量列。复杂类型请使用原生 SCRIPT 导出。");
                    } else if (value.userType()!=QMetaType::QByteArray && value.toString().contains(QChar::Null)) {
                        fields<<"UTF8TOSTRING(X'"+QString::fromLatin1(value.toString().toUtf8().toHex())+"')";
                    } else fields<<(customSql ? embeddedJdbcInsertValue(value,type,kind) : literal(value,kind));
                } else if (kind==DatabaseKind::Dremio) {
                    fields<<dremioScalarSql(value,result.columnTypes.value(column));
                } else if (isTrinoFamily(kind)) {
                    const auto type=result.columnTypes.value(column);
                    if (!value.isValid() || value.isNull()) fields << "NULL";
                    else if (type.compare("varbinary",Qt::CaseInsensitive)==0) {
                        if (value.userType()!=QMetaType::QByteArray) fail("二进制字段需要完整的二进制缓存。");
                        fields << "X'"+QString::fromLatin1(value.toByteArray().toHex())+"'";
                    } else {
                        const auto text=value.toString();
                        if (!trinoScalarType(type) || value.userType()==QMetaType::QByteArray || text.contains(QChar::Null))
                            fail("Trino SQL 导出需要可精确表示的标量字段。请先转换此列："+result.columns[column]);
                        fields << "CAST("+literal(text,kind)+" AS "+type+")";
                    }
                } else if (kind==DatabaseKind::Phoenix) {
                    fields<<phoenixScalarSql(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::SapHana) {
                    fields<<hanaValueSql(value,result.columnTypes.value(column));
                } else if (isInterSystems(kind)) {
                    TableColumn field;
                    field.type=result.columnTypes.value(column);
                    if (!value.isNull() && (!interSystemsScalar(field) || value.userType()==QMetaType::QByteArray ||
                        value.toString().contains(QChar::Null)))
                        fail("InterSystems SQL 导出需要可无损表示的标量字段："+result.columns[column]);
                    fields<<literal(value,kind);
                } else if (kind==DatabaseKind::SpannerPostgres || isStreamingSql(kind)) {
                    auto type=result.columnTypes.value(column).simplified().toLower();
                    if (type=="int8") type="bigint";
                    else if (type=="float4") type="real";
                    else if (type=="float8" || type=="double") type="double precision";
                    else if (type=="bool") type="boolean";
                    if (!value.isNull() && value.userType()==QMetaType::QByteArray) {
                        if (type!="bytea" && type!="varbinary")
                            fail("此二进制类型无法生成可还原的 INSERT。");
                        fields<<"'\\x"+QString::fromLatin1(value.toByteArray().toHex())+"'::bytea";
                    } else if (kind==DatabaseKind::Materialize && !value.isNull() &&
                               QStringList{"uint2","uint4","uint8"}.contains(type)) {
                        bool valid=false;
                        value.toString().toULongLong(&valid);
                        if (!valid) fail("Materialize 无符号整数缓存格式无效。");
                        fields<<"CAST("+literal(value.toString(),kind)+" AS "+type+")";
                    } else {
                        fields<<postgresInsertValue(value,type);
                    }
                } else if (kind==DatabaseKind::Spanner) {
                    auto type=result.columnTypes.value(column).section('(',0,0).trimmed().toUpper();
                    if (type=="FLOAT32" || type=="REAL")
                        fields<<(value.isNull()?QString("NULL"):"CAST("+bigQueryString(value.toString())+" AS FLOAT32)");
                    else {
                        if (type=="BIGINT") type="INT64";
                        else if (type=="DECIMAL") type="NUMERIC";
                        else if (type=="VARCHAR") type="STRING";
                        else if (type=="VARBINARY") type="BYTES";
                        else if (type=="BOOLEAN") type="BOOL";
                        else if (type=="DOUBLE") type="FLOAT64";
                        fields<<bigQueryValueSql(value,type);
                    }
                } else if (kind==DatabaseKind::BigQuery) {
                    fields<<bigQueryValueSql(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::Access) {
                    fields<<accessValueSql(value,result.columnTypes.value(column));
                } else if (isMySqlFamily(kind))
                    fields << mysqlInsertValue(value, result.columnTypes.value(column), kind);
                else if (kind == DatabaseKind::SQLServer)
                    fields << sqlServerInsertValue(value, result.columnTypes.value(column));
                else if (kind==DatabaseKind::Snowflake)
                    fields<<snowflakeInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::DatabricksSql ||
                         (usesSparkObjectDialect(kind) && result.columnTypes.value(column).contains('<')))
                    fields<<databricksInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala) {
                    TableColumn field;
                    field.name=result.columns[column];
                    field.type=result.columnTypes.value(column);
                    fields<<warehouseValueSql(value,field);
                }
                else if (usesPostgresResultValues(kind) || kind==DatabaseKind::KwDb)
                    fields << postgresInsertValue(value, result.columnTypes.value(column));
                else if (kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
                    fields << sqliteInsertValue(value);
                else if (usesInformixObjectCatalog(kind))
                    fields << informixInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Firebird || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift) {
                    if (!value.isValid() || value.isNull()) fields << "NULL";
                    else if (value.userType()==QMetaType::Bool) fields << (value.toBool() ? "TRUE" : "FALSE");
                    else if (value.userType()==QMetaType::QVariantList || value.userType()==QMetaType::QVariantMap)
                        fail("数组或结构值无法直接写入此数据库的 SQL INSERT 文件。");
                    else {
                        if (kind==DatabaseKind::SunDb && value.userType()==QMetaType::QDate) {
                            fields << "DATE "+literal(value,kind);
                            continue;
                        }
                        if (kind==DatabaseKind::SunDb && value.userType()==QMetaType::QTime) {
                            fields << "TIME "+literal(value,kind);
                            continue;
                        }
                        const auto type=result.columnTypes.value(column).trimmed().toUpper();
                        const auto scalar=value.toString();
                        static const QRegularExpression number(R"(\A[+-]?[0-9]+(?:\.[0-9]+)?(?:[Ee][+-]?[0-9]+)?\z)");
                        if ((type.startsWith("DECIMAL") || type.startsWith("NUMERIC") || type.startsWith("DECFLOAT") ||
                             type.startsWith("INT128")) && number.match(scalar).hasMatch()) fields << scalar;
                        else fields << literal(value,kind);
                    }
                } else if (kind==DatabaseKind::DuckDb)
                    fields << duckDbInsertValue(value,result.columnTypes.value(column));
                else if (hasOlapWorkbench(kind) || kind==DatabaseKind::GBase8a)
                    fields << olapValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Databend)
                    fields << databendScalar(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::ClickHouse)
                    fields << clickHouseCachedValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Db2)
                    fields << db2InsertValue(value,result.columnTypes.value(column));
                else if (isCqlFamily(kind))
                    fields << cqlValueSql(value,result.columnTypes.value(column));
                else
                    fields << literal(value, kind);
            }
            if (format == ResultExportFormat::Csv) write((fields.join(',') + "\r\n").toUtf8());
            else write((prefix + fields.join(", ") + (kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Snowflake || kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ? ";\n" : ");\n")).toUtf8());
        }
        ++done;
        if (context.report && (done % 64 == 0 || done == result.rows.size()))
            context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    }
    if (postgresSettings) write("COMMIT;\n");
    if (format == ResultExportFormat::Json) {
        write(QByteArray("],\n\"truncated\":") + (result.truncated ? "true" : "false")
              + ",\n\"cellTruncated\":" + (result.cellTruncated ? "true" : "false") + "}\n");
    }
}
}

DatabaseKind cachedSqlDialect(DatabaseKind connectionKind,const QueryResult& result) {
    if (!isGenericJdbc(connectionKind)) return connectionKind;
    using K=DatabaseKind;
    static const QMap<QString,K> products{
        {"postgresql",K::PostgreSQL}, {"microsoft sql server",K::SQLServer},
        {"h2",K::H2}, {"hsql database engine",K::HsqlDb}, {"apache derby",K::Derby},
    };
    return products.value(result.jdbcProduct.toLower(),K::Unknown);
}

QByteArray exportResult(const QueryResult& result, ResultExportFormat format, DatabaseKind kind,
                        const QString& tableName) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    writeResult(buffer, result, format, kind, tableName, {cancellation(), {}});
    return bytes;
}

QByteArray exportInsertRows(const QueryResult& result, DatabaseKind kind, const QString& schema,
                            const QString& tableName, const Cancellation& cancel, bool postgresIdentity,
                            const QString& database) {
    if (result.truncated || result.cellTruncated) fail("不能将截断的数据写入 SQL 转储");
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    writeResult(buffer, result, ResultExportFormat::Sql, kind, tableName, {cancel, {}}, schema, false, postgresIdentity,database);
    return bytes;
}

TableInsertProjection projectTableInsert(const QueryResult& original, const TableDefinition& table, DatabaseKind kind) {
    const bool custom=isGenericJdbc(kind);
    if (custom) {
        kind=cachedSqlDialect(kind,original);
        if (kind==DatabaseKind::Unknown) fail("此 JDBC 结果没有已确认的 SQL 方言。");
    }
    if (kind==DatabaseKind::Tdengine && table.engine=="SUPER_TABLE")
        fail("超级表的采样记录属于子表。请使用整表 SQL 转储恢复原有子表");
    TableInsertProjection output;
    output.result.jdbcProduct=original.jdbcProduct;
    output.result.postgresOutputSettings = original.postgresOutputSettings;
    output.result.truncated = original.truncated;
    output.result.cellTruncated = original.cellTruncated;
    QVector<int> projected;
    for (int i = 0; i < original.columns.size(); ++i) {
        const auto& name = original.columns.at(i);
        const auto c = std::find_if(table.columns.cbegin(), table.columns.cend(),
            [&](const auto& column) { return column.name == name; });
        if (c == table.columns.cend()) fail("表数据缓存与字段定义不一致，请刷新后导出。");
        if (kind==DatabaseKind::ClickHouse ? !clickHouseStoredField(*c) :
            (!c->autoIncrement && !c->protectedReason.isEmpty()) ||
                (custom && kind==DatabaseKind::SQLServer &&
                    QStringList{"TIMESTAMP","ROWVERSION"}.contains(c->type.toUpper()))) continue;
        if (custom && c->autoIncrement && kind==DatabaseKind::Derby)
            fail("JDBC 目录无法确认目标表允许写入此标识列，请使用显式投影或 CSV 导出。");
        projected << i;
        output.result.columns << name;
        output.result.columnTypes << ((custom || usesPostgresResultValues(kind) || kind==DatabaseKind::DuckDb ||
            kind==DatabaseKind::Databend) ? original.columnTypes.value(i) : c->type);
        output.identityInsert |= c->autoIncrement &&
            (kind == DatabaseKind::SQLServer || c->generation == "ALWAYS" ||
                (custom && (kind==DatabaseKind::PostgreSQL || isH2Family(kind) || kind==DatabaseKind::HsqlDb)));
    }
    if (projected.isEmpty()) fail("结果没有可写入的字段。");
    output.result.rows.reserve(original.rows.size());
    for (const auto& row : original.rows) {
        if (row.size() != original.columns.size()) fail("结果列数不一致。");
        QVector<QVariant> values;
        values.reserve(projected.size());
        for (const auto i : projected) values << row.at(i);
        output.result.rows << std::move(values);
    }
    return output;
}


TaskResult exportResultFile(const QString& path, const QueryResult& result, ResultExportFormat format,
                            DatabaseKind kind, const QString& tableName, const TaskContext& context,
                            const QString& schema, bool identityInsert,const QString& database) {
    const auto dialect=cachedSqlDialect(kind,result);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    if (identityInsert && dialect == DatabaseKind::SQLServer) {
        if (format != ResultExportFormat::Sql || tableName.trimmed().isEmpty())
            fail("标识列导出需要有效的目标表。");
        const auto qualified = (schema.isEmpty() ? QString{} : quoteIdentifier(schema, dialect) + '.') +
                               quoteIdentifier(tableName, dialect);
        const auto writeSetting = [&](const QString& value) {
            const auto bytes = ("SET IDENTITY_INSERT " + qualified + " " + value + ";\n").toUtf8();
            if (file.write(bytes) != bytes.size()) fail(file.errorString());
        };
        writeSetting("ON");
        writeResult(file, result, format, kind, tableName, context, schema);
        writeSetting("OFF");
    } else {
        const bool postgresIdentity = identityInsert && (usesTypedPgwireValues(dialect) || dialect==DatabaseKind::Firebird ||
            (isGenericJdbc(kind) && (isH2Family(dialect) || dialect==DatabaseKind::HsqlDb))) && dialect!=DatabaseKind::Doltgres;
        writeResult(file, result, format, kind, tableName, context, schema, true, postgresIdentity,database);
    }
    if (context.cancel->load()) fail("导出已停止");
    if (!file.commit()) fail(file.errorString());
    TaskResult outcome;
    outcome.detail = QString("已导出 %1 行").arg(result.rows.size());
    outcome.artifacts << path;
    return outcome;
}
}
