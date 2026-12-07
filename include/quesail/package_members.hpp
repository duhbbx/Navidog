#pragma once
#include "package_design.hpp"
namespace quesail {
bool supportsPackageMembers(DatabaseKind);
CatalogNode packageMemberBody(const CatalogNode&);
CatalogResult loadPackageMembers(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readPackageMember(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDesignResult applyPackageMember(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool,const Cancellation&);
QVector<CatalogNode> readFirebirdPackageParameters(Database&,const CatalogNode&,const Cancellation&);
}
