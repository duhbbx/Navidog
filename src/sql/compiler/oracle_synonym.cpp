#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
bool Parser::oracleSynonymAhead() const {
  if (context_.dialect != Dialect::Oracle || context_.options.extension != SqlExtension::None) return false;
  std::size_t offset = 1;
  if (at("CREATE")) {
    if (at("OR", offset) && at("REPLACE", offset + 1)) offset += 2;
    if (at("EDITIONABLE", offset) || at("NONEDITIONABLE", offset)) ++offset;
  } else if (!at("ALTER") && !at("DROP")) {
    return false;
  }
  if (at("PUBLIC", offset)) ++offset;
  return at("SYNONYM", offset);
}

Statement Parser::oracleSynonymStatement() {
  using Action = OracleSynonymAction;
  using Sharing = OracleSynonymSharing;
  Statement result;
  result.kind = StatementKind::OracleSynonym;
  auto synonym = std::make_shared<OracleSynonymSyntax>();
  result.oracleSynonym = synonym;
  const bool create = eat("CREATE");
  if (create) {
    if (eat("OR")) {
      expect("REPLACE");
      synonym->replace = true;
    }
    if (eat("EDITIONABLE")) synonym->editionable = true;
    else if (eat("NONEDITIONABLE")) synonym->editionable = false;
  } else if (eat("DROP")) {
    synonym->action = Action::Drop;
  } else {
    expect("ALTER");
    synonym->action = Action::Compile;
  }
  synonym->publicSynonym = eat("PUBLIC");
  expect("SYNONYM");
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto guards = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard);
  if (guards == FeatureStatus::Available && !synonym->replace) {
    if (create) choices({"IF NOT EXISTS"});
    else choices({"IF EXISTS"});
  }
  if (at("IF")) {
    if (guards != FeatureStatus::Available)
      fail("guarded Oracle synonym DDL requires Oracle 19.28 or 23ai or later", DiagnosticCode::UnsupportedVersion);
    if (synonym->replace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    take();
    if (create) {
      choices({"NOT EXISTS"});
      expect("NOT");
    }
    choices({"EXISTS"});
    expect("EXISTS");
    synonym->guarded = true;
  }
  synonym->nameOrigin.begin = current().range.begin;
  if (nameCompletionProbe_) nameCompletionProbe_->oraclePublicSynonym = synonym->publicSynonym;
  synonym->name = referencedName(create && !synonym->replace ? NameCompletionKind::None : NameCompletionKind::OracleSynonym);
  synonym->nameOrigin.end = previous().range.end;
  if (synonym->name.size() > (synonym->publicSynonym ? 1u : 2u))
    fail(synonym->publicSynonym ? "a public Oracle synonym cannot be schema-qualified"
                               : "an Oracle synonym name may specify at most one schema qualifier");
  if (create) {
    choices({"FOR", "SHARING"});
    if (eat("SHARING")) {
      if (!context_.options.oracleAtLeast(12))
        fail("Oracle synonym SHARING requires Oracle Database 12c or later", DiagnosticCode::UnsupportedVersion);
      expect("=");
      choices({"METADATA", "NONE"});
      if (eat("METADATA")) synonym->sharing = Sharing::Metadata;
      else {
        expect("NONE");
        synonym->sharing = Sharing::None;
      }
    }
    expect("FOR");
    synonym->targetOrigin.begin = current().range.begin;
    synonym->target = referencedName(NameCompletionKind::OracleSynonymTarget);
    if (synonym->target.size() > 2)
      fail("an Oracle synonym target may specify at most one schema qualifier");
    if (eat("@")) {
      do {
        if (synonym->databaseLink.size() >= 32)
          fail("database link name exceeds the local name limit", DiagnosticCode::ResourceLimit);
        synonym->databaseLink.push_back(namePart(true));
      } while (eat("."));
    }
    synonym->targetOrigin.end = previous().range.end;
  } else if (synonym->action == Action::Drop) {
    choices({"FORCE"});
    synonym->force = eat("FORCE");
  } else {
    if (synonym->publicSynonym) choices({"COMPILE"});
    else choices({"COMPILE", "EDITIONABLE", "NONEDITIONABLE"});
    if (!eat("COMPILE")) {
      if (synonym->publicSynonym && (at("EDITIONABLE") || at("NONEDITIONABLE")))
        fail("Oracle does not allow changing the editioning of a public synonym", DiagnosticCode::InvalidQueryShape);
      synonym->action = Action::SetEditionable;
      if (eat("EDITIONABLE")) synonym->editionable = true;
      else {
        expect("NONEDITIONABLE");
        synonym->editionable = false;
      }
    }
  }
  return result;
}
} // namespace navidog::sql::compiler
