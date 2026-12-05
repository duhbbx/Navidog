#include "navidog/dameng_routine_call.hpp"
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
    if (!match.hasMatch()) fail("无法识别达梦参数类型：" + parameter.name);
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
    if (!type) fail("达梦调用暂不支持参数类型 " + text + "，请在 SQL 编辑器中使用原生类型。");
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

QString identifier(const QString& name) {
    if (name.trimmed().isEmpty() || name.toUtf8().size() > 128 || name.contains(QChar::Null) ||
        name.contains('\n') || name.contains('\r'))
        fail("达梦例程或参数名称无效。");
    return quoteIdentifier(name, driver);
}
}

bool damengRoutineInput(const CatalogNode& parameter) {
    try { return argumentType(parameter).input; }
    catch (const std::exception&) { return false; }
}

QString damengDebugCallSql(const SourceDefinition& definition, const QHash<int,QString>& inputs) {
    const auto& node = definition.node;
    const auto target = identifier(node.schema) + "." + identifier(node.object);
    QStringList arguments, declarations;
    bool omitted = false;
    static const QRegularExpression scalarType(R"(\A[A-Z][A-Z0-9_ () ,]*\z)");
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        if (mode.returned) continue;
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
            fail("请填写单个达梦参数值或表达式。");
        if (mode.output) {
            const auto type = mode.type.toUpper();
            jdbcType(type);
            if (!scalarType.match(type).hasMatch()) fail("请手动声明此达梦输出参数的类型。");
            const auto name = "navidog_debug_arg_" + QString::number(i+1);
            declarations << "    " + name + " " + type + (mode.input ? " := " + expression : QString{}) + ";";
            expression = name;
        }
        arguments << (omitted ? identifier(parameter.name) + " => " + expression : expression);
    }
    const auto call = "CALL " + target + "(" + arguments.join(", ") + ");";
    if (declarations.isEmpty()) return call;
    return "DECLARE\n" + declarations.join('\n') + "\nBEGIN\n    " + call + "\nEND;\n/";
}

DamengCall damengRoutineCall(const SourceDefinition& definition, const QHash<int,DamengArgument>& values) {
    const auto& node = definition.node;
    if (!definition.exists || (node.kind != "function" && node.kind != "procedure"))
        fail("请选择已保存的达梦函数或存储过程。");
    if (definition.parameters.size() > 256) fail("达梦例程参数数量超过上限。");
    auto name = identifier(node.schema) + ".";
    if (isPackageMember(node)) name += identifier(node.tableProperties.value("packageName").toString()) + ".";
    name += identifier(node.object);
    DamengCall result;
    QStringList placeholders;
    bool hasReturn = false, skipped = false;
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        const auto input = values.value(i);
        if (mode.returned) {
            if (node.kind != "function" || hasReturn) fail("达梦函数返回参数有歧义。");
            result.parameters.prepend({"RETURN", mode.type, jdbcType(mode.type), false, true, {}});
            hasReturn = true;
            continue;
        }
        if (mode.input && input.mode == DamengArgumentMode::Default) {
            if (mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用默认值：" + parameter.name);
            skipped = true;
            continue;
        }
        const auto type = jdbcType(mode.type);
        placeholders << (skipped ? identifier(parameter.name) + " => ?" : QString("?"));
        result.parameters << JdbcCallParameter{parameter.name,mode.type,type,mode.input,mode.output,
            mode.input && input.mode == DamengArgumentMode::Value ? valueFor(input.text,type) : QVariant{}};
    }
    if ((node.kind == "function") != hasReturn) fail("达梦函数缺少返回类型，请重新读取签名。");
    const auto call = name + "(" + placeholders.join(", ") + ")";
    result.sql = hasReturn ? "{? = call " + call + "}" : "CALL " + call;
    return result;
}

QueryResult executeDamengRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                                 const QHash<int,DamengArgument>& args, const Cancellation& cancel) {
    if (profile.driver != driver || profile.readOnly || profile.http.enabled)
        fail("执行达梦例程需要可写的 JDBC 连接。");
    const auto call = damengRoutineCall(definition, args);
    auto connection = profile;
    connection.advanced.initialSql.clear();
    const auto db = connectDatabase(connection);
    applyQuerySchema(*db, profile, definition.node.schema, cancel);
    const auto current = readSourceDefinition(*db, profile, definition.node, cancel);
    if (damengRoutineCall(current, args).sql != call.sql || current.parameters.size() != definition.parameters.size())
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
