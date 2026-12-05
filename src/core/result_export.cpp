#include "navidog/result_export.hpp"
#include "navidog/catalog.hpp"
#include <QBuffer>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <cmath>
#include <stdexcept>
namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message){throw std::runtime_error(message.toStdString());}
QString text(const QVariant& value){return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value.toString();}
QString literal(const QVariant& value,DatabaseKind kind){if(!value.isValid() || value.isNull())return "NULL";if(value.userType()==QMetaType::QByteArray){auto bytes=value.toByteArray();auto hex=QString::fromLatin1(bytes.toHex());if(kind==DatabaseKind::PostgreSQL)return "decode('"+hex+"','hex')";if(kind==DatabaseKind::SQLServer || kind==DatabaseKind::Dameng)return "0x"+hex;if(usesOracleSql(kind) || kind==DatabaseKind::YashanDb){if(bytes.size()>2000)fail("Oracle SQL 导出二进制单元格超过 2000 字节，请使用 JSON / CSV 或数据库原生导出");return "HEXTORAW('"+hex+"')";}return "X'"+hex+"'";}
    if(value.userType()==QMetaType::Bool)return kind==DatabaseKind::PostgreSQL?(value.toBool()?"TRUE":"FALSE"):(value.toBool()?"1":"0");if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::UInt || value.userType()==QMetaType::ULongLong)return value.toString();if(value.userType()==QMetaType::Double){if(!std::isfinite(value.toDouble()))fail("SQL 导出不支持非有限浮点数");return QString::number(value.toDouble(),'g',17);}auto s=value.toString();if(s.contains(QChar(0)))fail("SQL 文本中含空字符，请使用二进制 / JSON 导出");if(navidog::isMySqlFamily(kind))return "CONVERT(X'"+QString::fromLatin1(s.toUtf8().toHex())+"' USING utf8mb4)";if((usesOracleSql(kind) || kind==DatabaseKind::YashanDb) && s.toUtf8().size()>4000)fail("Oracle SQL 导出文本单元格超过 4000 字节，请使用 JSON / CSV 或数据库原生导出");if(kind==DatabaseKind::PostgreSQL)s.replace("\\","\\\\");s.replace("'","''");return (kind==DatabaseKind::PostgreSQL?"E'":kind==DatabaseKind::SQLServer?"N'":"'")+s+"'";}
QString oracleString(QString value) {
    if (value.contains(QChar(0))) fail("Oracle SQL 文本含空字符，请使用 JSON 导出");
    value.replace("'", "''");
    return "'" + value + "'";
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

QString oracleLobText(const QString& text, bool national) {
    if (text.isEmpty()) return national ? "TO_NCLOB(EMPTY_CLOB())" : "EMPTY_CLOB()";
    QStringList parts;
    // Each UTF-16 unit can take up to 3 UTF-8 bytes; leave room for quoting.
    for (qsizetype start = 0; start < text.size();) {
        auto length = qMin<qsizetype>(1000, text.size() - start);
        if (start + length < text.size() && text[start + length - 1].isHighSurrogate()) --length;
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
                const auto lob = "navidog_blob_" + QString::number(col + 1);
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
            const auto lob = "navidog_clob_" + QString::number(col + 1);
            declarations << "  " + lob + " CLOB;";
            prepare << "  SYS.DBMS_LOB.CREATETEMPORARY(" + lob + ", TRUE);";
            for (qsizetype start = 0; start < data.size();) {
                auto count = qMin<qsizetype>(1000,data.size()-start);
                if (start + count < data.size() && data[start+count-1].isHighSurrogate()) --count;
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
                 const QString& schema = {}, bool header = true) {
    if (result.columns.isEmpty()) fail("结果没有可导出的列");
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
    if (format == ResultExportFormat::Json) {
        write("{\"columns\":" + QJsonDocument(QJsonArray::fromStringList(result.columns)).toJson(QJsonDocument::Compact)
              + ",\n\"rows\":[");
    } else if (format == ResultExportFormat::Csv) {
        QStringList headers;
        for (const auto& name : result.columns) headers << csv(name);
        write((headers.join(',') + "\r\n").toUtf8());
    } else {
        if (tableName.trimmed().isEmpty()) fail("SQL 导出需要目标表名");
        if (isMySqlFamily(kind) && result.cellTruncated)
            fail("请重新读取完整字段。含有截断单元格的缓存无法生成 SQL。");
        QStringList columns;
        QSet<QString> columnNames;
        for (const auto& name : result.columns) {
            if (isMySqlFamily(kind)) {
                const auto folded = name.toCaseFolded();
                if (name.isEmpty() || columnNames.contains(folded))
                    fail("SQL 导出需要不同的列名，请为结果中的重复列设置别名");
                columnNames.insert(folded);
            }
            columns << quoteIdentifier(name, kind);
        }
        if (header) {
            write("-- Navidog: cached result only; binary values preserved.\n");
            if (kind == DatabaseKind::Oracle)
                write("-- SQL*Plus: run SET DEFINE OFF and SET SQLBLANKLINES ON before importing.\n");
            if (result.truncated || result.cellTruncated)
                write("-- WARNING: result/cells are truncated; this is not a full data backup.\n");
        }
        const auto table = (schema.isEmpty() ? QString{} : quoteIdentifier(schema, kind) + '.') + quoteIdentifier(tableName, kind);
        prefix = "INSERT INTO " + table + " (" + columns.join(", ") + ") VALUES (";
    }
    qint64 done = 0;
    if (context.report) context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    for (const auto& row : result.rows) {
        check();
        if (row.size() != result.columns.size()) fail("结果列数不一致");
        if (format == ResultExportFormat::Json) {
            QJsonArray values;
            for (const auto& value : row) {
                if (!value.isValid() || value.isNull()) values << QJsonValue(QJsonValue::Null);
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
                else if (isMySqlFamily(kind))
                    fields << mysqlInsertValue(value, result.columnTypes.value(column), kind);
                else
                    fields << literal(value, kind);
            }
            if (format == ResultExportFormat::Csv) write((fields.join(',') + "\r\n").toUtf8());
            else write((prefix + fields.join(", ") + ");\n").toUtf8());
        }
        ++done;
        if (context.report && (done % 64 == 0 || done == result.rows.size()))
            context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    }
    if (format == ResultExportFormat::Json) {
        write(QByteArray("],\n\"truncated\":") + (result.truncated ? "true" : "false")
              + ",\n\"cellTruncated\":" + (result.cellTruncated ? "true" : "false") + "}\n");
    }
}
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
                            const QString& tableName, const Cancellation& cancel) {
    if (result.truncated || result.cellTruncated) fail("不能将截断的数据写入 SQL 转储");
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    writeResult(buffer, result, ResultExportFormat::Sql, kind, tableName, {cancel, {}}, schema, false);
    return bytes;
}

TaskResult exportResultFile(const QString& path, const QueryResult& result, ResultExportFormat format,
                            DatabaseKind kind, const QString& tableName, const TaskContext& context) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    writeResult(file, result, format, kind, tableName, context);
    if (context.cancel->load()) fail("导出已停止");
    if (!file.commit()) fail(file.errorString());
    TaskResult outcome;
    outcome.detail = QString("已导出 %1 行").arg(result.rows.size());
    outcome.artifacts << path;
    return outcome;
}
}
