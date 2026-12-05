#include "frontends.hpp"

namespace navidog::sql::compiler {
bool CloudberryParser::customAliasBoundary() const {
  return at("DISTRIBUTED") && (at("BY", 1) || at("RANDOMLY", 1) || at("REPLICATED", 1));
}

bool CloudberryParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("DISTRIBUTED")) return false;
  if (ddl.mppLayout) fail("duplicate Cloudberry distribution policy", DiagnosticCode::InvalidQueryShape);
  auto &layout = ddl.mppLayout.emplace();
  layout.origin.begin = previous().range.begin;
  if (eat("RANDOMLY")) {
    layout.cloudberryDistribution = CloudberryDistribution::Random;
  } else if (eat("REPLICATED")) {
    layout.cloudberryDistribution = CloudberryDistribution::Replicated;
    layout.replicated = true;
  } else {
    expect("BY");
    expect("(");
    layout.cloudberryDistribution = CloudberryDistribution::Hash;
    do {
      if (layout.distributionColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("Cloudberry distribution key exceeds the column limit", DiagnosticCode::ResourceLimit);
      layout.distributionColumns.push_back(namePart());
      auto &operatorClass = layout.distributionOperatorClasses.emplace_back();
      if (!at(",") && !at(")")) operatorClass = qualifiedName();
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

bool CloudberryParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("SET") || !at("DISTRIBUTED", 1)) return false;
  take();
  return customTableOption(ddl);
}

void CloudberryParser::createTableQueryTail(DdlSyntax &ddl) {
  if (eat("WITH")) {
    ddl.withNoData = eat("NO");
    expect("DATA");
  }
  customTableOption(ddl);
}

bool RisingWaveParser::customAliasBoundary() const {
  return at("EMIT") && at("ON", 1);
}

bool RisingWaveParser::customTableElement(DdlSyntax &ddl) {
  if (!at("WATERMARK") || !at("FOR", 1)) return false;
  if (ddl.risingWaveWatermark)
    fail("the table already has a RisingWave watermark", DiagnosticCode::InvalidQueryShape);
  auto &watermark = ddl.risingWaveWatermark.emplace();
  watermark.origin.begin = take().range.begin;
  expect("FOR");
  watermark.column = namePart();
  watermark.columnOrigin = watermark.column.range;
  expect("AS");
  watermark.expression = expression();
  requireScalar(watermark.expression);
  if (eat("WITH")) {
    expect("TTL");
    watermark.withTtl = true;
  }
  watermark.origin.end = previous().range.end;
  return true;
}

bool RisingWaveParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("APPEND")) return false;
  if (ddl.risingWaveAppendOnly) fail("duplicate RisingWave APPEND ONLY", DiagnosticCode::InvalidQueryShape);
  expect("ONLY");
  ddl.risingWaveAppendOnly = true;
  return true;
}

void RisingWaveParser::materializedViewQueryTail(DdlSyntax &ddl) {
  if (!eat("EMIT")) return;
  expect("ON");
  if (eat("UPDATE")) {
    ddl.risingWaveEmit = RisingWaveEmit::OnUpdate;
    return;
  }
  expect("WINDOW");
  expect("CLOSE");
  ddl.risingWaveEmit = RisingWaveEmit::OnWindowClose;
}

void MaterializeParser::materializedViewOptions(DdlSyntax &ddl) {
  if (!at("IN") && !at("WITH")) return;
  auto &view = ddl.materializeView.emplace();
  if (eat("IN")) {
    expect("CLUSTER");
    view.cluster = namePart();
  }
  if (!eat("WITH")) return;
  expect("(");
  do {
    if (eat("ASSERT")) {
      expect("NOT");
      expect("NULL");
      if (view.assertNotNull.size() >= context_.options.limits.columnsPerQuery)
        fail("Materialize assertion count exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto column = namePart();
      view.assertNotNull.push_back({column, column.range});
    } else {
      if (!view.partitionBy.empty()) fail("duplicate Materialize PARTITION BY", DiagnosticCode::InvalidQueryShape);
      expect("PARTITION");
      expect("BY");
      std::vector<NamePart> columns;
      columnList(columns);
      for (const auto &column : columns) view.partitionBy.push_back({column, column.range});
    }
  } while (eat(","));
  expect(")");
}

void MaterializeParser::materializedViewQueryTail(DdlSyntax &) {
  if (at("WITH")) fail("Materialize does not support WITH DATA on materialized views");
}
} // namespace navidog::sql::compiler
