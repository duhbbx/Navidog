#include "frontends.hpp"
#include <unordered_map>
#include <unordered_set>

namespace navidog::sql::compiler {

void FlinkParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
}

bool FlinkParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("<") || type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "ROW")
    return WarehouseSqlParser::specializedTypeArguments(type);
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Flink row type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  auto row = std::make_shared<BasicTypeSpec<QualifiedName>::Structured>();
  row->kind = StructuredTypeKind::Row;
  expect("<");
  do {
    if (row->names.size() >= context_.options.limits.columnsPerQuery)
      fail("Flink row type field count exceeds the limit", DiagnosticCode::ResourceLimit);
    row->names.push_back({namePart()});
    row->fields.push_back(typeSpec());
  } while (eat(","));
  expect(">");
  type.structured = std::move(row);
  return true;
}

bool FlinkParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (eat("COMMENT")) {
    if (column.comment || current().kind != TokenKind::String) fail("expected one Flink column comment string");
    column.comment = take().value;
    return true;
  }
  if (!eat("METADATA")) return false;
  if (column.flinkMetadata) fail("duplicate Flink METADATA declaration");
  auto &metadata = column.flinkMetadata.emplace();
  if (eat("FROM")) {
    if (current().kind != TokenKind::String) fail("Flink metadata key must be a string literal");
    metadata.key = take().value;
  }
  metadata.virtualColumn = eat("VIRTUAL");
  return true;
}

void FlinkParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey)
    fail("Flink table constraints support PRIMARY KEY NOT ENFORCED");
  expect("NOT");
  expect("ENFORCED");
  constraint.notEnforced = true;
}

bool FlinkParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  auto &layout = ddl.flinkLayout.emplace();
  if (eat("(")) {
    do {
      syntaxNode();
      if (at("WATERMARK") && at("FOR", 1)) {
        if (layout.watermark) fail("only one Flink watermark can be declared per table");
        take();
        expect("FOR");
        const auto column = namePart();
        expect("AS");
        const auto value = expression();
        requireScalar(value);
        layout.watermark = BasicFlinkLayout<NamePart>::Watermark{column, value, column.range};
      } else if (constraintStart()) {
        ddl.constraints.push_back(constraintSpec());
      } else if (nameToken() && at("AS", 1)) {
        auto &column = ddl.definitions.emplace_back();
        column.name = namePart();
        expect("AS");
        column.generated = expression();
        requireScalar(column.generated);
        if (at("COMMENT")) customColumnOption(column);
        column.origin = {column.name.range.begin, previous().range.end};
      } else {
        ddl.definitions.push_back(columnSpec());
      }
    } while (eat(","));
    expect(")");
  }
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("Flink table comment must be a string literal");
    ddl.tableComment = take().value;
  }
  if (eat("PARTITIONED")) {
    expect("BY");
    columnList(layout.partitionColumns);
    for (const auto &name : layout.partitionColumns) layout.partitionOrigins.push_back(name.range);
  }
  if (eat("WITH")) {
    expect("(");
    do {
      if (layout.options.size() >= context_.options.limits.columnsPerQuery)
        fail("Flink table option count exceeds the limit", DiagnosticCode::ResourceLimit);
      if (current().kind != TokenKind::String) fail("Flink table option name must be a string literal");
      const auto name = take();
      expect("=");
      if (current().kind != TokenKind::String) fail("Flink table option value must be a string literal");
      const auto value = take();
      layout.options.push_back({name.value, value.value, {name.range.begin, value.range.end}});
    } while (eat(","));
    expect(")");
  }
  if (eat("AS")) statement.source = storeQuery(select(false, true));
  else if (ddl.definitions.empty()) fail("Flink CREATE TABLE requires columns or AS SELECT");
  return true;
}

void validateFlinkLayouts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->flinkLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.flinkLayout;
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::unordered_map<std::string_view, const Column *> columns;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (!columns.emplace(column.name, &column).second)
        c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Flink table column: " + column.name);
      if (column.generated) {
        const auto &value = query.expressions.at(column.generated);
        if (value.kind == ExprKind::Name && value.name.size() == 1 && value.name.front() == column.name)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Flink computed column references itself");
      }
    }
    const auto report = [&](SourceRange origin, const std::string &message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, message);
    };
    if (layout.watermark) {
      const auto &watermark = *layout.watermark;
      const auto column = columns.find(watermark.column);
      if (column == columns.end()) {
        if (!query.source) c.report(DiagnosticCode::UnknownColumn, watermark.columnOrigin,
                                    "unknown Flink watermark column: " + watermark.column);
      } else if (!column->second->generated) {
        const auto type = resolveDeclaredType(column->second->type, Dialect::Flink).type;
        if (type.family != TypeFamily::Unknown && (type.family != TypeFamily::Timestamp ||
            type.arrayDimensions || type.precision.value_or(6) > 3))
          report(watermark.columnOrigin, "Flink watermark column must be a timestamp with at most millisecond precision");
      }
      const auto &value = query.expressions.at(watermark.expression);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
          (type.family != TypeFamily::Timestamp || type.arrayDimensions))
        report(value.origin, "Flink watermark expression must produce a timestamp");
    }
    bool primarySeen = false;
    const auto checkPrimary = [&](const auto &constraint) {
      checkStop(c);
      if (constraint.kind != ConstraintKind::PrimaryKey) return;
      if (primarySeen) report(constraint.origin, "multiple Flink primary keys in one table");
      primarySeen = true;
      std::unordered_set<std::string_view> seen;
      for (const auto &key : constraint.columns) {
        if (!seen.insert(key).second) report(constraint.origin, "duplicate Flink primary key column: " + key);
        const auto found = columns.find(key);
        if (found == columns.end()) {
          if (!query.source) c.report(DiagnosticCode::UnknownColumn, constraint.origin, "unknown Flink primary key column: " + key);
        } else if (found->second->generated || found->second->flinkMetadata) {
          report(constraint.origin, "Flink primary key requires physical columns: " + key);
        }
      }
    };
    for (const auto &constraint : ddl.constraints) checkPrimary(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) checkPrimary(constraint);
    std::unordered_set<std::string_view> partitionColumns;
    for (std::size_t i = 0; i < layout.partitionColumns.size(); ++i) {
      const auto &name = layout.partitionColumns[i];
      const auto origin = layout.partitionOrigins[i];
      if (!partitionColumns.insert(name).second) report(origin, "duplicate Flink partition column: " + name);
      const auto found = columns.find(name);
      if (found == columns.end() && !query.source)
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown Flink partition column: " + name);
    }
  }
}
} // namespace navidog::sql::compiler
