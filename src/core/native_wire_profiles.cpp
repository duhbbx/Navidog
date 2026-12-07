#include "quesail/native_wire_profiles.hpp"
#include <algorithm>

namespace quesail {
namespace {
using K = DatabaseKind;
const QVector<NativeWireProfile> profiles{
    {K::CustomMySql,K::MySQL,"custom-mysql","自定义 MySQL",3306,"root",""},
    {K::Dolt,K::MySQL,"dolt","Dolt",3306,"root",""},
    {K::SingleStore,K::MySQL,"singlestore","SingleStore",3306,"root",""},
    {K::GoldenDb,K::MySQL,"goldendb","金篆 GoldenDB",3306,"root",""},
    {K::TdSql,K::MySQL,"tdsql","腾讯云 TDSQL MySQL",3306,"root",""},
    {K::GreatSql,K::MySQL,"greatsql","GreatSQL",3306,"root",""},
    {K::PolarDbX,K::MySQL,"polardbx","PolarDB-X / DRDS",8527,"polardbx_root",""},
    {K::PolarDbXStandard,K::MySQL,"polardbx-standard","PolarDB-X 标准版",3306,"root",""},
    {K::SelectDb,K::MySQL,"selectdb","SelectDB",9030,"root",""},
    {K::ManticoreSearch,K::MySQL,"manticoresearch","Manticore Search",9306,"root",""},
    {K::CustomPostgres,K::PostgreSQL,"custom-postgres","自定义 PostgreSQL",5432,"postgres","postgres"},
    {K::Hologres,K::PostgreSQL,"hologres","阿里云 Hologres",80,"","postgres"},
    {K::Doltgres,K::PostgreSQL,"doltgres","DoltgreSQL",5432,"postgres","postgres"},
    {K::Cloudberry,K::PostgreSQL,"cloudberry","Apache Cloudberry",5432,"postgres","postgres"},
    {K::IvorySql,K::PostgreSQL,"ivorysql","IvorySQL",1521,"ivorysql","ivorysql"},
    {K::OpenTenBase,K::PostgreSQL,"opentenbase","OpenTenBase",11000,"opentenbase","postgres"},
    {K::GBase8c,K::PostgreSQL,"gbase8c","南大通用 GBase 8c",5432,"gbase","postgres"},
    {K::KwDb,K::PostgreSQL,"kwdb","KWDB",26257,"root","defaultdb"},
    {K::HighGo,K::PostgreSQL,"highgo","瀚高 HighGo",5866,"highgo","highgo"},
    {K::Vastbase,K::PostgreSQL,"vastbase","海量 Vastbase",5432,"vastbase","postgres"},
    {K::QuestDb,K::PostgreSQL,"questdb","QuestDB",8812,"admin","qdb"},
    {K::TimescaleDb,K::PostgreSQL,"timescaledb","TimescaleDB",5432,"postgres","postgres"},
    {K::RisingWave,K::PostgreSQL,"risingwave","RisingWave",4566,"root","dev"},
    {K::Materialize,K::PostgreSQL,"materialize","Materialize",6875,"materialize","materialize"}
};
}

const QVector<NativeWireProfile> &nativeWireProfiles() { return profiles; }

const NativeWireProfile *nativeWireProfile(DatabaseKind kind) {
    const auto entry = std::find_if(profiles.cbegin(),profiles.cend(),[kind](const auto &profile) {
        return profile.kind == kind;
    });
    return entry == profiles.cend() ? nullptr : &*entry;
}
}
