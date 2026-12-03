#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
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
    const auto integer = [&](bool allowSign) {
      std::optional<Token> sign;
      if (allowSign && (at("+") || at("-"))) sign = take();
      if (current().kind != TokenKind::Number || current().value.find_first_not_of("0123456789") != std::string::npos)
        fail("SETVAL requires an integer literal");
      const auto token = take();
      const auto value = node({ExprKind::Number, token.range, token.value, {}, {}});
      return sign ? node({ExprKind::Unary, {sign->range.begin, token.range.end}, sign->value, {}, {value}}) : value;
    };
    expect(",");
    arguments.push_back(integer(true));
    if (eat(",")) {
      if (at("TRUE") || at("FALSE")) {
        const auto flag = take();
        arguments.push_back(node({ExprKind::Boolean, flag.range, asciiUpper(flag.value), {}, {}}));
      } else {
        arguments.push_back(integer(false));
      }
    }
  }
  if (!keywordForm) expect(")");
  return node({ExprKind::SequenceValue, {first.range.begin, previous().range.end},
               std::move(operation), std::move(sequence), std::move(arguments)});
}
} // namespace navidog::sql::compiler
