#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
namespace navidog::sql::compiler {
MariaDBParser::MariaDBParser(Compilation &c) : MySQLParser(c) {}
Parser::DmlGrammar MariaDBParser::dmlGrammar() const {
  auto grammar = MySQLParser::dmlGrammar();
  grammar.returning = true;
  return grammar;
}
int MariaDBParser::precedence(std::string_view op) const {
  // MariaDB's recursive predicate/boolean_test productions additionally allow
  // predicate chains and comparisons after truth tests; expression() enforces
  // those dialect-specific operand categories.
  return MySQLParser::precedence(op);
}
ExprId MariaDBParser::sequenceIntegerLiteral(bool allowSign) {
  std::optional<Token> sign;
  if (allowSign && (at("+") || at("-"))) sign = take();
  if (current().kind != TokenKind::Number || current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("a MariaDB sequence requires an integer literal");
  const auto token = take();
  const auto value = node({ExprKind::Number, token.range, token.value, {}, {}});
  return sign ? node({ExprKind::Unary, {sign->range.begin, token.range.end}, sign->value, {}, {value}}) : value;
}

void MariaDBParser::sequenceOptions(DdlSyntax &ddl, bool alter) {
  using Kind = SequenceOptionKind;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
    fail("sequences require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
  if (ddl.name.size() > 2)
    fail("MariaDB sequence names accept at most one database qualifier");
  const auto readType = [&] {
    if (ddl.mariaDbSequenceType) fail("duplicate MariaDB sequence type");
    if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTypedSequences) != FeatureStatus::Available)
      fail("typed sequences require MariaDB 11.5 or later", DiagnosticCode::UnsupportedVersion);
    take();
    auto type = typeSpec();
    const auto base = asciiUpper(context_.ast.identifier(type.name.back().identifier));
    if (type.name.size() != 1 || type.name.front().quoted || !type.arguments.empty() ||
        (base != "TINYINT" && base != "SMALLINT" && base != "MEDIUMINT" && base != "INT" &&
         base != "INTEGER" && base != "BIGINT") ||
         (!type.modifiers.empty() && type.modifiers != std::vector<std::string>{"UNSIGNED"}))
      fail("a MariaDB sequence requires an unqualified integer type without a display width");
    if (type.modifiers.empty() && eat("SIGNED")) {
      type.modifiers.push_back("SIGNED");
      type.origin.end = previous().range.end;
    }
    ddl.mariaDbSequenceType = std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  };
  struct Option {
    std::string_view spelling, connector;
    Kind kind, group;
    bool value;
  };
  static constexpr Option options[]{
      {"START", "WITH", Kind::Start, Kind::Start, true},
      {"INCREMENT", "BY", Kind::Increment, Kind::Increment, true},
      {"MINVALUE", "", Kind::Minimum, Kind::Minimum, true},
      {"MAXVALUE", "", Kind::Maximum, Kind::Maximum, true},
      {"CACHE", "", Kind::Cache, Kind::Cache, true},
      {"CYCLE", "", Kind::Cycle, Kind::Cycle, false},
      {"NOMINVALUE", "", Kind::NoMinimum, Kind::Minimum, false},
      {"NOMAXVALUE", "", Kind::NoMaximum, Kind::Maximum, false},
      {"NOCACHE", "", Kind::NoCache, Kind::Cache, false},
      {"NOCYCLE", "", Kind::NoCycle, Kind::Cycle, false},
      {"RESTART", "WITH", Kind::Restart, Kind::Restart, true}};
  std::array<bool, static_cast<std::size_t>(Kind::Restart) + 1> seen{};
  while (true) {
    if (completionNameAhead()) {
      for (const auto &option : options)
        if (!seen[static_cast<std::size_t>(option.group)] && (alter || option.kind != Kind::Restart))
          nameCompletionProbe_->keywords.emplace_back(option.spelling);
      if (!ddl.mariaDbSequenceType && context_.options.mariaDbAtLeast(11, 5))
        nameCompletionProbe_->keywords.emplace_back("AS");
    }
    if (at("AS")) {
      readType();
      continue;
    }
    const bool spaced = eat("NO");
    const auto option = std::find_if(std::begin(options), std::end(options), [&](const auto &choice) {
      if (!spaced) return at(choice.spelling);
      return (choice.kind == Kind::NoMinimum || choice.kind == Kind::NoMaximum ||
              choice.kind == Kind::NoCycle) && at(choice.spelling.substr(2));
    });
    if (option == std::end(options)) {
      if (spaced) fail("expected MINVALUE, MAXVALUE or CYCLE after NO");
      break;
    }
    auto &used = seen[static_cast<std::size_t>(option->group)];
    if (used) fail("duplicate MariaDB sequence option");
    used = true;
    if (option->kind == Kind::Restart && !alter) fail("RESTART requires ALTER SEQUENCE");
    take();
    const bool connector = !option->connector.empty() && eat(option->connector);
    const bool equals = !connector && option->value && eat("=");
    const bool implicitRestart = option->kind == Kind::Restart && !connector && !equals &&
        current().kind != TokenKind::Number && !at("+") && !at("-");
    ddl.sequenceOptions.push_back({option->kind, option->value && !implicitRestart ? sequenceIntegerLiteral(true) : 0});
  }
  if (!alter && (at("ENGINE") || at("COMMENT"))) tableOptions(ddl);
  if (alter && !ddl.mariaDbSequenceType && ddl.sequenceOptions.empty())
    fail("ALTER SEQUENCE requires a type or sequence option");
}

ExprId MariaDBParser::specializedValue() {
  const auto completionAt = [&](std::size_t ahead) {
    return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
        tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
  };
  const bool keywordForm = (at("NEXT") || at("PREVIOUS")) && (at("VALUE", 1) || completionAt(1));
  const bool callForm = (at("NEXTVAL") || at("LASTVAL") || at("SETVAL")) && at("(", 1);
  if (!keywordForm && !callForm) return 0;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) !=
      FeatureStatus::Available)
    fail("sequence values require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);

  const auto first = take();
  auto operation = asciiUpper(first.value);
  if (keywordForm) {
    if (completionAt(0)) nameCompletionProbe_->keywords = {"VALUE FOR"};
    expect("VALUE");
    if (completionAt(0)) nameCompletionProbe_->keywords = {"FOR"};
    expect("FOR");
    operation += " VALUE FOR";
  } else {
    expect("(");
  }
  auto sequence = referencedName(NameCompletionKind::Sequence);
  if (sequence.size() > 2) fail("MariaDB sequence names accept at most one database qualifier");
  std::vector<ExprId> arguments;
  if (operation == "SETVAL") {
    expect(",");
    arguments.push_back(sequenceIntegerLiteral(true));
    if (eat(",")) {
      if (at("TRUE") || at("FALSE")) {
        const auto flag = take();
        arguments.push_back(node({ExprKind::Boolean, flag.range, asciiUpper(flag.value), {}, {}}));
      } else {
        arguments.push_back(sequenceIntegerLiteral(false));
      }
    }
  }
  if (!keywordForm) expect(")");
  return node({ExprKind::SequenceValue, {first.range.begin, previous().range.end},
               std::move(operation), std::move(sequence), std::move(arguments)});
}
} // namespace navidog::sql::compiler
