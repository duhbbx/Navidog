#include "quesail/kyuubi_backend.hpp"
#include <QRegularExpression>
#include <QUrl>

namespace quesail {

QString configuredKyuubiEngine(const ConnectionProfile& profile) {
    if (profile.driver!=DatabaseKind::Kyuubi) return {};
    static const QRegularExpression engine(
        R"((?:^|[;?&#])kyuubi\.engine\.type=([^;?&#]*))",QRegularExpression::CaseInsensitiveOption);
    QString value;
    auto matches=engine.globalMatch(profile.jdbcConnectionUrl);
    bool found=false;
    while (matches.hasNext()) {
        const auto current=QUrl::fromPercentEncoding(matches.next().captured(1).toUtf8()).trimmed().toUpper();
        if (current.isEmpty() || (found && value!=current)) return "UNKNOWN";
        found=true;
        value=current;
    }
    return value;
}

bool canUseSparkObjectDialect(const ConnectionProfile& profile) {
    if (profile.driver==DatabaseKind::SparkSql) return true;
    if (profile.driver!=DatabaseKind::Kyuubi) return false;
    const auto engine=configuredKyuubiEngine(profile);
    return engine.isEmpty() || engine=="SPARK_SQL";
}

bool kyuubiSparkSession(Database& db,const ConnectionProfile& profile,const Cancellation& cancel) {
    if (profile.driver==DatabaseKind::SparkSql) return true;
    if (!canUseSparkObjectDialect(profile) || cancel->load()) return false;
    // SHOW CURRENT NAMESPACE is read-only and exposes the Spark namespace shape
    // even when a gateway chooses the engine through its server-side defaults.
    const auto result=db.execute("SHOW CURRENT NAMESPACE",{2,8192,2048},cancel);
    if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
        result.rows.size()!=1 || cancel->load()) return false;
    int catalog=-1,space=-1;
    for (int i=0;i<result.columns.size();++i) {
        if (result.columns[i].compare("catalog",Qt::CaseInsensitive)==0) catalog=i;
        if (result.columns[i].compare("namespace",Qt::CaseInsensitive)==0) space=i;
    }
    const auto& row=result.rows.front();
    return catalog>=0 && space>=0 && row.size()>qMax(catalog,space) && !row.value(catalog).toString().isEmpty();
}

}
