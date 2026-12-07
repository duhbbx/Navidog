#include "frontends.hpp"

#include <algorithm>
#include <charconv>

namespace quesail::sql::compiler {
namespace {
constexpr std::string_view hexDigits = "0123456789abcdefABCDEF";
constexpr std::string_view cellChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.";
constexpr std::pair<std::string_view, VitessTablet> tabletTypes[]{
    {"PRIMARY", VitessTablet::Primary}, {"MASTER", VitessTablet::Primary},
    {"REPLICA", VitessTablet::Replica}, {"RDONLY", VitessTablet::RdOnly}, {"BATCH", VitessTablet::RdOnly},
    {"SPARE", VitessTablet::Spare}, {"EXPERIMENTAL", VitessTablet::Experimental},
    {"BACKUP", VitessTablet::Backup}, {"RESTORE", VitessTablet::Restore}, {"DRAINED", VitessTablet::Drained},
};

bool hexBytes(std::string_view text) {
  return text.size() % 2 == 0 && text.find_first_not_of(hexDigits) == std::string_view::npos;
}

std::string lowerHex(std::string_view text) {
  std::string canonical(text);
  for (auto &ch : canonical)
    if (ch >= 'A' && ch <= 'F') ch = static_cast<char>(ch - 'A' + 'a');
  return canonical;
}

// A USE target is a VTGate routing address inside a MySQL identifier.
// The shard selector and the keyspace name are separate from the tablet role.
std::optional<std::string> parseVitessTarget(VitessRoutingTarget &target) {
  std::string_view path = target.written;
  if (const auto at = path.rfind('@'); at != std::string_view::npos) {
    auto tablet = path.substr(at + 1);
    if (tablet.empty()) return "Vitess routing target requires a tablet type after @";
    path = path.substr(0, at);
    const auto pipe = tablet.find('|');
    const auto type = asciiUpper(tablet.substr(0, pipe));
    const auto known = std::find_if(std::begin(tabletTypes), std::end(tabletTypes),
                                    [&](const auto &entry) { return entry.first == type; });
    target.tablet = known == std::end(tabletTypes) ? VitessTablet::Unknown : known->second;
    if (pipe != std::string_view::npos) {
      if (target.tablet == VitessTablet::Unknown)
        return "Vitess tablet aliases require a recognized tablet type";
      const auto alias = tablet.substr(pipe + 1);
      const auto hyphen = alias.rfind('-');
      if (hyphen == std::string_view::npos || hyphen == 0)
        return "Vitess tablet aliases require a cell and numeric UID";
      const auto cell = alias.substr(0, hyphen);
      const auto uid = alias.substr(hyphen + 1);
      const auto parsed = std::from_chars(uid.data(), uid.data() + uid.size(), target.tabletUid);
      if (cell.find_first_not_of(cellChars) != std::string_view::npos ||
          parsed.ec != std::errc{} || parsed.ptr != uid.data() + uid.size())
        return "invalid Vitess tablet cell or 32-bit UID";
      target.tabletCell = cell;
    }
  }
  if (const auto separator = path.find_last_of("/:"); separator != std::string_view::npos) {
    target.destination = VitessDestination::Shard;
    target.shard = path.substr(separator + 1);
    path = path.substr(0, separator);
  }
  if (const auto open = path.rfind('['); open != std::string_view::npos) {
    const auto close = path.rfind(']');
    if (close == std::string_view::npos || close < open)
      return "Vitess keyspace selectors require a closing bracket";
    const auto selector = path.substr(open + 1, close - open - 1);
    path = path.substr(0, open);
    target.shard.clear();
    if (const auto hyphen = selector.find('-'); hyphen != std::string_view::npos) {
      const auto low = selector.substr(0, hyphen);
      const auto high = selector.substr(hyphen + 1);
      if (!hexBytes(low) || !hexBytes(high) || (!high.empty() && high <= low))
        return "Vitess routing requires a single ordered hexadecimal key range";
      target.destination = VitessDestination::KeyRange;
      target.low = lowerHex(low);
      target.high = lowerHex(high);
    } else {
      if (!hexBytes(selector)) return "Vitess keyspace ID requires hexadecimal bytes";
      target.destination = VitessDestination::KeyspaceId;
      target.keyspaceId = lowerHex(selector);
    }
  }
  if (target.tabletCell && target.destination == VitessDestination::Default)
    return "Vitess tablet aliases require an explicit destination";
  target.keyspace = path;
  return {};
}
} // namespace

std::optional<Statement> VitessParser::dialectStatement() {
  if (at("USE")) return useTarget();
  if (at("ALTER") && at("VSCHEMA", 1)) return alterVSchema();
  if (at("VEXPLAIN")) return vitessExplain();
  if (at("SHOW")) return vitessShow();
  return {};
}

Statement VitessParser::useTarget() {
  expect("USE");
  const auto name = namePart();
  auto target = std::make_shared<VitessRoutingTarget>();
  target->written = context_.ast.identifier(name.identifier);
  target->origin = name.range;
  if (target->written.empty()) fail("Vitess USE requires a nonempty routing target");
  Statement statement;
  statement.kind = StatementKind::UseSchema;
  statement.vitessTarget = std::move(target);
  return statement;
}

bool VitessParser::listBindAhead(std::size_t offset) const {
  if (offset >= tokens_.size() - cursor_) return false;
  const auto &token = tokens_[cursor_ + offset];
  return token.kind == TokenKind::Parameter && token.value.compare(0, 2, "::") == 0;
}

ExprId VitessParser::listBind() {
  const auto parameter = take();
  return node({ExprKind::Parameter, parameter.range, parameter.value, {}, {}});
}

ExprId VitessParser::specializedValue() {
  if (current().kind != TokenKind::Parameter) return 0;
  if (listBindAhead())
    fail("a Vitess list bind is only valid after IN or in INSERT VALUES");
  const auto value = std::string_view(current().value);
  if (value.size() > 1 && value[0] == ':' && value[1] >= '0' && value[1] <= '9') {
    const auto offset = take();
    return node({ExprKind::VitessOffset, offset.range, offset.value.substr(1), {}, {}});
  }
  return 0;
}

ExprId VitessParser::dialectPredicate(ExprId left, int minimum) {
  const bool negated = at("NOT");
  const std::size_t offset = negated ? 1 : 0;
  if (minimum > precedence("IN") || !at("IN", offset) || !listBindAhead(offset + 1)) return 0;
  const auto begin = context_.ast.expression(left).range.begin;
  if (negated) take();
  expect("IN");
  const auto right = listBind();
  return node({ExprKind::In, {begin, previous().range.end}, negated ? "NOT IN" : "IN", {}, {left, right}});
}

bool VitessParser::dialectInsertValues(Statement &statement) {
  if (!listBindAhead()) return false;
  statement.insertSource = InsertSource::Values;
  statement.vitessRows = listBind();
  return true;
}

std::shared_ptr<const VitessRoutingTarget> lowerVitessTarget(Compilation &c, const VitessRoutingTarget &syntax) {
  auto target = std::make_shared<VitessRoutingTarget>(syntax);
  if (const auto error = parseVitessTarget(*target))
    c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, *error);
  return target;
}

void validateVitessBinds(Compilation &c) {
  enum class BindMode { Scalar, List, Conflict };
  using BindingModes = std::map<std::string_view, BindMode, std::less<>>;
  std::vector<SourceRange> statementRanges;
  for (const auto root : c.model.roots) statementRanges.push_back(c.model.queries.at(root - 1).origin);
  std::vector<BindingModes> modes(statementRanges.size());
  for (const auto &query : c.model.queries) {
    checkStop(c);
    for (const auto &parameter : query.expressions) {
      if (parameter.kind != ExprKind::Parameter || parameter.value.empty() || parameter.value.front() != ':')
        continue;
      checkStop(c);
      const auto root = std::upper_bound(statementRanges.begin(), statementRanges.end(), parameter.origin.begin,
                                         [](std::size_t position, SourceRange range) { return position < range.begin; });
      if (root == statementRanges.begin() || parameter.origin.end > std::prev(root)->end) continue;
      const bool list = parameter.value.compare(0, 2, "::") == 0;
      const auto name = std::string_view(parameter.value).substr(list ? 2 : 1);
      auto &bindings = modes[static_cast<std::size_t>(std::prev(root) - statementRanges.begin())];
      const auto mode = list ? BindMode::List : BindMode::Scalar;
      const auto [seen, inserted] = bindings.emplace(name, mode);
      if (!inserted && seen->second != mode && seen->second != BindMode::Conflict) {
        seen->second = BindMode::Conflict;
        c.report(DiagnosticCode::InvalidQueryShape, parameter.origin,
                 "a Vitess bind variable cannot be used as both a scalar and a list: " + std::string(name));
      }
    }
  }
}

} // namespace quesail::sql::compiler
