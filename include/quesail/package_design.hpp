#pragma once
#include "source_design.hpp"
namespace quesail {
inline bool isPackageObject(const QString &kind) {
    return kind == "package" || kind == "packageSpec" || kind == "packageBody";
}
bool supportsPackages(DatabaseKind);
bool usesOraclePackages(DatabaseKind);
struct HighGoPackageCatalog {
    QString table;
    QString bodyTable;
    QString bodySource;
    QString definer;
    bool hasCollation = false;
};
std::optional<HighGoPackageCatalog> highGoPackageCatalog(Database &, const Cancellation &);
bool ivorySqlPackageMode(Database &, const Cancellation &);
bool mogDbPackageMode(Database &, const Cancellation &);
bool supportsPackageCompile(DatabaseKind);
bool supportsPackageBodyDrop(DatabaseKind);
bool packageFolderParent(const ConnectionProfile &, const CatalogNode &);
void verifyPackageWriteScope(Database &, const ConnectionProfile &,
                             const CatalogNode &, const Cancellation &);
QString packageKeyword(const QString &kind);
QString packageTemplate(const ConnectionProfile &, const CatalogNode &);
QString packageDefinitionSql(const ConnectionProfile &, const CatalogNode &);
QString packageScript(Database &, const ConnectionProfile &,
                      const CatalogNode &, const Cancellation &);
QString packageDropSql(const ConnectionProfile &, const CatalogNode &);
QString packageCompileSql(const ConnectionProfile &, const CatalogNode &);
void recompileFirebirdPackage(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void validateStoredPgPackage(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void requirePolarPackageVersion(Database&, const Cancellation&, const QString& minimum, const QString& operation);
QString rewritePackageTarget(const QString &, const ConnectionProfile &,
                             const CatalogNode &);
QString preparePackageSql(const QString &, const ConnectionProfile &,
                          const CatalogNode &, bool replace);
CatalogResult loadPackageCatalog(Database &, const ConnectionProfile &,
                                 const CatalogNode &, const Cancellation &);
SourceDefinition readPackageDefinition(Database &, const ConnectionProfile &,
                                       const CatalogNode &,
                                       const Cancellation &);
SourceDesignResult applyPackageChanges(const ConnectionProfile &,
                                       const SourceDefinition &,
                                       const CatalogNode &, const QString &,
                                       bool, const Cancellation &);
// The caller owns the worker-thread session; also used with owned test
// databases.
SourceDesignResult applyPackageChanges(Database &, const ConnectionProfile &,
                                       const SourceDefinition &,
                                       const CatalogNode &, const QString &,
                                       bool, const Cancellation &);
} // namespace quesail
