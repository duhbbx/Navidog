#include "navidog/jdbc_routine_call.hpp"
#include "navidog/package_members.hpp"
#include "navidog/query_context.hpp"
#include "navidog/sql.hpp"

#include <QRegularExpression>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto driver = DatabaseKind::Dameng;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

struct ArgumentType {
    QString type;
    bool input = false, output = false, returned = false;
};
ArgumentType argumentType(const CatalogNode& parameter) {
    static const QRegularExpression spec(R"(^(IN OUT|OUT IN|IN/OUT|INOUT|OUT|IN|RETURN)\s+(.+)$)",
                                         QRegularExpression::CaseInsensitiveOption);
    const auto match = spec.match(parameter.detail.simplified());
    if (!match.hasMatch()) fail("无法识别例程参数类型：" + parameter.name);
    const auto mode = match.captured(1).toUpper();
    const bool returned = parameter.name == "RETURN" && (mode == "OUT" || mode == "RETURN");
    return {match.captured(2), mode != "OUT" && mode != "RETURN", mode != "IN", returned};
}

int jdbcType(const QString& text) {
    static const QHash<QString,int> codes{
        {"BIT",-7},{"BOOLEAN",16},{"TINYINT",-6},{"SMALLINT",5},{"INT",4},{"INTEGER",4},
        {"BIGINT",-5},{"PLS_INTEGER",4},{"BINARY_INTEGER",4},{"NUMBER",3},{"NUMERIC",3},{"DECIMAL",3},{"DEC",3},
        {"REAL",7},{"FLOAT",6},{"DOUBLE",8},{"DOUBLE PRECISION",8},{"BINARY_FLOAT",7},{"BINARY_DOUBLE",8},
        {"CHAR",1},{"CHARACTER",1},{"NCHAR",-15},{"VARCHAR",12},{"VARCHAR2",12},{"NVARCHAR",-9},{"NVARCHAR2",-9},
        {"DATE",91},{"TIME",92},{"TIMESTAMP",93},{"DATETIME",93},
        {"TIME WITH TIME ZONE",2013},{"TIMESTAMP WITH TIME ZONE",2014},{"DATETIME WITH TIME ZONE",2014},
        {"TIMESTAMP WITH LOCAL TIME ZONE",93},{"DATETIME WITH LOCAL TIME ZONE",93},
        {"BINARY",-2},{"VARBINARY",-3},{"RAW",-3},{"BLOB",2004},{"IMAGE",2004},
        {"CLOB",2005},{"TEXT",2005},{"NCLOB",2011},{"CURSOR",2012},{"SYS_REFCURSOR",2012},{"REF CURSOR",2012}
    };
    static const QRegularExpression precision(R"(\([^()]*\))");
    auto key = QString(text).toUpper().remove(precision).simplified();
    if (key.startsWith("INTERVAL ")) return 12; // DM JDBC accepts string values for interval types.
    const auto type = codes.value(key,0);
    if (!type) fail("JDBC 调用暂不支持参数类型 " + text + "，请在 SQL 编辑器中使用原生类型。");
    return type;
}

QVariant valueFor(const QString& text, int type) {
    if (text.toUtf8().size() > 1024 * 1024)
        fail("单个调用参数不能超过 1 MiB。");
    if (type == -2 || type == -3 || type == 2004) {
        const auto value = text.trimmed().toLatin1();
        static const QRegularExpression hex(R"(^(?:[0-9a-fA-F]{2})*$)");
        if (!hex.match(QString::fromLatin1(value)).hasMatch()) fail("二进制参数需要偶数位十六进制字符。");
        return QByteArray::fromHex(value);
    }
    if (type == 2012) fail("游标仅能作为 JDBC 输出参数。");
    if (type == -7 || type == 16) {
        const auto value = text.trimmed().toLower();
        if (value == "1" || value == "true") return QString("true");
        if (value == "0" || value == "false") return QString("false");
        fail("布尔参数需要 true、false、1 或 0。");
    }
    if (type == 3) {
        static const QRegularExpression decimal(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
        if (!decimal.match(text.trimmed()).hasMatch()) fail("请输入有效的十进制数。");
        return text.trimmed();
    }
    // Preserve an empty text value as distinct from an explicit NULL.
    return text.isNull() ? QStringLiteral("") : text;
}

QString identifier(const QString& name, DatabaseKind kind = driver) {
    const int length = kind == DatabaseKind::YashanDb ? 64 : 128;
    if (name.trimmed().isEmpty() || name.toUtf8().size() > length || name.contains(QChar::Null) ||
        name.contains('\n') || name.contains('\r'))
        fail("例程或参数名称无效。");
    return quoteIdentifier(name, kind);
}
}

bool jdbcRoutineInput(const CatalogNode& parameter) {
    try { return argumentType(parameter).input; }
    catch (const std::exception&) { return false; }
}

QString jdbcDebugCallSql(DatabaseKind kind, const SourceDefinition& definition, const QHash<int,QString>& inputs) {
    const bool yashan = kind == DatabaseKind::YashanDb;
    const auto& node = definition.node;
    const auto target = identifier(node.schema, kind) + "." + identifier(node.object, kind);
    QStringList arguments, declarations;
    bool omitted = false;
    static const QRegularExpression scalarType(R"(\A[A-Z][A-Z0-9_ () ,]*\z)");
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        if (mode.returned) {
            if (!yashan) continue;
            auto type = mode.type.toUpper();
            jdbcType(type);
            if (!scalarType.match(type).hasMatch()) fail("无法生成函数返回变量声明。");
            if (QStringList{"CHAR","VARCHAR","VARCHAR2","NCHAR","NVARCHAR","NVARCHAR2","RAW"}.contains(type)) type += "(32767)";
            declarations << "    navidog_debug_return " + type + ";";
            continue;
        }
        auto expression = inputs.value(i,"NULL").trimmed();
        if (expression.compare("DEFAULT",Qt::CaseInsensitive)==0) {
            if (mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用默认值：" + parameter.name);
            omitted = true;
            continue;
        }
        if (expression.isEmpty()) expression = "NULL";
        const auto bytes = expression.toUtf8();
        const std::string_view source(bytes.constData(), bytes.size());
        const auto lexed = sql::lex(source,sql::Dialect::Oracle);
        if (bytes.size() > 16384 || !lexed.diagnostics.empty() ||
            std::any_of(lexed.tokens.cbegin(),lexed.tokens.cend(),[&](const auto& token) {
                return token.kind == sql::TokenKind::Comment ||
                    (token.kind == sql::TokenKind::Symbol && bytes.mid(token.begin,token.end-token.begin) == ";");
            }))
            fail("请填写单个参数值或表达式。");
        if (mode.output) {
            auto type = mode.type.toUpper();
            jdbcType(type);
            if (!scalarType.match(type).hasMatch()) fail("请手动声明此输出参数的类型。");
            if (yashan && QStringList{"CHAR","VARCHAR","VARCHAR2","NCHAR","NVARCHAR","NVARCHAR2","RAW"}.contains(type)) type += "(32767)";
            if (yashan && QStringList{"CURSOR","REF CURSOR"}.contains(type)) type = "SYS_REFCURSOR";
            const auto name = "navidog_debug_arg_" + QString::number(i+1);
            declarations << "    " + name + " " + type + (mode.input ? " := " + expression : QString{}) + ";";
            expression = name;
        }
        arguments << (omitted ? identifier(parameter.name, kind) + " => " + expression : expression);
    }
    const QString prefix = !yashan ? QString("CALL ") :
        node.kind == "function" ? QString("navidog_debug_return := ") : QString{};
    const auto call = prefix + target + "(" + arguments.join(", ") + ");";
    if (declarations.isEmpty()) return yashan ? "BEGIN\n    " + call + "\nEND;" : call;
    return "DECLARE\n" + declarations.join('\n') + "\nBEGIN\n    " + call + "\nEND;\n/";
}

JdbcRoutineCall jdbcRoutineCall(DatabaseKind kind, const SourceDefinition& definition,
                                const QHash<int,JdbcRoutineArgument>& values) {
    if (!usesSchemaOnlyJdbc(kind)) fail("此数据库不支持此 JDBC 调用方式。");
    const auto& node = definition.node;
    if (!definition.exists || (node.kind != "function" && node.kind != "procedure"))
        fail("请选择已保存的函数或存储过程。");
    if (definition.parameters.size() > 256) fail("例程参数数量超过上限。");
    auto name = identifier(node.schema, kind) + ".";
    if (isPackageMember(node)) name += identifier(node.tableProperties.value("packageName").toString(), kind) + ".";
    name += identifier(node.object, kind);
    JdbcRoutineCall result;
    QStringList placeholders;
    bool hasReturn = false, skipped = false;
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        const auto input = values.value(i);
        if (mode.returned) {
            if (node.kind != "function" || hasReturn) fail("函数返回参数有歧义。");
            result.parameters.prepend({"RETURN", mode.type, jdbcType(mode.type), false, true, {}});
            hasReturn = true;
            continue;
        }
        if (mode.input && input.mode == JdbcRoutineArgumentMode::Default) {
            if (mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用默认值：" + parameter.name);
            skipped = true;
            continue;
        }
        const auto type = jdbcType(mode.type);
        placeholders << (skipped ? identifier(parameter.name, kind) + " => ?" : QString("?"));
        result.parameters << JdbcCallParameter{parameter.name,mode.type,type,mode.input,mode.output,
            mode.input && input.mode == JdbcRoutineArgumentMode::Value ? valueFor(input.text,type) : QVariant{}};
    }
    if ((node.kind == "function") != hasReturn) fail("函数缺少返回类型，请重新读取签名。");
    const auto call = name + "(" + placeholders.join(", ") + ")";
    if (kind == DatabaseKind::YashanDb)
        result.sql = "BEGIN " + (hasReturn ? QString("? := ") : QString{}) + call + "; END;";
    else
        result.sql = hasReturn ? "{? = call " + call + "}" : "CALL " + call;
    return result;
}

QueryResult executeJdbcRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                                 const QHash<int,JdbcRoutineArgument>& args, const Cancellation& cancel) {
    if (!usesSchemaOnlyJdbc(profile.driver) || profile.readOnly || profile.http.enabled)
        fail("执行例程需要可写的 JDBC 连接。");
    const auto call = jdbcRoutineCall(profile.driver, definition, args);
    auto connection = profile;
    connection.advanced.initialSql.clear();
    const auto db = connectDatabase(connection);
    applyQuerySchema(*db, profile, definition.node.schema, cancel);
    const auto current = readSourceDefinition(*db, profile, definition.node, cancel);
    if (jdbcRoutineCall(profile.driver, current, args).sql != call.sql || current.parameters.size() != definition.parameters.size())
        fail("例程签名已变化，请重新读取后调用。");
    for (int i = 0; i < current.parameters.size(); ++i) {
        const auto& now = current.parameters[i];
        const auto& before = definition.parameters[i];
        if (now.name != before.name || now.detail != before.detail ||
            now.tableProperties.value("defaulted") != before.tableProperties.value("defaulted"))
            fail("例程参数已变化，请重新读取后调用。");
    }
    return db->executeJdbcCall(call.sql, call.parameters, {5000,16 * 1024 * 1024,1024 * 1024}, cancel);
}
}
