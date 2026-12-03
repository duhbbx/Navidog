#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <charconv>
#include <limits>

namespace navidog::sql::compiler {
namespace {
using Action = OracleStorageAction;
using Space = OracleStorageKind;
using Extents = OracleExtentManagement;
using State = OracleStorageState;
constexpr std::string_view units = "KMGTPE";

std::optional<unsigned> sizeUnit(std::string_view text) {
  if (text.size() != 1) return {};
  const auto offset = units.find(asciiUpper(text));
  if (offset == std::string_view::npos) return {};
  return static_cast<unsigned>(offset + 1);
}
}

std::string oracleStorageSizeText(const OracleStorageSize &value) {
  auto text = std::to_string(value.amount);
  if (value.unit >= 1 && value.unit <= units.size()) text += units[value.unit - 1];
  return text;
}

bool Parser::oracleStorageAhead() const {
  if (context_.dialect != Dialect::Oracle || context_.options.extension != SqlExtension::None) return false;
  if (at("CREATE")) {
    auto offset = std::size_t{1};
    if (at("BIGFILE", offset) || at("SMALLFILE", offset)) ++offset;
    if (at("TEMPORARY", offset) || at("UNDO", offset)) ++offset;
    return at("TABLESPACE", offset);
  }
  if ((at("ALTER") || at("DROP")) && at("TABLESPACE", 1)) return true;
  return at("ALTER") && at("DATABASE", 1) &&
      (at("DATAFILE", 2) || at("TEMPFILE", 2) || (at("DEFAULT", 2) &&
       (at("TABLESPACE", 3) || (at("TEMPORARY", 3) && at("TABLESPACE", 4)))));
}

OracleStorageSize Parser::oracleStorageSize(bool allowZero) {
  if (current().kind != TokenKind::Number)
    fail("expected an Oracle storage size in bytes or with K, M, G, T, P or E");
  const auto number = take();
  const auto digits = std::string_view(number.value);
  unsigned unit = 0;
  if (current().kind == TokenKind::Word) {
    if (const auto suffix = sizeUnit(current().value)) {
      unit = *suffix;
      take();
    }
  }
  std::uint64_t amount = 0;
  const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), amount);
  if (parsed.ptr != digits.data() + digits.size() || parsed.ec != std::errc{} ||
      amount > (std::numeric_limits<std::uint64_t>::max() >> (unit * 10)) || (!allowZero && !amount)) {
    context_.report(DiagnosticCode::InvalidQueryShape, {number.range.begin, previous().range.end},
                    "Oracle storage size must be an integer in the supported byte range");
    throw ParseFailure{};
  }
  return {amount, unit};
}

OracleFileAutoextend Parser::oracleFileAutoextend() {
  expect("AUTOEXTEND");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON", "OFF"};
  OracleFileAutoextend value;
  if (eat("OFF")) return value;
  expect("ON");
  value.enabled = true;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"NEXT", "MAXSIZE"};
  if (eat("NEXT")) {
    value.next = oracleStorageSize();
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"MAXSIZE"};
  }
  if (eat("MAXSIZE")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"UNLIMITED"};
    value.unlimited = eat("UNLIMITED");
    if (!value.unlimited) value.maximum = oracleStorageSize();
  }
  return value;
}

std::vector<OracleStorageFile> Parser::oracleStorageFiles() {
  std::vector<OracleStorageFile> files;
  do {
    if (files.size() >= context_.options.limits.columnsPerQuery)
      fail("Oracle data file list exceeds the list limit", DiagnosticCode::ResourceLimit);
    OracleStorageFile file;
    if (current().kind == TokenKind::String) file.name = take().value;
    if (eat("SIZE")) file.size = oracleStorageSize();
    if (eat("REUSE")) {
      if (!file.name || file.name->empty()) fail("REUSE requires an explicit Oracle file name");
      file.reuse = true;
    }
    if (at("AUTOEXTEND")) file.autoextend = oracleFileAutoextend();
    if (!files.empty() && !file.name && !file.size && !file.autoextend)
      fail("expected a file specification after the comma");
    files.push_back(std::move(file));
  } while (eat(","));
  return files;
}

OracleFileReference Parser::oracleStorageFileReference() {
  if (current().kind == TokenKind::String) {
    auto file = take();
    if (file.value.empty()) fail("Oracle file name cannot be empty");
    return std::move(file.value);
  }
  const auto value = ddlUnsignedInteger();
  if (!value) fail("Oracle file numbers start at 1", DiagnosticCode::InvalidQueryShape);
  return value;
}

void Parser::oracleCreateStorage(OracleStorageSyntax &value) {
  if (value.kind == Space::Temporary ? eat("TEMPFILE") : eat("DATAFILE"))
    value.files = oracleStorageFiles();
  if (value.bigfile == true && value.files.size() > 1)
    fail("a BIGFILE tablespace can contain only one file", DiagnosticCode::InvalidQueryShape);
  const auto permanent = [&] {
    if (value.kind != Space::Permanent)
      fail("this storage option requires a permanent Oracle tablespace", DiagnosticCode::InvalidQueryShape);
  };
  const auto once = [&](bool repeated) {
    if (repeated) fail("duplicate Oracle tablespace option", DiagnosticCode::InvalidQueryShape);
    checkStop(context_);
  };
  for (;;) {
    if (completionNameAhead()) {
      auto &items = nameCompletionProbe_->keywords;
      items.push_back("EXTENT MANAGEMENT");
      if (value.files.empty()) items.push_back(value.kind == Space::Temporary ? "TEMPFILE" : "DATAFILE");
      if (value.kind == Space::Permanent) items.insert(items.end(), {"BLOCKSIZE", "LOGGING", "NOLOGGING",
          "ONLINE", "OFFLINE", "SEGMENT SPACE MANAGEMENT", "FLASHBACK"});
      if (value.kind == Space::Temporary) items.push_back("TABLESPACE GROUP");
      if (value.kind == Space::Undo) items.push_back("RETENTION");
    }
    if (eat("EXTENT")) {
      once(value.extents != Extents::Default);
      expect("MANAGEMENT");
      if (eat("DICTIONARY")) value.extents = Extents::Dictionary;
      else {
        expect("LOCAL");
        value.extents = Extents::Local;
        if (eat("AUTOALLOCATE")) value.extents = Extents::Autoallocate;
        else if (eat("UNIFORM")) {
          value.extents = Extents::Uniform;
          if (eat("SIZE")) value.uniformSize = oracleStorageSize();
        }
      }
    } else if (eat("MINIMUM")) {
      permanent();
      once(value.minimumExtent.has_value());
      expect("EXTENT");
      value.minimumExtent = oracleStorageSize();
    } else if (eat("BLOCKSIZE")) {
      permanent();
      once(value.blockSize.has_value());
      value.blockSize = oracleStorageSize();
      const auto bytes = value.blockSize->bytes();
      if (bytes < 2048 || bytes > 32768 || (bytes & (bytes - 1)))
        fail("Oracle block size must be 2K, 4K, 8K, 16K or 32K", DiagnosticCode::InvalidQueryShape);
    } else if (at("LOGGING") || at("NOLOGGING")) {
      permanent();
      once(value.logging.has_value());
      value.logging = eat("LOGGING");
      if (!*value.logging) expect("NOLOGGING");
    } else if (eat("FORCE")) {
      permanent();
      once(value.forceLogging);
      expect("LOGGING");
      value.forceLogging = true;
    } else if (at("ONLINE") || at("OFFLINE")) {
      permanent();
      once(value.state != State::Default);
      value.state = eat("ONLINE") ? State::Online : State::Offline;
      if (value.state == State::Offline) expect("OFFLINE");
    } else if (eat("SEGMENT")) {
      permanent();
      once(value.segmentAuto.has_value());
      expect("SPACE");
      expect("MANAGEMENT");
      value.segmentAuto = eat("AUTO");
      if (!*value.segmentAuto) expect("MANUAL");
    } else if (eat("FLASHBACK")) {
      permanent();
      once(value.flashback.has_value());
      value.flashback = eat("ON");
      if (!*value.flashback) expect("OFF");
    } else if (eat("RETENTION")) {
      if (value.kind != Space::Undo) fail("RETENTION requires an undo tablespace", DiagnosticCode::InvalidQueryShape);
      once(value.retention.has_value());
      value.retention = eat("GUARANTEE");
      if (!*value.retention) expect("NOGUARANTEE");
    } else if (at("TABLESPACE") && at("GROUP", 1)) {
      if (value.kind != Space::Temporary) fail("TABLESPACE GROUP requires a temporary tablespace", DiagnosticCode::InvalidQueryShape);
      once(value.group.has_value() || value.clearGroup);
      take(); take();
      if (current().kind == TokenKind::String && current().value.empty()) {
        take();
        value.clearGroup = true;
      } else value.group = namePart();
    } else break;
  }
  if ((value.kind == Space::Temporary && (value.extents == Extents::Autoallocate || value.extents == Extents::Dictionary)) ||
      (value.kind == Space::Undo && (value.extents == Extents::Uniform || value.extents == Extents::Dictionary)))
    fail("extent management is incompatible with the Oracle tablespace kind", DiagnosticCode::InvalidQueryShape);
  if (value.minimumExtent && value.extents != Extents::Default && value.extents != Extents::Dictionary)
    fail("MINIMUM EXTENT is only available for dictionary-managed tablespaces", DiagnosticCode::InvalidQueryShape);
  if (value.segmentAuto && value.extents == Extents::Dictionary)
    fail("segment space management requires a locally managed tablespace", DiagnosticCode::InvalidQueryShape);
}

void Parser::oracleAlterStorage(OracleStorageSyntax &value) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ADD DATAFILE", "ADD TEMPFILE", "DROP DATAFILE",
      "DROP TEMPFILE", "RENAME TO", "ONLINE", "OFFLINE", "READ ONLY", "READ WRITE", "RESIZE", "AUTOEXTEND",
      "SHRINK SPACE", "COALESCE", "TABLESPACE GROUP", "RETENTION"};
  const auto fileKind = [&] {
    value.tempfile = eat("TEMPFILE");
    if (!value.tempfile) expect("DATAFILE");
  };
  if (eat("ADD")) {
    value.action = Action::AddFile;
    fileKind();
    value.files = oracleStorageFiles();
  } else if (eat("DROP")) {
    value.action = Action::DropFile;
    fileKind();
    value.reference = oracleStorageFileReference();
  } else if (eat("RENAME")) {
    value.action = Action::Rename;
    expect("TO");
    value.rename = namePart();
  } else if (eat("RESIZE")) {
    value.action = Action::Resize;
    value.size = oracleStorageSize();
  } else if (at("AUTOEXTEND")) {
    value.action = Action::Autoextend;
    value.autoextend = oracleFileAutoextend();
  } else if (eat("SHRINK")) {
    value.action = Action::Shrink;
    expect("SPACE");
    if (eat("KEEP")) value.size = oracleStorageSize(true);
  } else if (eat("COALESCE")) {
    value.action = Action::Coalesce;
  } else if (eat("TABLESPACE")) {
    value.action = Action::Group;
    expect("GROUP");
    if (current().kind == TokenKind::String && current().value.empty()) {
      take();
      value.clearGroup = true;
    } else value.group = namePart();
  } else if (eat("RETENTION")) {
    value.action = Action::Retention;
    value.retention = eat("GUARANTEE");
    if (!*value.retention) expect("NOGUARANTEE");
  } else if (at("LOGGING") || at("NOLOGGING")) {
    value.action = Action::Logging;
    value.logging = eat("LOGGING");
    if (!*value.logging) expect("NOLOGGING");
  } else {
    value.action = Action::Status;
    if (eat("ONLINE")) value.state = State::Online;
    else if (eat("OFFLINE")) {
      value.state = State::Offline;
      if (eat("NORMAL")) value.state = State::OfflineNormal;
      else if (eat("TEMPORARY")) value.state = State::OfflineTemporary;
      else if (eat("IMMEDIATE")) value.state = State::OfflineImmediate;
    } else if (eat("READ")) {
      if (eat("ONLY")) value.state = State::ReadOnly;
      else {
        expect("WRITE");
        value.state = State::ReadWrite;
      }
    } else fail("expected an Oracle ALTER TABLESPACE operation", DiagnosticCode::UnsupportedSyntax);
  }
}

Statement Parser::oracleStorageStatement() {
  const auto begin = current().range.begin;
  Statement statement;
  statement.kind = StatementKind::OracleStorage;
  auto value = std::make_shared<OracleStorageSyntax>();
  statement.oracleStorage = value;
  const auto create = eat("CREATE");
  const auto drop = !create && eat("DROP");
  if (!create && !drop) expect("ALTER");
  if (!create && !drop && eat("DATABASE")) {
    if (eat("DEFAULT")) {
      value->action = eat("TEMPORARY") ? Action::DefaultTemporary : Action::DefaultPermanent;
      expect("TABLESPACE");
      value->name = namePart();
    } else {
      value->tempfile = eat("TEMPFILE");
      if (!value->tempfile) expect("DATAFILE");
      value->reference = oracleStorageFileReference();
      if (eat("RESIZE")) {
        value->action = Action::DatabaseFileResize;
        value->size = oracleStorageSize();
      } else {
        value->action = Action::DatabaseFileAutoextend;
        value->autoextend = oracleFileAutoextend();
      }
    }
  } else {
    if (create) {
      if (eat("BIGFILE")) value->bigfile = true;
      else if (eat("SMALLFILE")) value->bigfile = false;
      if (eat("TEMPORARY")) value->kind = Space::Temporary;
      else if (eat("UNDO")) value->kind = Space::Undo;
    }
    expect("TABLESPACE");
    const auto guards = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard);
    if (guards == FeatureStatus::Available && completionNameAhead())
      nameCompletionProbe_->keywords = {create ? "IF NOT EXISTS" : "IF EXISTS"};
    if (at("IF")) {
      if (guards != FeatureStatus::Available)
        fail("guarded Oracle tablespace DDL requires Oracle 19.28 or 23ai or later", DiagnosticCode::UnsupportedVersion);
      take();
      if (create) expect("NOT");
      expect("EXISTS");
      value->guarded = true;
    }
    value->name = namePart();
    if (create) {
      value->action = Action::Create;
      oracleCreateStorage(*value);
    } else if (drop) {
      value->action = Action::Drop;
      if (eat("INCLUDING")) {
        expect("CONTENTS");
        value->includingContents = true;
        if (eat("AND")) {
          expect("DATAFILES");
          value->removeFiles = true;
        } else if (eat("KEEP")) {
          expect("DATAFILES");
          value->removeFiles = false;
        }
        if (eat("CASCADE")) {
          expect("CONSTRAINTS");
          value->cascadeConstraints = true;
        }
      }
    } else oracleAlterStorage(*value);
  }
  value->origin = {begin, previous().range.end};
  return statement;
}
} // namespace navidog::sql::compiler
