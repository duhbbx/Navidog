#pragma once

#include "navidog/catalog.hpp"

namespace navidog {

enum class NebulaSpaceAction { Create, CloneSchema, Drop };
enum class NebulaSchemaAction { Create, AddProperty, ChangeProperty, DropProperty, Drop };

QString nebulaSpaceDdl(NebulaSpaceAction, const QString& name, const QString& source,
                       int partitions, int replicas, int vertexIdLength);
QString nebulaSchemaDdl(NebulaSchemaAction, bool edge, const QString& name,
                        const QString& field, const QString& type, bool nullable);

}
