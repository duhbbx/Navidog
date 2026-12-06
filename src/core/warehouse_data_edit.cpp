#include "navidog/warehouse_data_edit.hpp"
#include "navidog/hive_catalog.hpp"
#include "navidog/spark_catalog.hpp"
#include "navidog/impala_catalog.hpp"
#include <QRegularExpression>
#include <QSet>
#include <QDateTime>
#include <algorithm>
#include <cmath>
#include <limits>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

bool nullValue(const QVariant& value) { return !value.isValid() || value.isNull(); }

QString typeName(const TableColumn& column) {
    auto type=column.type.trimmed().toUpper();
    static const QRegularExpression scalar(
        R"(\A(?:BOOLEAN|TINYINT|SMALLINT|INT|INTEGER|BIGINT|FLOAT|DOUBLE|STRING|DATE|TIMESTAMP|BINARY|(?:VAR)?CHAR\([0-9]{1,7}\)|DECIMAL\([0-9]{1,2},\s*[0-9]{1,2}\))\z)");
    return scalar.match(type).hasMatch() ? type : QString{};
}

QString rowIdentity(DatabaseKind driver,const QString& prefix) {
    if (driver==DatabaseKind::Impala)
        return "CONCAT(HEX("+prefix+"INPUT__FILE__NAME),'/',CAST("+prefix+"FILE__POSITION AS STRING))";
    if (usesSparkObjectDialect(driver))
        return "CONCAT(CAST("+prefix+"_metadata.row_id AS STRING),'/',CAST("+
            prefix+"_metadata.row_commit_version AS STRING))";
    return "CONCAT(CAST("+prefix+"ROW__ID.writeid AS STRING),'/',CAST("+
        prefix+"ROW__ID.bucketid AS STRING),'/',CAST("+prefix+"ROW__ID.rowid AS STRING))";
}
}

QString warehouseValueSql(const QVariant& value,const TableColumn& column) {
    const auto type=typeName(column);
    if (type.isEmpty()) fail("此字段类型需要通过原生 SQL 写入："+column.name);
    if (nullValue(value)) return "CAST(NULL AS "+type+")";
    const auto invalid=[&] { fail("字段值不符合 "+type+" 类型："+column.name); };
    if (value.userType()==QMetaType::QByteArray) {
        if (type!="BINARY") invalid();
        return "UNHEX('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    }
    const auto text=type=="TIMESTAMP" && value.userType()==QMetaType::QDateTime
        ? value.toDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz") : value.toString();
    if (text.contains(QChar(0)) || text.size()>65536) fail("字段值超出提交限制。");
    if (type=="BINARY") {
        static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
        if (!hex.match(text).hasMatch()) invalid();
        return "UNHEX("+hiveSqlLiteral(text)+")";
    }
    if (type=="BOOLEAN") {
        if (text.compare("true",Qt::CaseInsensitive)==0 || text=="1") return "TRUE";
        if (text.compare("false",Qt::CaseInsensitive)==0 || text=="0") return "FALSE";
        invalid();
    }
    if (type.contains("CHAR(")) {
        const auto width=type.section('(',1).chopped(1).toInt();
        if (text.toUcs4().size()>width) invalid();
    }
    if (type.endsWith("INT") || type=="INTEGER") {
        static const QMap<QString,QPair<qint64,qint64>> ranges{
            {"TINYINT",{-128,127}},{"SMALLINT",{-32768,32767}},
            {"INT",{std::numeric_limits<qint32>::min(),std::numeric_limits<qint32>::max()}},
            {"INTEGER",{std::numeric_limits<qint32>::min(),std::numeric_limits<qint32>::max()}},
            {"BIGINT",{std::numeric_limits<qint64>::min(),std::numeric_limits<qint64>::max()}}};
        bool ok=false;
        const auto number=text.toLongLong(&ok);
        const auto range=ranges.value(type);
        if (!ok || number<range.first || number>range.second) invalid();
    } else if (type.startsWith("DECIMAL")) {
        static const QRegularExpression number(R"(\A[+-]?([0-9]+)(?:\.([0-9]+))?\z)");
        const auto match=number.match(text);
        const auto parameters=type.section('(',1).chopped(1).split(',');
        const auto scale=parameters.value(1).toInt();
        const auto precision=parameters.value(0).toInt();
        auto whole=match.captured(1);
        const auto first=whole.indexOf(QRegularExpression("[1-9]"));
        const auto integerDigits=first<0 ? 0 : whole.size()-first;
        if (!match.hasMatch() || integerDigits>precision-scale || match.capturedLength(2)>scale) invalid();
    } else if (type=="FLOAT" || type=="DOUBLE") {
        bool ok=false;
        const auto number=text.toDouble(&ok);
        if (!ok || !std::isfinite(number) ||
            (type=="FLOAT" && std::abs(number)>std::numeric_limits<float>::max())) invalid();
    } else if (type=="DATE") {
        if (!QDate::fromString(text,Qt::ISODate).isValid()) invalid();
    } else if (type=="TIMESTAMP") {
        static const QRegularExpression timestamp(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2}) ([0-9]{2}:[0-9]{2}:[0-9]{2})(?:\.[0-9]{1,9})?\z)");
        const auto match=timestamp.match(text);
        if (!match.hasMatch() || !QDate::fromString(match.captured(1),Qt::ISODate).isValid() ||
            !QTime::fromString(match.captured(2),"HH:mm:ss").isValid()) invalid();
    }
    return "CAST("+hiveSqlLiteral(text)+" AS "+type+")";
}

bool hiveWritableTable(const TableDefinition& table) {
    const auto& props=table.node.tableProperties;
    return table.node.kind=="table" && table.node.detail=="MANAGED_TABLE" && !table.node.key.isEmpty() &&
        table.engine=="ORC" && props.value("transactional").toString().compare("true",Qt::CaseInsensitive)==0 &&
        props.value("transactional_properties","default").toString().compare("default",Qt::CaseInsensitive)==0 &&
        props.value("hivePartitionColumns").toStringList().isEmpty() &&
        std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& c){return !typeName(c).isEmpty();});
}

QString hiveRowIdentitySql() { return rowIdentity(DatabaseKind::Hive,{}); }
QString sparkRowIdentitySql() { return rowIdentity(DatabaseKind::SparkSql,{}); }
QString impalaRowIdentitySql() { return rowIdentity(DatabaseKind::Impala,{}); }

bool impalaWritableTable(const TableDefinition& table) {
    const auto& properties=table.node.tableProperties;
    return table.node.kind=="table" && table.engine=="ICEBERG" && !table.node.key.isEmpty() &&
        properties.value("impalaIcebergV2").toBool() &&
        properties.value("write.merge.isolation-level","serializable").toString().toLower()=="serializable" &&
        std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& field) {
            return !typeName(field).isEmpty() &&
                !QStringList{"INPUT__FILE__NAME","FILE__POSITION"}.contains(field.name.toUpper());
        });
}

bool sparkWritableTable(const TableDefinition& table) {
    return table.node.kind=="table" && table.engine=="DELTA" && !table.node.key.isEmpty() &&
        table.node.tableProperties.value("sparkDeltaRowTracking").toBool() &&
        std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& field) {
            return !typeName(field).isEmpty() && field.name.compare("_metadata",Qt::CaseInsensitive)!=0;
        });
}

namespace {
QString mergeEditsSql(const ConnectionProfile& profile,const TableDefinition& table,
                      const QVector<DataRowChange>& changes) {
    const bool spark=usesSparkObjectDialect(profile.driver);
    const bool impala=profile.driver==DatabaseKind::Impala;
    const auto writable=spark ? sparkWritableTable(table) : impala ? impalaWritableTable(table) : hiveWritableTable(table);
    if (profile.readOnly || !writable)
        fail(spark ? "Spark 编辑需要支持行跟踪的 Delta 表。" :
            impala ? "Impala 编辑需要提供行位置的串行化 Iceberg V2 表。" : "Hive 数据编辑需要未分区的托管 ORC 完整 ACID 表。");
    const auto engine=spark ? QString("Spark") : impala ? QString("Impala") : QString("Hive");
    if (changes.size()>1000 || table.columns.isEmpty() || table.columns.size()>512)
        fail(engine+" 批量修改超出行数或列数上限。");
    const auto name=tableQualifiedName(profile,table.node);
    QStringList matchOriginal,updates,insert;
    QSet<int> updated;
    bool hasDelete=false;
    for (int i=0;i<table.columns.size();++i) {
        auto index=QString::number(i);
        const auto column=quoteIdentifier(table.columns[i].name,profile.driver);
        matchOriginal<<"(t."+column+" <=> s.before_"+index+")";
        const auto guard=spark ? QString("raise_error('Navidog: obsolete Delta row version')") :
            QString("assert_true(s.op = 'I')");
        const auto error="CAST("+guard+" AS "+typeName(table.columns[i])+")";
        if (impala) insert<<"s.after_"+index;
        else insert<<"CASE WHEN s.op = 'I' THEN s.after_"+index+" ELSE "+error+" END";
    }

    QSet<QString> identities;
    QStringList source, verification;
    qsizetype bytes=0;
    for (const auto& change:changes) {
        if (change.state==DataRowState::Clean || (change.state==DataRowState::Modified && change.touched.isEmpty())) continue;
        const bool inserted=change.state==DataRowState::Inserted;
        const bool deleted=change.state==DataRowState::Deleted;
        if (change.values.size()!=table.columns.size() || (!inserted && change.original.size()!=table.columns.size()))
            fail("待提交行不完整。");
        if (!inserted) {
            static const QRegularExpression hiveIdentity(R"(\A[0-9]{1,20}/[0-9]{1,10}/[0-9]{1,20}\z)");
            static const QRegularExpression sparkIdentity(R"(\A[0-9]{1,20}/[0-9]{1,20}\z)");
            static const QRegularExpression impalaIdentity(R"(\A(?:[A-Fa-f0-9]{2})+/[0-9]{1,20}\z)");
            if ((impala && change.version.size()>16405) ||
                !(spark ? sparkIdentity : impala ? impalaIdentity : hiveIdentity).match(change.version).hasMatch() ||
                identities.contains(change.version))
                fail("缺少唯一的 "+engine+" 行标识，请刷新数据。");
            identities.insert(change.version);
        }
        hasDelete|=deleted;
        for (const int index:change.defaulted)
            if (!change.touched.contains(index) || index<0 || index>=table.columns.size() ||
                table.columns[index].defaultExpression.isEmpty())
                fail("待提交行包含无效默认值。");
        for (const int index:change.touched) {
            if (index<0 || index>=table.columns.size()) fail("编辑包含无效字段。");
            if (!inserted && !deleted) {
                const auto buckets=table.node.tableProperties.value("hiveBucketColumns").toStringList();
                if (buckets.contains(table.columns[index].name,Qt::CaseInsensitive))
                    fail("Hive 不支持更新分桶字段："+table.columns[index].name);
                updated.insert(index);
            }
        }
        QStringList verify;
        if (impala && !inserted) verify<<rowIdentity(profile.driver,"g.")+" = "+hiveSqlLiteral(change.version);
        QStringList fields{inserted ? "'I' AS op" : deleted ? "'D' AS op" : "'U' AS op",
            hiveSqlLiteral(inserted ? QString{} : change.version)+" AS id"};
        for (int i=0;i<table.columns.size();++i) {
            const auto& column=table.columns[i];
            const auto index=QString::number(i);
            const bool changed=!deleted && change.touched.contains(i);
            if (changed && (!column.protectedReason.isEmpty() || !column.generatedExpression.isEmpty()))
                fail("不能修改系统或生成字段："+column.name);
            auto value=changed && change.defaulted.contains(i)
                ? column.defaultExpression : warehouseValueSql(changed ? change.values[i] : QVariant{},column);
            if (inserted && !changed) {
                if (!column.defaultExpression.isEmpty()) value=column.defaultExpression;
                else if (!column.nullable) fail("请填写非空字段："+column.name);
            }
            const auto original=warehouseValueSql(inserted ? QVariant{} : change.original[i],column);
            if (impala && !inserted)
                verify<<"(g."+quoteIdentifier(column.name,profile.driver)+" <=> "+original+")";
            fields<<original+" AS before_"+index
                  <<value+" AS after_"+index
                  <<(changed ? "TRUE AS changed_" : "FALSE AS changed_")+index;
        }
        source<<"SELECT "+fields.join(", ");
        bytes+=source.back().toUtf8().size();
        if (!verify.isEmpty()) {
            verification<<'('+verify.join(" AND ")+')';
            bytes+=verification.back().toUtf8().size();
        }
        if (bytes>8*1024*1024) fail("合并语句超出提交上限。");
    }
    if (source.isEmpty()) return {};
    auto rows=source.join(" UNION ALL ");
    if (!verification.isEmpty()) {
        // Impala evaluates this guard in the same Iceberg snapshot as the MERGE.
        // A decimal overflow on an obsolete batch aborts the entire statement.
        const auto expected=QString::number(verification.size());
        rows="SELECT d.* FROM ("+rows+") d CROSS JOIN (SELECT COUNT(*) matched FROM "+name+
            " g WHERE "+verification.join(" OR ")+") v WHERE CASE WHEN v.matched = "+expected+
            " THEN 1 ELSE CAST(CONCAT('"+QString(39,'9')+"',CAST(v.matched AS STRING)) AS DECIMAL(38,0)) END = 1";
    }
    auto sql="MERGE INTO "+name+" t USING ("+rows+
        ") s ON s.op <> 'I' AND "+rowIdentity(profile.driver,"t.")+" = s.id AND "+matchOriginal.join(" AND ");
    if (hasDelete) sql+=" WHEN MATCHED AND s.op = 'D' THEN DELETE";
    for (int i=0;i<table.columns.size();++i) {
        if (!updated.contains(i)) continue;
        const auto index=QString::number(i);
        const auto column=quoteIdentifier(table.columns[i].name,profile.driver);
        updates<<column+" = CASE WHEN s.changed_"+index+" THEN s.after_"+index+" ELSE t."+column+" END";
    }
    if (!updates.isEmpty()) sql+=" WHEN MATCHED AND s.op = 'U' THEN UPDATE SET "+updates.join(", ");
    // A stale or missing original enters the INSERT arm and aborts the same
    // table transaction. There are no independently committed row statements.
    return sql+(impala ? " WHEN NOT MATCHED AND s.op = 'I' THEN INSERT VALUES (" :
        " WHEN NOT MATCHED THEN INSERT VALUES (")+insert.join(", ")+")";
}

DataCommitResult commitMerge(const ConnectionProfile& profile,const TableDefinition& table,
                            const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    const bool spark=usesSparkObjectDialect(profile.driver);
    const bool impala=profile.driver==DatabaseKind::Impala;
    DataCommitResult outcome;
    std::unique_ptr<Database> db;
    bool started=false;
    try {
        if (cancel->load()) { outcome.cancelled=true; return outcome; }
        auto scoped=spark ? scopeSparkCatalog(profile,table.node.database) : profile;
        if (!spark) scoped.database=impala ? table.node.database : table.node.schema;
        scoped.advanced.initialSql.clear();
        const auto sql=mergeEditsSql(scoped,table,changes);
        if (sql.isEmpty()) return outcome;
        db=connectDatabase(scoped);
        const auto current=readTableDefinition(*db,scoped,table.node,cancel,false);
        const bool allowed=spark ? sparkWritableTable(current) : impala ? impalaWritableTable(current) : hiveWritableTable(current);
        if (!allowed ||
            current.node.key!=table.node.key || current.columns!=table.columns)
            fail("表身份或字段已变化，请重新读取后核对。");
        if (impala) {
            const auto option=db->execute("SET ABORT_ON_ERROR=true",{},cancel);
            if (!option.error.isEmpty()) fail(option.error);
        }
        if (spark || impala) {
            const auto plan=db->execute("EXPLAIN "+sql,{32,512*1024,256*1024},cancel);
            if (!plan.error.isEmpty()) fail(plan.error);
            for (const auto& row:plan.rows) {
                const auto text=row.value(0).toString();
                if (text.contains("Error occurred during query planning",Qt::CaseInsensitive) ||
                    text.contains("AnalysisException",Qt::CaseInsensitive))
                    fail("无法计划此原子写入。"+text.left(1500));
            }
        }
        if (cancel->load()) { outcome.cancelled=true; return outcome; }
        started=true;
        const auto result=db->executeDefinition(sql,{},cancel);
        if (result.cancelled || cancel->load()) fail("编辑已请求停止。");
        if (!result.error.isEmpty()) fail(result.error);
        for (const auto& row:changes) {
            if (row.state==DataRowState::Inserted) ++outcome.inserted;
            else if (row.state==DataRowState::Deleted) ++outcome.deleted;
            else if (row.state==DataRowState::Modified && !row.touched.isEmpty()) ++outcome.updated;
        }
    } catch (const std::exception& e) {
        outcome.error=QString::fromUtf8(e.what());
        outcome.cancelled=cancel->load();
        outcome.commitUnknown=started && (outcome.cancelled || !db || !db->healthy());
        outcome.rolledBack=started && !outcome.commitUnknown;
    }
    return outcome;
}
}

QString hiveMergeEditsSql(const ConnectionProfile& profile,const TableDefinition& table,
                         const QVector<DataRowChange>& changes) {
    if (profile.driver!=DatabaseKind::Hive) fail("Hive 数据编辑需要 Hive 连接。");
    return mergeEditsSql(profile,table,changes);
}

QString sparkMergeEditsSql(const ConnectionProfile& profile,const TableDefinition& table,
                          const QVector<DataRowChange>& changes) {
    if (!usesSparkObjectDialect(profile.driver)) fail("Spark 数据编辑需要 Spark 连接。");
    return mergeEditsSql(profile,table,changes);
}

QString impalaMergeEditsSql(const ConnectionProfile& profile,const TableDefinition& table,
                           const QVector<DataRowChange>& changes) {
    if (profile.driver!=DatabaseKind::Impala) fail("Impala 数据编辑需要 Impala 连接。");
    return mergeEditsSql(profile,table,changes);
}

DataCommitResult commitImpalaDataChanges(const ConnectionProfile& profile,const TableDefinition& table,
                                        const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    return commitMerge(profile,table,changes,cancel);
}

DataCommitResult commitHiveDataChanges(const ConnectionProfile& profile,const TableDefinition& table,
                                      const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    return commitMerge(profile,table,changes,cancel);
}

DataCommitResult commitSparkDataChanges(const ConnectionProfile& profile,const TableDefinition& table,
                                       const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    return commitMerge(profile,table,changes,cancel);
}

}
