#include "quesail/database.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

namespace quesail {
namespace {
using native::fail;

QString httpError(const native::HttpResponse &reply) {
    const auto body = QJsonDocument::fromJson(reply.body).object();
    const auto message = body.value("error_message").toString(body.value("message").toString());
    return message.isEmpty() ? QString("CnosDB HTTP %1").arg(reply.status) : message.left(1000);
}

// Arrow CSV preserves projection order and the full textual precision of time and integer values.
class CsvResult {
    native::Collector &collector_;
    QByteArray raw_;
    bool quoted_ = false;
    bool possibleEnd_ = false;

    bool record() {
        if (raw_.endsWith('\n')) raw_.chop(1);
        if (raw_.endsWith('\r')) raw_.chop(1);
        if (raw_.startsWith("{\"error_code\":")) {
            const auto error = QJsonDocument::fromJson(raw_).object();
            fail(error.value("error_message").toString("CnosDB 流式查询失败").left(1000));
        }
        QVector<QVariant> row;
        QByteArray field;
        bool inQuotes = false, escaped = false, fieldQuoted = false, clipped = false;
        qint64 rowBytes = 64;
        for (qsizetype i = 0; i <= raw_.size(); ++i) {
            const bool end = i == raw_.size();
            const char c = end ? ',' : raw_.at(i);
            if (inQuotes && c=='"' && !end && i+1<raw_.size() && raw_.at(i+1)=='"') {
                ++i;
            } else if (!end && c=='"' && inQuotes) {
                inQuotes = false;
                escaped = true;
                continue;
            } else if (!end && c=='"' && field.isEmpty() && !fieldQuoted) {
                inQuotes = true;
                fieldQuoted = true;
                continue;
            } else if (c==',' && !inQuotes) {
                if (row.size()>=4096) fail("CnosDB 查询列数超过上限");
                rowBytes += 48 + field.size()*2;
                if (rowBytes > collector_.limits.maxBytes) {
                    collector_.result.truncated = true;
                    return false;
                }
                row << (field.isEmpty() && !fieldQuoted ? QVariant{} : QVariant(QString::fromUtf8(field)));
                field.clear();
                escaped = false;
                fieldQuoted = false;
                continue;
            } else if (end || escaped || (c=='"' && !inQuotes)) {
                fail("CnosDB 返回的 CSV 行格式无效");
            }
            const int limit = collector_.result.columns.isEmpty() ? 4096 : collector_.limits.maxCellBytes;
            if (field.size() < limit) field += c;
            else clipped = true;
        }
        raw_.clear();
        auto &out = collector_.result;
        if (out.columns.isEmpty()) {
            for (const auto &column : row) out.columns << column.toString();
        } else {
            if (row.size() != out.columns.size()) fail("CnosDB 查询的结果列数与表头不一致");
            if (!collector_.add(std::move(row))) return false;
        }
        out.cellTruncated |= clipped;
        return true;
    }

public:
    explicit CsvResult(native::Collector &collector) : collector_(collector) {}

    bool append(const QByteArray &chunk, const Cancellation &cancel) {
        for (char c : chunk) {
            if (cancel->load()) return false;
            raw_ += c;
            if (raw_.size() > 8*1024*1024) fail("CnosDB 单行响应超过 8 MiB");
            if (quoted_ && possibleEnd_ && c!='"') quoted_ = false;
            if (c=='"') {
                if (quoted_) possibleEnd_ = !possibleEnd_;
                else {
                    quoted_ = true;
                    possibleEnd_ = false;
                }
            } else if (c=='\n' && !quoted_ && !record()) {
                return false;
            }
        }
        return true;
    }

    void finish() {
        if (!raw_.isEmpty() && !collector_.result.truncated) record();
    }
};

class CnosDatabase final : public Database {
    native::HttpJsonTransport http_;
    QByteArray authorization_, target_;
    QString version_;
    int timeoutMs_;

public:
    explicit CnosDatabase(const ConnectionProfile &p)
        : http_(p), authorization_(native::HttpJsonTransport::basicAuth(p.user,p.password)),
          target_("/api/v1/sql?chunked=true&db="+QUrl::toPercentEncoding(p.database.isEmpty()?"public":p.database)
                  +"&tenant="+QUrl::toPercentEncoding(p.cnosTenant.isEmpty()?"cnosdb":p.cnosTenant)),
          timeoutMs_(1000*qBound(1,p.advanced.readTimeout>0?p.advanced.readTimeout:45,600)) {
        const auto token = cancellation();
        const auto probe = http_.request("GET","/api/v1/ping",{}, {},token,p.advanced.connectTimeout*1000);
        if (probe.status != 200) fail(httpError(probe));
        version_ = QJsonDocument::fromJson(probe.body).object().value("version").toString();
        if (version_.isEmpty()) fail("CnosDB 未返回服务版本");
        const auto auth = run("SELECT 1",{1,4096,128},token,p.advanced.connectTimeout*1000);
        if (!auth.error.isEmpty()) fail(auth.error);
        if (auth.rows.value(0).value(0).toString()!="1") fail("CnosDB 未返回连接校验结果");
        if (auth.rows.isEmpty()) fail("CnosDB 登录探测未返回结果");
    }

    ~CnosDatabase() override { authorization_.fill('\0'); }
    QString serverVersion() override { return version_; }
    QStringList tables() override {
        QStringList names;
        const auto result = execute("SHOW TABLES",{5000,4*1024*1024,4096},cancellation());
        if (!result.error.isEmpty()) fail(result.error);
        for (const auto &row : result.rows) names << row.value(0).toString();
        return names;
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        return run(sql,limits,cancel,timeoutMs_);
    }

    QueryResult run(const QString &sql,QueryLimits limits,const Cancellation &cancel,int timeout) {
        native::Collector collector(limits);
        auto &out = collector.result;
        bool submittedWrite=false;
        try {
            native::validate(sql,sql::Dialect::CnosDb);
            const auto bytes=sql.toUtf8();
            const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::CnosDb);
            for (const auto& token:lexed.tokens) {
                if (token.kind==sql::TokenKind::Comment) continue;
                const auto verb=bytes.sliced(token.begin,token.end-token.begin).toUpper();
                submittedWrite=QList<QByteArray>{"UPDATE","DELETE","INSERT","ALTER","CREATE","DROP","COPY","GRANT","REVOKE"}.contains(verb);
                break;
            }
            CsvResult csv(collector);
            const auto response = http_.request("POST",target_,bytes,
                {{"Accept","application/csv"},{"Authorization",authorization_},{"Content-Type","text/plain; charset=utf-8"}},
                cancel,timeout,[&](const QByteArray &part) {
                    const auto before = out.rows.size();
                    const auto more = csv.append(part,cancel);
                    if (preview_ && out.rows.size()!=before) preview_(out);
                    return more;
                });
            if (!response.cancelled) {
                if (response.status < 200 || response.status >= 300) {
                    submittedWrite &= response.status==0 || response.status>=500;
                    fail(httpError(response));
                }
                csv.finish();
                if (out.columns.size()==1 && out.columns.first()=="rows" && out.rows.size()==1)
                    out.affectedRows = out.rows.first().value(0).toLongLong();
            } else out.executionUnknown=submittedWrite;
        } catch (const std::exception &e) {
            out.executionUnknown=submittedWrite;
            if (!cancel->load()) out.error = QString::fromUtf8(e.what());
        }
        out.cancelled = cancel->load();
        return out;
    }
};
}

std::unique_ptr<Database> connectCnosDb(const ConnectionProfile &p) {
    return std::make_unique<CnosDatabase>(p);
}
}
