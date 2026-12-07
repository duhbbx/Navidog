#include "navidog/salesforce_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace navidog {

QByteArray salesforceApiPath(const QString& detectedVersion) {
    static const QRegularExpression version(R"(\AAPI-([0-9]{2,3}\.0)\z)");
    const auto match=version.match(detectedVersion);
    if (!match.hasMatch()) native::fail("Salesforce REST API 版本无效。");
    return "/services/data/v"+match.captured(1).toLatin1();
}

QByteArray salesforceQueryPath(const QByteArray& api,const QString& query,bool tooling,bool includeDeleted) {
    const auto soql=query.trimmed();
    static const QRegularExpression select(R"(\ASELECT\s)",QRegularExpression::CaseInsensitiveOption);
    if (soql.isEmpty() || soql.toUtf8().size()>12*1024 || soql.contains(QChar(0)) ||
        !select.match(soql).hasMatch() || (tooling && includeDeleted))
        native::fail("请输入有效的 SOQL SELECT。Tooling 查询不支持 queryAll。");
    const auto target=api+(tooling?"/tooling/query":includeDeleted?"/queryAll":"/query")+"?q="+QUrl::toPercentEncoding(soql);
    if (target.size()>16384) native::fail("SOQL 编码后的 URL 超过长度上限。");
    return target;
}

QByteArray salesforceNextPath(const QByteArray& api,const QString& locator,bool tooling) {
    const auto expected=api+(tooling?"/tooling/query/":"/query/");
    const auto bytes=locator.toLatin1();
    static const QRegularExpression suffix(R"(\A[A-Za-z0-9_-]{1,256}\z)");
    if (!bytes.startsWith(expected) || !suffix.match(locator.mid(expected.size())).hasMatch())
        native::fail("Salesforce 返回了无效的查询分页位置。");
    return bytes;
}

QByteArray salesforceDescribePath(const QByteArray& api,const QString& object,bool tooling) {
    static const QRegularExpression name(R"(\A[A-Za-z][A-Za-z0-9_]{0,254}\z)");
    if (!name.match(object).hasMatch()) native::fail("Salesforce 对象 API 名称无效。");
    return api+(tooling?"/tooling/sobjects/":"/sobjects/")+object.toLatin1()+"/describe";
}

QString salesforcePreviewCommand(const CatalogNode& node) {
    QJsonObject command{{"operation","info"}};
    if (node.kind=="salesforceObjects") command={{"operation","objects"}};
    if (node.kind=="salesforceObject" || node.kind=="salesforceField" || node.kind=="salesforceFields") {
        command={{"operation","describe"},{"object",node.object}};
        if (node.kind=="salesforceField") command["field"]=node.name;
    }
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
}

}
