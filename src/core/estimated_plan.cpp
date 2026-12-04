#include "navidog/estimated_plan.hpp"
#include "navidog/types.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace navidog {
namespace {
std::optional<double> number(const QJsonValue &v) {
  bool ok = v.isDouble();
  double n = ok ? v.toDouble() : v.toString().toDouble(&ok);
  if (!ok || !std::isfinite(n) || n < 0)
    return {};
  return n;
}
std::optional<double> number(const QString &v) { return number(QJsonValue(v)); }
QString shortValue(const QJsonValue &v) {
  if (v.isString())
    return v.toString().left(2048);
  if (v.isDouble())
    return QString::number(v.toDouble(), 'g', 15);
  if (v.isBool())
    return v.toBool() ? "true" : "false";
  if (v.isNull())
    return "null";
  return QString::fromUtf8(
             v.isArray()
                 ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                 : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact))
      .left(2048);
}
struct Decoder {
  EstimatedPlan &plan;
  PlanParseLimits limits;
  int add(EstimatedPlanNode node, int parent, int depth) {
    if (plan.nodes.size() >= limits.maxNodes || depth > limits.maxDepth)
      throw std::runtime_error("计划节点或层级超过显示解析限额");
    const auto id = int(plan.nodes.size());
    plan.nodes.append(std::move(node));
    if (parent >= 0)
      plan.nodes[parent].children.append(id);
    else
      plan.roots.append(id);
    return id;
  }
  void dameng(const QueryResult &result) {
    const auto columns = result.columns;
    const int level = columns.indexOf("LEVEL_ID");
    const int operation = columns.indexOf("OPERATION");
    if (level < 0 || operation < 0)
      throw std::runtime_error("达梦计划缺少 LEVEL_ID 或 OPERATION");
    const int table = columns.indexOf("TAB_NAME");
    const int index = columns.indexOf("IDX_NAME");
    const int rows = columns.indexOf("ROW_NUMS");
    const int bytes = columns.indexOf("BYTES");
    const int cost = columns.indexOf("COST");
    QVector<int> stack;
    int rootLevel = -1;
    for (const auto &row : result.rows) {
      if (row.size() != columns.size())
        throw std::runtime_error("达梦计划列数不一致");
      bool valid = false;
      const int nativeLevel = row[level].toInt(&valid);
      if (!valid || nativeLevel < 0 || row[operation].toString().isEmpty())
        throw std::runtime_error("达梦计划行缺少层级或算子");
      if (rootLevel < 0)
        rootLevel = nativeLevel;
      const int depth = nativeLevel - rootLevel;
      if (depth < 0 || depth > stack.size())
        throw std::runtime_error("达梦计划缺少父节点");
      stack.resize(depth);
      EstimatedPlanNode node;
      node.operation = row[operation].toString();
      node.object = row.value(table).toString();
      node.index = row.value(index).toString();
      node.rows = number(QJsonValue(row.value(rows).toString()));
      node.rowBytes = number(QJsonValue(row.value(bytes).toString()));
      node.totalCost = number(QJsonValue(row.value(cost).toString()));
      for (int col = 0; col < columns.size(); ++col)
        if (!row[col].isNull())
          node.properties.insert(columns[col], row[col].toString().left(2048));
      stack << add(std::move(node), stack.isEmpty() ? -1 : stack.back(), depth);
    }
  }
  void damengText(const QString &text) {
    static const QRegularExpression linePattern(
        QStringLiteral(R"(^\s*(\d+)( +)#\s*([^:\r\n]+?)\s*:\s*\[\s*([0-9.eE+-]+)\s*,\s*([0-9.eE+-]+)\s*,\s*([0-9.eE+-]+)\s*\]\s*;?\s*(.*)$)"));
    static const QRegularExpression tablePattern(
        QStringLiteral(R"(^table\(([^()]+)\)(?:[,;]|$))"), QRegularExpression::CaseInsensitiveOption);
    QVector<int> stack;
    int rootIndent = -1;
    int expectedLine = 1;
    for (const auto &line : text.split('\n')) {
      const auto input = line.trimmed();
      if (input.isEmpty()) continue;
      if (input.startsWith("Predicate Information", Qt::CaseInsensitive) && !stack.isEmpty()) break;
      const auto fields = linePattern.match(line);
      if (!fields.hasMatch() || fields.captured(1).toInt() != expectedLine++)
        throw std::runtime_error("达梦文本计划行格式无效");
      const auto indent = int(fields.capturedEnd(2)); // Position of the native # marker.
      if (rootIndent < 0) rootIndent = indent;
      const auto relative = indent - rootIndent;
      if (relative < 0 || relative % 2 || relative / 2 > stack.size())
        throw std::runtime_error("达梦文本计划层级无效");
      const auto depth = relative / 2;
      stack.resize(depth);
      EstimatedPlanNode node;
      node.operation = fields.captured(3).trimmed();
      node.totalCost = number(fields.captured(4));
      node.rows = number(fields.captured(5));
      node.rowBytes = number(fields.captured(6));
      auto details = fields.captured(7).trimmed();
      if (!details.isEmpty()) {
        const auto table = tablePattern.match(details);
        if (table.hasMatch()) node.object = table.captured(1).trimmed();
        node.properties.insert("Details", details.left(2048));
      }
      stack << add(std::move(node), stack.isEmpty() ? -1 : stack.back(), depth);
    }
  }
  void postgres(const QJsonObject &object, int parent, int depth) {
    EstimatedPlanNode node;
    node.operation = object["Node Type"].toString();
    if (node.operation.isEmpty())
      throw std::runtime_error("PostgreSQL 计划缺少 Node Type");
    const auto schema = object["Schema"].toString();
    node.object = object["Relation Name"].toString();
    if(!schema.isEmpty() && !node.object.isEmpty())node.object=schema+"."+node.object;
    node.index = object["Index Name"].toString();
    node.alias = object["Alias"].toString();
    node.rows = number(object["Plan Rows"]);
    node.startupCost = number(object["Startup Cost"]);
    node.totalCost = number(object["Total Cost"]);
    node.rowBytes = number(object["Plan Width"]);
    for (auto it = object.begin(); it != object.end(); ++it)
      if (it.key() != "Plans")
        node.properties.insert(it.key(), shortValue(it.value()));
    auto id = add(std::move(node), parent, depth);
    for (const auto &child : object["Plans"].toArray()) {
      if (!child.isObject())
        throw std::runtime_error("PostgreSQL Plans 格式不正确");
      postgres(child.toObject(), id, depth + 1);
    }
  }
  void firebird(const QString &planText) {
    static const QRegularExpression objectPattern(QStringLiteral(
        R"PLAN(^(Table|Index) "((?:[^"]|"")*)"(?: as "((?:[^"]|"")*)")?)PLAN"));
    QVector<int> ancestors;
    for (const auto &line : planText.split('\n')) {
      const auto trimmed = line.trimmed();
      if (trimmed.isEmpty()) continue;
      const int indent = int(line.indexOf(trimmed));
      if (indent < 0 || indent % 4 || (indent && !trimmed.startsWith("-> ")))
        throw std::runtime_error("Firebird 执行计划缩进无效");
      const int depth = indent / 4;
      if (depth > ancestors.size()) throw std::runtime_error("Firebird 执行计划缺少父节点");
      ancestors.resize(depth);
      const auto label = depth ? trimmed.mid(3) : trimmed;
      EstimatedPlanNode node;
      node.operation = label.left(2048);
      const auto match = objectPattern.match(label);
      if (match.hasMatch()) {
        const auto decoded = [&](int group) {
          return match.captured(group).replace(QString(2, QChar('"')), QString(QChar('"')));
        };
        if (match.captured(1) == "Table") {
          node.object = decoded(2);
          node.alias = decoded(3);
        } else {
          node.index = decoded(2);
        }
      }
      ancestors << add(std::move(node), ancestors.isEmpty() ? -1 : ancestors.back(), depth);
    }
  }
  void trino(const QJsonObject &object, int parent, int depth, const QString &fragment) {
    EstimatedPlanNode node;
    node.operation = object.value("name").toString().trimmed().left(256);
    if (node.operation.isEmpty() || !object.value("children").isArray())
      throw std::runtime_error("Trino 计划缺少算子或子节点");
    node.properties.insert("fragment", fragment.left(64));
    node.properties.insert("id", shortValue(object.value("id")));
    const auto descriptor = object.value("descriptor").toObject();
    node.object = descriptor.value("table").toString().left(2048);
    for (auto item = descriptor.begin(); item != descriptor.end(); ++item)
      node.properties.insert(item.key().left(256), shortValue(item.value()));
    const auto costs = object.value("estimates").toArray();
    if (!costs.isEmpty()) {
      // Multiple estimates describe distinct parts of fused operators. The
      // last estimate describes the final output and its row/byte counts.
      const auto estimate = costs.last().toObject();
      node.rows = number(estimate.value("outputRowCount"));
      const auto bytes = number(estimate.value("outputSizeInBytes"));
      if (bytes && node.rows && *node.rows > 0) node.rowBytes = number(QJsonValue(*bytes / *node.rows));
      node.properties.insert("estimates", shortValue(costs));
    }
    if (object.value("details").isArray())
      node.properties.insert("details", shortValue(object.value("details")));
    const int id = add(std::move(node), parent, depth);
    for (const auto &element : object.value("children").toArray()) {
      if (!element.isObject()) throw std::runtime_error("Trino 计划包含无效子节点");
      trino(element.toObject(), id, depth + 1, fragment);
    }
  }
  void presto(const QString &text) {
    static const QRegularExpression header(QStringLiteral(R"(^Fragment ([0-9]+) \[(.*)\]$)"));
    static const QRegularExpression child(QStringLiteral(R"(^ {4}((?:[│ ] {2})*)[├└]─ (\S.*)$)"));
    static const QRegularExpression relation(QStringLiteral(R"(\btable\s*=\s*([^,\]]+))"));
    static const QRegularExpression estimates(QStringLiteral(R"(\brows:\s*([0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?|\?)\s*\()"));
    QVector<int> ancestors;
    QString fragment, partition;
    for (const auto &line : text.split(u'\n')) {
      if (const auto section = header.match(line.trimmed()); section.hasMatch()) {
        if (!fragment.isEmpty() && ancestors.isEmpty()) throw std::runtime_error("PrestoSQL 计划分片缺少根算子");
        fragment = section.captured(1);
        partition = section.captured(2);
        ancestors.clear();
        continue;
      }
      if (fragment.isEmpty() || !line.startsWith(QLatin1String("    "))) continue;
      const auto branch = child.match(line);
      const auto content = line.mid(4);
      QString description;
      int depth = 0;
      if (branch.hasMatch()) {
        depth = 1 + int(branch.capturedLength(1) / 3);
        description = branch.captured(2);
      } else if (ancestors.isEmpty() && !content.isEmpty() && content[0].isUpper() &&
                 !content.startsWith("Output layout:") && !content.startsWith("Output partitioning:") &&
                 !content.startsWith("Stage Execution Strategy:")) {
        description = content;
      } else if (!ancestors.isEmpty()) {
        auto details = content.trimmed();
        if (details.startsWith(u'│')) details = details.mid(1).trimmed();
        if (!details.startsWith("Estimates:")) continue;
        auto &node = plan.nodes[ancestors.back()];
        node.properties.insert("estimates", details.left(2048));
        for (auto matches = estimates.globalMatch(details); matches.hasNext();)
          node.rows = number(matches.next().captured(1));
        continue;
      }
      if (description.isEmpty()) continue;
      if (depth > ancestors.size()) throw std::runtime_error("PrestoSQL 计划缺少父算子");
      ancestors.resize(depth);
      EstimatedPlanNode node;
      const auto attributes = description.indexOf(u'[');
      node.operation = description.left(attributes < 0 ? description.size() : attributes).trimmed().left(256);
      if (node.operation.isEmpty()) throw std::runtime_error("PrestoSQL 计划缺少算子名称");
      node.properties.insert("fragment", fragment.left(64));
      node.properties.insert("partitioning", partition.left(256));
      if (attributes >= 0) node.properties.insert("attributes", description.mid(attributes).left(2048));
      if (const auto table = relation.match(description); table.hasMatch()) node.object = table.captured(1).trimmed().left(2048);
      ancestors << add(std::move(node), ancestors.isEmpty() ? -1 : ancestors.back(), depth);
    }
    if (!fragment.isEmpty() && ancestors.isEmpty()) throw std::runtime_error("PrestoSQL 计划分片缺少根算子");
  }
  void duck(const QJsonObject &object, int parent, int depth) {
    EstimatedPlanNode node;
    node.operation = object.value("name").toString().trimmed();
    if (node.operation.isEmpty()) throw std::runtime_error("DuckDB 计划缺少算子名称");
    const auto properties = object.value("extra_info").toObject();
    node.object = properties.value("Table").toString();
    node.rows = number(properties.value("Estimated Cardinality"));
    for (auto it = properties.begin(); it != properties.end(); ++it)
      node.properties.insert(it.key(), shortValue(it.value()));
    const int id = add(std::move(node), parent, depth);
    for (const auto &child : object.value("children").toArray())
      duck(child.toObject(), id, depth + 1);
  }
  void mongoStage(const QJsonObject &object, int parent, int depth) {
    if (depth > limits.maxDepth) throw std::runtime_error("MongoDB 计划层级超过限额");
    const auto nested = object.value("queryPlan").toObject();
    if (!nested.isEmpty()) {
      mongoStage(nested, parent, depth + 1);
      return;
    }
    EstimatedPlanNode node;
    node.operation = object.value("stage").toString();
    if (node.operation.isEmpty()) return;
    node.index = object.value("indexName").toString();
    const auto childKeys = QStringList{"inputStage", "inputStages", "outerStage", "innerStage",
                                       "thenStage", "elseStage", "child", "children", "shards"};
    for (auto it = object.begin(); it != object.end(); ++it)
      if (!childKeys.contains(it.key())) node.properties.insert(it.key(), shortValue(it.value()));
    const int id = add(std::move(node), parent, depth);
    for (const auto &key : childKeys) {
      const auto child = object.value(key);
      if (child.isObject()) mongoStage(child.toObject(), id, depth + 1);
      for (const auto &entry : child.toArray()) {
        const auto shard = entry.toObject();
        const auto query = shard.value("winningPlan");
        mongoStage(query.isObject() ? query.toObject() : shard, id, depth + 1);
      }
    }
  }
  void mongo(const QJsonObject &document) {
    auto winningPlan = [](const QJsonObject &object) {
      return object.value("queryPlanner").toObject().value("winningPlan").toObject();
    };
    mongoStage(winningPlan(document), -1, 0);
    for (const auto &item : document.value("stages").toArray()) {
      const auto entry = item.toObject();
      for (auto it = entry.begin(); it != entry.end(); ++it) {
        if (!it.key().startsWith('$')) continue;
        EstimatedPlanNode node;
        node.operation = it.key();
        node.properties.insert("stage", shortValue(it.value()));
        const int id = add(std::move(node), -1, 0);
        mongoStage(winningPlan(it.value().toObject()), id, 1);
      }
    }
  }
  void cockroach(const QueryResult &result) {
    QVector<int> path;
    QMap<QString, QString> summary;
    const QChar bullet(0x2022);
    const QChar vertical(0x2502);
    const QChar branch(0x251c);
    const QChar corner(0x2514);
    const QChar horizontal(0x2500);
    for (const auto &row : result.rows) {
      for (const auto &line : row.value(0).toString().split('\n')) {
        decltype(line.size()) cursor = 0;
        while (cursor < line.size() && (line[cursor] == u' ' || line[cursor] == vertical ||
               line[cursor] == branch || line[cursor] == corner || line[cursor] == horizontal))
          ++cursor;
        if (cursor == line.size()) continue;
        const auto text = line.mid(cursor).trimmed();
        if (line[cursor] == bullet) {
          const int depth = int(cursor / 4);
          if (cursor % 4 != 0 || depth > path.size() || text.size() < 2)
            throw std::runtime_error("CockroachDB 计划含未知层级");
          path.resize(depth);
          EstimatedPlanNode node;
          node.operation = text.mid(1).trimmed().left(2048);
          path << add(std::move(node), path.isEmpty() ? -1 : path.back(), depth);
          continue;
        }
        const auto split = text.indexOf(u':');
        if (split <= 0) continue;
        const auto key = text.left(split).left(128);
        const auto value = text.mid(split + 1).trimmed().left(2048);
        if (!cursor || path.isEmpty()) {
          if ((plan.nodes.isEmpty() || key == "index recommendations") && summary.size() < 64)
            summary.insert(key, value);
          continue;
        }
        auto &node = plan.nodes[path.back()];
        node.properties.insert(key, value);
        if (key == "table") {
          const auto separator = value.indexOf(u'@');
          if (separator > 0 && separator + 1 < value.size() && separator == value.lastIndexOf(u'@')) {
            node.object = value.left(separator);
            node.index = value.mid(separator + 1);
          } else {
            node.object = value;
          }
        } else if (key == "estimated row count") {
          auto count = value.section(u' ', 0, 0);
          count.remove(u',');
          node.rows = number(count);
        } else if (key == "cost") {
          node.totalCost = number(value);
        }
      }
    }
    if (!plan.roots.isEmpty()) {
      auto &details = plan.nodes[plan.roots.front()].properties;
      for (auto item = summary.cbegin(); item != summary.cend(); ++item)
        details.insert(item.key(), item.value());
    }
  }
  void analyticalFragments(const QueryResult &result) {
    static const QRegularExpression fragment(QStringLiteral("^PLAN FRAGMENT\\b.*"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression operation(QStringLiteral("^\\s*[+| -]*(\\d+:\\s*\\S.*)$"));
    int group = -1;
    for (const auto &row : result.rows) for (const auto &line : row.value(0).toString().split('\n')) {
      const auto text = line.trimmed();
      if (text.isEmpty()) continue;
      EstimatedPlanNode node;
      if (fragment.match(text).hasMatch()) {
        node.operation = text.left(2048);
        group = add(std::move(node), -1, 0);
      } else {
        const auto expected = operation.match(line);
        if (!expected.hasMatch()) continue;
        node.operation = expected.captured(1).left(2048);
        add(std::move(node), group, group < 0 ? 0 : 1);
      }
    }
  }
  void mysql(const QJsonValue &value, int parent, int depth,
             const QString &label) {
    if (depth > limits.maxDepth)
      throw std::runtime_error("MySQL 计划层级超过限额");
    if (value.isArray()) {
      int id = parent;
      if (label == "nested_loop") {
        EstimatedPlanNode n;
        n.operation = "Nested Loop";
        id = add(n, parent, depth);
      }
      for (const auto &v : value.toArray())
        mysql(v, id, depth + 1, {});
      return;
    }
    if (!value.isObject())
      return;
    const auto object = value.toObject();
    int id = parent;
    const bool operation = !label.isEmpty() || object.contains("operation");
    if (operation) {
      EstimatedPlanNode node;
      node.operation = object["operation"].toString();
      if (node.operation.isEmpty())
        node.operation = label;
      if (label == "table")
        node.operation = "Table Access · " + object["access_type"].toString();
      node.object = object["table_name"].toString();
      node.index = object["key"].toString();
      if(node.index.isEmpty())node.index=object["index_name"].toString();
      node.alias=object["alias"].toString();
      node.rows = number(object["rows_produced_per_join"]);
      if (!node.rows)
        node.rows = number(object["rows_examined_per_scan"]);
      if (!node.rows)
        node.rows = number(object["rows"]);
      const auto costs = object["cost_info"].toObject();
      node.totalCost = number(costs["query_cost"]);
      if (!node.totalCost)
        node.totalCost = number(costs["prefix_cost"]);
      if (!node.totalCost)
        node.totalCost = number(object["estimated_total_cost"]);
      if(!node.totalCost)node.totalCost=number(object["cost"]);
      if (!node.rows)
        node.rows = number(object["estimated_rows"]);
      for (auto it = object.begin(); it != object.end(); ++it)
        if (!it.value().isObject() && !it.value().isArray())
          node.properties.insert(it.key(), shortValue(it.value()));
      for (auto it = costs.begin(); it != costs.end(); ++it)
        node.properties.insert("cost_info." + it.key(), shortValue(it.value()));
      id = add(std::move(node), parent, depth);
    }
    static const QSet<QString> childKeys = {"query_plan",
                                            "query_block",
                                            "nested_loop",
                                            "table",
                                            "ordering_operation",
                                            "grouping_operation",
                                            "duplicates_removal",
                                            "buffer_result",
                                            "materialized_from_subquery",
                                            "attached_subqueries",
                                            "optimized_away_subqueries",
                                            "union_result",
                                            "query_specifications",
                                            "windowing",
                                            "windows",
                                            "inputs",
                                            "subqueries", "input", "filesort", "temporary_table", "read_sorted_file",
                                            "expression_cache", "expression-cache", "block-nl-join", "window_functions_computation", "recursive_union"};
    for (auto it = object.begin(); it != object.end(); ++it)
      if (childKeys.contains(it.key()))
        mysql(it.value(), id, depth + 1, it.key());
  }
  QSet<qint64> oceanbaseIds;
  void oceanbase(const QJsonObject &object,int parent,int depth) {
    EstimatedPlanNode node;node.operation=object["OPERATOR"].toString().trimmed();
    if(node.operation.isEmpty())throw std::runtime_error("OceanBase 计划缺少 OPERATOR");
    if(object.contains("ID")) {
      bool valid=false;auto id=object["ID"].toVariant().toString().toLongLong(&valid);
      if(!valid || id<0 || oceanbaseIds.contains(id))throw std::runtime_error("OceanBase 计划 ID 无效或重复");
      oceanbaseIds.insert(id);
    }
    node.object=object["NAME"].toString();node.rows=number(object["EST.ROWS"]);node.totalCost=number(object["COST"]);
    node.estimatedTimeUs=number(object["EST.TIME(us)"]);
    QMap<unsigned,QJsonObject> children;
    for(auto it=object.begin();it!=object.end();++it) {
      if(it.key().startsWith("CHILD_")) {
        bool valid=false;auto order=it.key().mid(6).toUInt(&valid);
        if(!valid || !order || !it.value().isObject())throw std::runtime_error("OceanBase CHILD 节点格式无效");
        children.insert(order,it.value().toObject());
      } else node.properties.insert(it.key(),shortValue(it.value()));
    }
    auto id=add(std::move(node),parent,depth);
    for(const auto &child:children)oceanbase(child,id,depth+1);
  }
  void sqlserver(const QByteArray &raw) {
    QXmlStreamReader xml(raw);
    QVector<int> stack;
    QVector<QSet<qulonglong>> queryNodeIds;
    int depth = 0;
    std::size_t tokens = 0;
    bool root = false;
    while (!xml.atEnd()) {
      const auto token = xml.readNext();
      if (++tokens > 1000000)
        throw std::runtime_error("XML 计划标记超过限额");
      if (token == QXmlStreamReader::DTD ||
          token == QXmlStreamReader::EntityReference)
        throw std::runtime_error("执行计划 XML 不允许 DTD 或外部实体");
      if (token == QXmlStreamReader::StartElement) {
        if (++depth > limits.maxDepth * 4)
          throw std::runtime_error("XML 计划层级超过限额");
        const auto tag = xml.name().toString();
        const auto attributes = xml.attributes();
        if((tag=="RelOp" || tag=="QueryPlan" || tag=="Object") && xml.namespaceUri().toString()!="http://schemas.microsoft.com/sqlserver/2004/07/showplan")
          throw std::runtime_error("SQL Server 计划结构节点命名空间不正确");
        if (!root) {
          if (tag != "ShowPlanXML" ||
              xml.namespaceUri().toString() !=
                  "http://schemas.microsoft.com/sqlserver/2004/07/showplan")
            throw std::runtime_error(
                "SQL Server ShowPlanXML 根节点或命名空间不正确");
          root = true;
        }
        if (tag == "QueryPlan")
          queryNodeIds.append(QSet<qulonglong>{});
        if (tag == "RelOp") {
          if (attributes.hasAttribute("NodeId")) {
            bool valid = false;
            auto id = attributes.value("NodeId").toString().toULongLong(&valid);
            if (!valid)
              throw std::runtime_error("SQL Server 计划 NodeId 无效");
            if (queryNodeIds.isEmpty())
              queryNodeIds.append(QSet<qulonglong>{});
            if (queryNodeIds.back().contains(id))
              throw std::runtime_error(
                  "SQL Server 同一 QueryPlan 中的 NodeId 重复");
            queryNodeIds.back().insert(id);
          }
          EstimatedPlanNode node;
          node.operation = attributes.value("PhysicalOp").toString();
          if (node.operation.isEmpty())
            node.operation = attributes.value("LogicalOp").toString();
          if (node.operation.isEmpty())
            throw std::runtime_error("SQL Server 计划算子名称缺失");
          node.rows = number(attributes.value("EstimateRows").toString());
          node.totalCost =
              number(attributes.value("EstimatedTotalSubtreeCost").toString());
          node.rowBytes = number(attributes.value("AvgRowSize").toString());
          for (const auto &a : attributes)
            node.properties.insert(a.name().toString(),
                                   a.value().toString().left(2048));
          stack.append(add(std::move(node), stack.isEmpty() ? -1 : stack.back(),
                           int(stack.size())));
        } else if (!stack.isEmpty()) {
          auto &node = plan.nodes[stack.back()];
          if (tag == "Object") {
            node.object = attributes.value("Schema").toString() + "." +
                          attributes.value("Table").toString();
            node.index = attributes.value("Index").toString();
            node.alias = attributes.value("Alias").toString();
          }
          if (tag == "ScalarOperator" &&
              attributes.hasAttribute("ScalarString") &&
              node.properties.size() < 128)
            node.properties.insert(
                "ScalarString " + QString::number(node.properties.size()),
                attributes.value("ScalarString").toString().left(2048));
          if (tag == "Warnings" || tag == "MissingIndex" ||
              tag == "PlanAffectingConvert")
            node.properties.insert(tag, "服务端计划包含此项，请检查原始 XML");
        }
      } else if (token == QXmlStreamReader::EndElement) {
        if (xml.name() == QLatin1String("RelOp") && !stack.isEmpty())
          stack.removeLast();
        if (xml.name() == QLatin1String("QueryPlan") && !queryNodeIds.isEmpty())
          queryNodeIds.removeLast();
        --depth;
      }
    }
    if (xml.hasError() || !root || plan.nodes.isEmpty())
      throw std::runtime_error("无法解析完整的 SQL Server 执行计划 XML");
  }
  void tidb(const QueryResult &result) {
    const auto idColumn = result.columns.indexOf("id");
    const auto rowsColumn = result.columns.indexOf("estRows");
    const auto objectColumn = result.columns.indexOf("access object");
    if (idColumn < 0 || rowsColumn < 0 || objectColumn < 0)
      throw std::runtime_error("TiDB 执行计划缺少 id、estRows 或 access object");
    const QChar branch{0x251c}, lastBranch{0x2514}, vertical{0x2502}, horizontal{0x2500};
    QVector<int> path;
    for (const auto &row : result.rows) {
      if (row.size() != result.columns.size())
        throw std::runtime_error("TiDB 计划行字段数量与表头不一致");
      const auto label = row[idColumn].toString();
      int offset = 0, depth = 0;
      while (offset + 1 < label.size() &&
             (label[offset] == QLatin1Char(' ') || label[offset] == vertical) &&
             label[offset + 1] == QLatin1Char(' ')) {
        offset += 2;
        ++depth;
      }
      if (offset + 1 < label.size() && (label[offset] == branch || label[offset] == lastBranch) &&
          label[offset + 1] == horizontal) {
        offset += 2;
        ++depth;
      } else if (offset != 0) {
        throw std::runtime_error("TiDB 执行计划缩进缺少分支符号");
      }
      if (depth > path.size() || label.mid(offset).trimmed().isEmpty())
        throw std::runtime_error("TiDB 执行计划缺少算子或父节点");
      path.resize(depth);
      EstimatedPlanNode node;
      node.operation = label.mid(offset).trimmed();
      node.object = row[objectColumn].toString();
      node.rows = number(row[rowsColumn].toString());
      for (int i = 0; i < result.columns.size(); ++i)
        node.properties.insert(result.columns[i], row[i].toString().left(2048));
      path.append(add(std::move(node), path.isEmpty() ? -1 : path.back(), depth));
    }
  }
  void rows(const QueryResult &result, bool oracle) {
    auto column = [&](const QString &name) {
      for (int i = 0; i < result.columns.size(); ++i)
        if (result.columns[i].compare(name, Qt::CaseInsensitive) == 0)
          return i;
      return -1;
    };
    const auto idColumn = column("id"),
               parentColumn = column(oracle ? "parent_id" : "parent"),
               opColumn = column(oracle ? "operation" : "detail");
    if (idColumn < 0 || parentColumn < 0 || opColumn < 0)
      throw std::runtime_error("计划行缺少 ID / Parent / Operation 字段");
    QMap<qint64, int> index;
    QVector<std::optional<qint64>> parents;
    for (const auto &row : result.rows) {
      auto cell = [&](int col) -> QVariant {
        return col >= 0 && col < row.size() ? row[col] : QVariant{};
      };
      bool valid = false;
      const auto serverId = cell(idColumn).toLongLong(&valid);
      if (!valid || index.contains(serverId))
        throw std::runtime_error("执行计划节点 ID 无效或重复");
      EstimatedPlanNode node;
      node.operation = cell(opColumn).toString();
      if (oracle) {
        const auto options = cell(column("options")).toString();
        if (!options.isEmpty())
          node.operation += " · " + options;
        const auto owner = cell(column("object_owner")).toString();
        node.object = (owner.isEmpty() ? "" : owner + ".") +
                      cell(column("object_name")).toString();
        node.rows = number(cell(column("cardinality")).toString());
        node.totalCost = number(cell(column("cost")).toString());
        node.rowBytes = number(cell(column("bytes")).toString());
        if (node.rows && *node.rows > 0 && node.rowBytes)
          node.rowBytes = *node.rowBytes / *node.rows;
      }
      for (int c = 0; c < result.columns.size(); ++c)
        node.properties.insert(result.columns[c],
                               cell(c).toString().left(2048));
      auto id = add(std::move(node), -1, 0);
      index.insert(serverId, id);
      auto parent = cell(parentColumn);
      if (parent.isNull())
        parents.append(std::optional<qint64>{});
      else {
        auto p = parent.toLongLong(&valid);
        if (!valid)
          throw std::runtime_error("执行计划父节点 ID 无效");
        if (p == serverId && (oracle || serverId != 0))
          throw std::runtime_error("执行计划父节点形成自身循环");
        parents.append(p == serverId ? std::optional<qint64>{}
                                     : std::optional<qint64>{p});
      }
    }
    plan.roots.clear();
    for (int i = 0; i < parents.size(); ++i) {
      if (parents[i] && index.contains(*parents[i]))
        plan.nodes[index[*parents[i]]].children.append(i);
      else {
        if (parents[i] && (oracle || *parents[i] > 0))
          throw std::runtime_error(
              "执行计划父节点缺失，未将不完整的子树显示成完整计划");
        plan.roots.append(i);
      }
    }
    QVector<int> state(plan.nodes.size(), 0);
    struct Work {
      int id, depth;
      bool exit;
    };
    for (int start = 0; start < plan.nodes.size(); ++start) {
      if (state[start])
        continue;
      QVector<Work> work{{start, 0, false}};
      while (!work.isEmpty()) {
        auto w = work.takeLast();
        if (w.exit) {
          state[w.id] = 2;
          continue;
        }
        if (state[w.id] == 1)
          throw std::runtime_error("执行计划存在父子循环");
        if (state[w.id] == 2)
          continue;
        if (w.depth > limits.maxDepth)
          throw std::runtime_error("执行计划层级超过限额");
        state[w.id] = 1;
        work.append({w.id, w.depth, true});
        for (auto child : plan.nodes[w.id].children)
          work.append({child, w.depth + 1, false});
      }
    }
  }
};
} // namespace
EstimatedPlan decodeEstimatedPlan(DatabaseKind kind, const QueryResult &result,
                                  PlanParseLimits limits) {
  EstimatedPlan plan;
  plan.driver = kind;
  plan.format=isOceanBase(kind)?"oceanbase-json":kind==DatabaseKind::Oracle?"oracle-plan-table":kind==DatabaseKind::SQLite?"sqlite-plan-rows":
    kind==DatabaseKind::SQLServer?"sqlserver-showplan-xml":usesNativePostgres(kind)?"postgresql-json":
    kind==DatabaseKind::TiDB?"tidb-plan-rows":kind==DatabaseKind::Dameng?"dameng-plan-rows":isMySqlFamily(kind)?"mysql-json":QString{};
  const bool damengText = kind == DatabaseKind::Dameng && result.columns == QStringList{"PLAN"};
  const bool textPlan = kind == DatabaseKind::CockroachDb || isAnalyticalMySql(kind) || damengText;
  const bool postgresJson = usesNativePostgres(kind) || kind == DatabaseKind::ClickHouse ||
                            kind == DatabaseKind::OpenGauss;
  if (kind == DatabaseKind::CockroachDb) plan.format = "cockroach-text";
  if (damengText) plan.format = "dameng-plan-text";
  if (isAnalyticalMySql(kind)) plan.format = databaseKindKey(kind) + "-fragments";
  if (kind == DatabaseKind::H2) plan.format = "h2-text";
  if (kind == DatabaseKind::DuckDb) plan.format = "duckdb-json";
  if (kind == DatabaseKind::Trino) plan.format = "trino-distributed-json";
  if (kind == DatabaseKind::PrestoSql) plan.format = "prestosql-distributed-text";
  if (kind == DatabaseKind::Firebird) plan.format = "firebird-native-tree";
  if (kind == DatabaseKind::ClickHouse) plan.format = "clickhouse-json";
  if (kind == DatabaseKind::OpenGauss) plan.format = "opengauss-json";
  if (kind == DatabaseKind::MongoDb) plan.format = "mongodb-json";
  limits.maxBytes = std::clamp(limits.maxBytes, 1024, 16 * 1024 * 1024);
  limits.maxNodes = std::clamp(limits.maxNodes, 1, 50000);
  limits.maxDepth = std::clamp(limits.maxDepth, 1, 128);
  try {
    if (!result.error.isEmpty() || result.cancelled)
      throw std::runtime_error("未取得执行计划");
    // Preserve a bounded original response even when decoding later fails.
    // A truncated response is inspectable, but never marked as a complete plan.
    const bool oceanbase = isOceanBase(kind);
    if (textPlan || oceanbase) {
      if (oceanbase && result.columns.size() != 1)
        throw std::runtime_error("OceanBase 执行计划应包含一列 JSON 文本");
      // OceanBase CE emits the JSON document as one row per line.
      for (const auto &row : result.rows) {
        if (oceanbase && (row.size() != 1 || row.front().isNull()))
          throw std::runtime_error("OceanBase 执行计划包含无效 JSON 行");
        const auto encoded = row.value(0).toString().toUtf8();
        if (encoded.size() + plan.raw.size() + 1 > limits.maxBytes)
          throw std::runtime_error("执行计划原始文本超过限额");
        plan.raw += encoded + '\n';
      }
    } else if (kind == DatabaseKind::DuckDb) {
      for (const auto &row : result.rows)
        if (row.value(0).toString() == "physical_plan" && row.value(1).toString().size() <= limits.maxBytes) {
          plan.raw = row.value(1).toString().toUtf8();
          if (plan.raw.size() > limits.maxBytes) plan.raw.clear();
          break;
        }
    } else if(kind==DatabaseKind::SQLite || kind==DatabaseKind::Oracle || kind==DatabaseKind::TiDB || kind==DatabaseKind::Dameng) {
      QJsonArray rows;
      qint64 used=0;
      for(const auto &row:result.rows) {
        QJsonArray values;
        for(const auto &cell:row) {
          const auto text=cell.toString();used+=text.size()*2ll;
          if(used>limits.maxBytes)throw std::runtime_error("执行计划原始行数据超过限额");
          values.append(cell.isNull()?QJsonValue(QJsonValue::Null):QJsonValue(text));
        }
        rows.append(values);
        if(rows.size()>limits.maxNodes)throw std::runtime_error("执行计划原始行数超过限额");
      }
      plan.raw=QJsonDocument(QJsonObject{{"columns",QJsonArray::fromStringList(result.columns)},{"rows",rows}}).toJson(QJsonDocument::Compact);
      if(plan.raw.size()>limits.maxBytes)throw std::runtime_error("执行计划原始行文档超过限额");
    } else if(result.rows.size()==1 && !result.rows[0].isEmpty()) {
      if(result.rows[0][0].toString().size()<=limits.maxBytes)plan.raw=result.rows[0][0].toString().toUtf8();
      if(plan.raw.size()>limits.maxBytes)plan.raw.clear();
    }
    if (result.truncated || result.cellTruncated)
      throw std::runtime_error(
          "执行计划原始结果被截断，未将不完整内容显示成完整计划");
    if (result.rows.size() > limits.maxNodes)
      throw std::runtime_error("执行计划结果行超过限额");
    qint64 bytes = 0;
    for (const auto &row : result.rows)
      for (const auto &cell : row) {
        bytes += cell.toString().size() * 2ll;
        if (bytes > limits.maxBytes * 2ll)
          throw std::runtime_error("执行计划原始数据超过字节限额");
      }
    if (kind == DatabaseKind::H2) {
      if (result.columns.size() != 1 || result.columns.front().compare("PLAN", Qt::CaseInsensitive) != 0 ||
          result.rows.size() != 1 || result.rows.front().size() != 1 || plan.raw.isEmpty())
        throw std::runtime_error("H2 执行计划应包含一个非空 PLAN 文本单元格");
      plan.warning = "H2 返回文本执行计划";
      return plan;
    }
    Decoder decoder{plan, limits, {}};
    if (kind == DatabaseKind::CockroachDb) {
      decoder.cockroach(result);
    } else if (isAnalyticalMySql(kind)) {
      decoder.analyticalFragments(result);
    } else if (kind == DatabaseKind::Firebird) {
      if (result.rows.size() != 1 || plan.raw.isEmpty()) throw std::runtime_error("Firebird 执行计划内容无效");
      decoder.firebird(QString::fromUtf8(plan.raw));
    } else if (kind == DatabaseKind::PrestoSql) {
      if (result.rows.size() != 1 || plan.raw.isEmpty()) throw std::runtime_error("PrestoSQL 执行计划内容无效");
      decoder.presto(QString::fromUtf8(plan.raw));
    } else if (kind == DatabaseKind::Trino) {
      QJsonParseError error;
      const auto json = QJsonDocument::fromJson(plan.raw, &error);
      if (error.error != QJsonParseError::NoError || !json.isObject() || json.object().isEmpty())
        throw std::runtime_error("Trino 执行计划需要非空的 JSON 分片对象");
      const auto fragments = json.object();
      for (auto item = fragments.begin(); item != fragments.end(); ++item) {
        if (!item.value().isObject()) throw std::runtime_error("Trino 计划分片无效");
        decoder.trino(item.value().toObject(), -1, 0, item.key());
      }
    } else if (kind == DatabaseKind::DuckDb || kind == DatabaseKind::MongoDb) {
      QJsonParseError error;
      const auto document = QJsonDocument::fromJson(plan.raw, &error);
      if (error.error != QJsonParseError::NoError) throw std::runtime_error("执行计划 JSON 格式无效");
      if (kind == DatabaseKind::DuckDb)
        for (const auto &root : document.array()) decoder.duck(root.toObject(), -1, 0);
      else
        decoder.mongo(document.object());
    } else if (kind == DatabaseKind::Dameng) {
      if (damengText)
        decoder.damengText(QString::fromUtf8(plan.raw));
      else
        decoder.dameng(result);
    } else if (kind == DatabaseKind::TiDB) {
      decoder.tidb(result);
    } else if (oceanbase) {
      QJsonParseError error;
      const auto document = QJsonDocument::fromJson(plan.raw, &error);
      if (error.error != QJsonParseError::NoError || !document.isObject())
        throw std::runtime_error("OceanBase 执行计划应包含一个 JSON 对象");
      decoder.oceanbase(document.object(), -1, 0);
    } else if (postgresJson || isMySqlFamily(kind) ||
               kind == DatabaseKind::SQLServer) {
      if (result.rows.size() != 1 || result.rows[0].isEmpty())
        throw std::runtime_error("执行计划不符合单个 JSON / XML 文档格式");
      plan.raw = result.rows[0][0].toString().toUtf8();
      if (plan.raw.size() > limits.maxBytes)
        throw std::runtime_error("执行计划文档超过字节限额");
      if (kind == DatabaseKind::SQLServer) {
        plan.format = "sqlserver-showplan-xml";
        decoder.sqlserver(plan.raw);
      } else {
        QJsonParseError error;
        auto document = QJsonDocument::fromJson(plan.raw, &error);
        if (error.error != QJsonParseError::NoError)
          throw std::runtime_error("执行计划 JSON 格式无效；请检查原始结果");
        if (postgresJson) {
          if (!document.isArray() || document.array().size() != 1 ||
              !document.array()[0].toObject()["Plan"].isObject())
            throw std::runtime_error("执行计划缺少根 Plan");
          decoder.postgres(document.array()[0].toObject()["Plan"].toObject(),
                           -1, 0);
        } else {
          if (!document.isObject())
            throw std::runtime_error("MySQL 计划不是 JSON 对象");
          plan.format = kind == DatabaseKind::MariaDB ? "mariadb-json" : "mysql-json";
          decoder.mysql(document.object(), -1, 0, {});
        }
      }
    } else if (kind == DatabaseKind::SQLite || kind==DatabaseKind::Oracle) {
      plan.format = kind == DatabaseKind::SQLite ? "sqlite-plan-rows"
                                                 : "oracle-plan-table";
      decoder.rows(result, kind == DatabaseKind::Oracle);
    } else
      throw std::runtime_error("此数据库暂不支持结构化计划显示");
    if (plan.nodes.isEmpty())
      throw std::runtime_error("原始计划没有可识别的算子；请查看原始结果");
    plan.complete = true;
  } catch (const std::exception &e) {
    plan.complete = false;
    plan.nodes.clear();
    plan.roots.clear();
    plan.warning = QString::fromUtf8(e.what());
    if (plan.raw.size() > limits.maxBytes)
      plan.raw.clear();
  }
  return plan;
}
QByteArray estimatedPlanJson(const EstimatedPlan &plan, int maxBytes) {
  QJsonObject root{
      {"version", 1},
      {"driver", databaseKindKey(plan.driver)},
      {"format", plan.format},
      {"complete", plan.complete},
      {"warning", plan.warning},
      {"measurement",
       "server estimates; not actual rows/timing; COST is database-specific"}};
  const auto &request=plan.request;
  root.insert("request",QJsonObject{{"issued",request.issued},{"received",request.received},{"isolatedSession",request.isolated},
    {"genericParameters",request.genericParameters},
    {"connection",request.connectionName},{"database",request.database},{"schema",request.schema},{"serverVersion",request.serverVersion},
    {"requestedAtUtc",request.requestedAtUtc},{"elapsedMs",double(request.elapsedMs)},{"commands",QJsonArray::fromStringList(request.commands)}});
  QJsonArray nodes, roots;
  for (auto id : plan.roots)
    roots.append(id);
  for (int i = 0; i < plan.nodes.size(); ++i) {
    const auto &n = plan.nodes[i];
    QJsonObject object{{"id", i},
                       {"operation", n.operation},
                       {"object", n.object},
                       {"index", n.index},
                       {"alias", n.alias}};
    if (n.rows)
      object.insert("estimatedRows", *n.rows);
    if (n.totalCost)
      object.insert("totalCost", *n.totalCost);
    if (n.startupCost)
      object.insert("startupCost", *n.startupCost);
    if (n.rowBytes)
      object.insert("averageRowBytes", *n.rowBytes);
    if(n.estimatedTimeUs)object.insert("estimatedTimeUs",*n.estimatedTimeUs);
    QJsonObject properties;
    for (auto it = n.properties.begin(); it != n.properties.end(); ++it)
      properties.insert(it.key(), it.value());
    object.insert("properties", properties);
    QJsonArray children;
    for (auto id : n.children)
      children.append(id);
    object.insert("children", children);
    nodes.append(object);
  }
  root.insert("roots", roots);
  root.insert("nodes", nodes);
  auto bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (bytes.size() > maxBytes)
    throw std::runtime_error("执行计划报告超过导出字节限额");
  return bytes;
}
} // namespace navidog
