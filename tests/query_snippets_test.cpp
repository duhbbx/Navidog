#include "quesail/query_snippets.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_safety.hpp"
#include <QtTest>
#include <QTemporaryDir>
using namespace quesail;
class QuerySnippetTests : public QObject {
    Q_OBJECT
    static QuerySnippet snippet(QString id,QString name,QString sql,QString group = {}) {
        return {id,"profile","demo",group,name,"description",sql,false};
    }
private slots:
    void groupsAndPersistence() {
        QTemporaryDir directory;
        const auto path = localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &library) {
            library.groups = {{"g1","profile","demo",{},"一级"},{"g2","profile","demo","g1","二级"},{"g3","profile","demo","g2","三级"}};
            library.snippets << snippet("s1","常用过滤","WHERE active = 1","g3");
        });
        auto library = loadQuerySnippets(path);
        QCOMPARE(library.groupDepth("g3"),3);
        QCOMPARE(library.groupPath("g3"),QString("一级 / 二级 / 三级"));
        QCOMPARE(library.find("s1")->description,QString("description"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups << QuerySnippetGroup{"g4","profile","demo","g3","四级"};}),std::runtime_error);
        QCOMPARE(loadQuerySnippets(path).groups.size(),3);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups[0].parentId="g3";}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups[2].profileId="other";}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].groupId="missing";}),std::runtime_error);
    }
    void archivedNamesRemainReservedAndReferencesLive() {
        QTemporaryDir directory; const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){l.snippets << snippet("s","Filter","WHERE active=1");});
        updateQuerySnippets(path,[](auto &l){l.snippets[0].archived=true;});
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets << snippet("copy","filter","SELECT 1");}),std::runtime_error);
        auto l=loadQuerySnippets(path);
        QVERIFY(l.find("s")->archived);
        QVERIFY(expandQuerySnippets(l,"profile","demo","SELECT * FROM t {{snippet: Filter}}").contains("WHERE active=1"));
        updateQuerySnippets(path,[](auto &l){l.snippets[0].sql="WHERE active=2";});
        QVERIFY(expandQuerySnippets(loadQuerySnippets(path),"profile","demo","{{snippet: Filter}}").contains("active=2"));
        updateQuerySnippets(path,[](auto &l){l.snippets[0].archived=false;});
        QVERIFY(!loadQuerySnippets(path).find("s")->archived);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets.clear();}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].name="renamed";}),std::runtime_error);
        QVERIFY(loadQuerySnippets(path).find("s"));
    }
    void unicodeNamesAreUniqueAcrossDatabasesAndCorruptStorageIsNotOverwritten() {
        QTemporaryDir directory;const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){l.snippets << snippet("a",QString::fromUtf8("café"),"SELECT 1");});
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){
            auto copy=snippet("b",QString::fromUtf8("cafe\xCC\x81"),"SELECT 2");copy.database="other";l.snippets << copy;
        }),std::runtime_error);
        const QByteArray invalid="{broken";LocalStore(path).putDocument("query-snippets",invalid);
        QVERIFY_EXCEPTION_THROWN(loadQuerySnippets(path),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets.clear();}),std::runtime_error);
        QCOMPARE(*LocalStore(path).document("query-snippets"),invalid);
    }
    void nestedReferencesAndCycles() {
        QTemporaryDir directory;const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){
            l.snippets << snippet("a","base","active={{active}}");
            l.snippets << snippet("b","filter","WHERE {{snippet: base}}");
        });
        const auto sql=expandQuerySnippets(loadQuerySnippets(path),"profile","demo","SELECT * FROM t {{snippet: filter}}");
        QVERIFY(sql.contains("active={{active}}"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].sql="{{snippet: filter}}";}),std::runtime_error);
        QCOMPARE(loadQuerySnippets(path).find("a")->sql,QString("active={{active}}"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets << snippet("self","self","{{snippet: self}}");}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"other","demo","{{snippet: base}}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"profile","other","{{snippet: base}}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"profile","demo","{{snippet: missing}}"),std::runtime_error);
    }
    void stringsCommentsAndIdentifiersAreUntouched() {
        QuerySnippetLibrary l;l.snippets << snippet("a","filter","x=1 -- trailing comment");
        const QString literal=R"(SELECT '{{snippet: missing}}', "{{snippet: missing}}", `{{snippet: missing}}` /* {{snippet: missing}} */ -- {{snippet: missing}}
# {{snippet: missing}}
)";
        QCOMPARE(expandQuerySnippets(l,"profile","demo",literal),literal);
        const auto sql=expandQuerySnippets(l,"profile","demo","WHERE {{snippet: filter}} AND y=2");
        QVERIFY(sql.contains("comment\n AND y=2"));
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{snippet: filter}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{bogus: filter}}"),std::runtime_error);
    }
    void queryLibraryReferencesShareCycleAndSizeGuards() {
        QuerySnippetLibrary l;l.snippets << snippet("a","filter","{{query: saved}}");
        auto resolver=[](const QString &name){return name=="saved"?QString("SELECT {{value}}"):QString{};};
        QVERIFY(expandQuerySnippets(l,"profile","demo","{{snippet: filter}}",resolver).contains("SELECT {{value}}"));
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{snippet: filter}}",[](const QString &){return QString("{{snippet: filter}}");}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{query: saved}}"),std::runtime_error);
        l.snippets[0].sql=QString(256*1024,'a');
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo",QString("{{snippet: filter}}").repeated(5)),std::runtime_error);
    }
    void templateParametersAreBoundAndDeduplicated() {
        const auto sql=QString("SELECT CAST({{ id }} AS SIGNED), {{id}}, '{{ignored}}', `{{ignored}}` /* {{ignored}} */; SELECT {{id}}, {{name}}");
        auto plan=inspectQueryParameters(DatabaseKind::MySQL,sql,{},{});
        QCOMPARE(plan.parameters.size(),2);
        QCOMPARE(plan.parameters[0].name,QString("{{id}}"));
        QCOMPARE(plan.parameters[0].locations.size(),3);
        QCOMPARE(plan.parameters[0].type,QueryParameterType::Integer);
        QCOMPARE(plan.statements[0].parameters,QVector<int>({0,0}));
        const auto native=nativeQueryParameterSql(DatabaseKind::MySQL,sql,plan);
        QVERIFY(native.contains("SELECT CAST(? AS SIGNED), ?"));
        QVERIFY(native.contains("'{{ignored}}'"));
        QVERIFY(!native.contains("{{id}}"));
        const auto bindings=bindQueryParameters(plan,{QVariant(42),QVariant("'; DROP TABLE users; --")});
        QCOMPARE(bindings.size(),2);
        QVERIFY(bindings[1].sql.contains("SELECT ?, ?"));
        QVERIFY(!bindings[1].sql.contains("DROP TABLE"));
        QCOMPARE(bindings[1].values[1].toString(),QString("'; DROP TABLE users; --"));
        QVERIFY_EXCEPTION_THROWN(inspectQueryParameters(DatabaseKind::MySQL,"SELECT {{bad-name}}",{},{}),std::runtime_error);
        const auto unicode=inspectQueryParameters(DatabaseKind::MySQL,"SELECT {{用户}}",{},{});
        QCOMPARE(unicode.parameters.size(),1);
    }
    void templateWritePredicatesKeepSafetyBindingRanges() {
        const QString source="UPDATE users SET active={{active}} WHERE id={{用户}};";
        auto plan=inspectQueryParameters(DatabaseKind::MySQL,source,{},{});
        const auto native=nativeQueryParameterSql(DatabaseKind::MySQL,source,plan);
        QCOMPARE(native,QString("UPDATE users SET active=? WHERE id=?;"));
        const auto bound=bindQueryParameters(plan,{true,qlonglong(7)});
        QByteArray predicate="id=?";QVector<QVariant> values;
        QVERIFY(rewriteQueryPredicate(DatabaseKind::MySQL,predicate,native.toUtf8().indexOf("id=?"),&bound.front(),values));
        QCOMPARE(values.size(),1);QCOMPARE(values.front().toLongLong(),qlonglong(7));
        QuerySafetyPolicy policy;
        const auto findings=inspectQuerySafety(DatabaseKind::MySQL,native,policy,cancellation());
        QCOMPARE(findings.size(),1);
        QVERIFY(findings.front().risk!=QueryRisk::Unverified);
    }
    void menusNeverExposeConnectionActionsOnSnippets() {
        using A=NodeAction;
        for(const auto &kind:{"querySnippets","snippetGroup","querySnippet"}) {
            const auto actions=nodeActions(kind,false,DatabaseKind::MySQL);
            QVERIFY(!actions.contains(A::NewConnection));QVERIFY(!actions.contains(A::DeleteConnection));
            QVERIFY(!actions.contains(A::NewDatabase));
            QCOMPARE(actions.contains(A::Refresh), QString(kind) != "querySnippet");
        }
        QVERIFY(nodeActions("querySnippet",false,DatabaseKind::MySQL).contains(A::OpenSnippet));
    }
};
QTEST_GUILESS_MAIN(QuerySnippetTests)
#include "query_snippets_test.moc"
