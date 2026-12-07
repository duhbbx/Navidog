#include "quesail/nebula_design.hpp"

#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString nameOf(const QString& name) {
    static const QRegularExpression valid(R"(\A[A-Za-z_][A-Za-z0-9_]{0,127}\z)");
    if (!valid.match(name).hasMatch())
        fail("请输入 1 至 128 位英文字母、数字或下划线组成的名称，名称不能以数字开头。");
    return quoteIdentifier(name,DatabaseKind::NebulaGraph);
}
}

QString nebulaSpaceDdl(NebulaSpaceAction action,const QString& name,const QString& source,
                       int partitions,int replicas,int vertexIdLength) {
    const auto space=nameOf(name);
    if (action==NebulaSpaceAction::Drop) return "DROP SPACE "+space;
    if (action==NebulaSpaceAction::CloneSchema) {
        if (name==source) fail("复制图空间需要不同的名称。");
        return "CREATE SPACE "+space+" AS "+nameOf(source);
    }
    if (partitions<1 || partitions>65536 || replicas<1 || replicas>9 || (replicas%2)==0 ||
        vertexIdLength<0 || vertexIdLength>4096)
        fail("请输入有效的分区数、奇数副本数和点 ID 长度。长度 0 表示 INT64。");
    const auto type=vertexIdLength==0 ? QString("INT64") : QString("FIXED_STRING(%1)").arg(vertexIdLength);
    return QString("CREATE SPACE %1 (partition_num=%2, replica_factor=%3, vid_type=%4)")
        .arg(space).arg(partitions).arg(replicas).arg(type);
}

QString nebulaSchemaDdl(NebulaSchemaAction action,bool edge,const QString& name,
                        const QString& field,const QString& type,bool nullable) {
    const auto target=QString(edge?"EDGE ":"TAG ")+nameOf(name);
    if (action==NebulaSchemaAction::Drop) return "DROP "+target;
    if (action==NebulaSchemaAction::DropProperty) return "ALTER "+target+" DROP ("+nameOf(field)+")";
    if (action==NebulaSchemaAction::Create && field.isEmpty()) return "CREATE "+target+"()";
    const auto valueType=type.trimmed().toUpper();
    static const QRegularExpression valid(
        R"(\A(?:BOOL|INT8|INT16|INT32|INT64|FLOAT|DOUBLE|STRING|FIXED_STRING\([1-9][0-9]{0,3}\)|DATE|TIME|DATETIME|TIMESTAMP)\z)");
    if (!valid.match(valueType).hasMatch()) fail("请选择支持的 NebulaGraph 属性类型。");
    const auto definition=" ("+nameOf(field)+" "+valueType+(nullable?" NULL":" NOT NULL")+")";
    if (action==NebulaSchemaAction::Create) return "CREATE "+target+definition;
    return "ALTER "+target+(action==NebulaSchemaAction::AddProperty?" ADD":" CHANGE")+definition;
}
}
