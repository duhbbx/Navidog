#include "db2_registers.hpp"
#include <algorithm>
#include <set>

namespace quesail::sql::compiler {
std::optional<Diagnostic> observeDb2Path(NameResolutionContext &context, const Db2PathSetting &setting) {
  std::vector<std::string> written;
  std::set<std::string> names;
  std::size_t bytes = 0;
  const auto append = [&](std::string_view name, SourceRange origin) -> std::optional<Diagnostic> {
    const auto invalid = [&](std::string message) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    if (!db2SchemaValueFits(name)) return invalid("Db2 path entries must occupy 1 to 128 bytes");
    const auto last = name.find_last_not_of(' ');
    if (last == std::string_view::npos) return invalid("Db2 path entries cannot consist only of spaces");
    name = name.substr(0, last + 1);
    if (name == "SYSPUBLIC") return invalid("SYSPUBLIC cannot appear in a Db2 SQL path");
    if (!names.emplace(name).second) return invalid("Db2 path contains the schema more than once: " + std::string(name));
    bytes += name.size() + 2 + std::count(name.begin(), name.end(), '"') + !written.empty();
    if (bytes > 2048) return invalid("Db2 CURRENT PATH exceeds its 2048-byte serialized limit");
    written.emplace_back(name);
    return {};
  };
  bool resolved = true;
  for (const auto &term : setting.terms) {
    switch (term.kind) {
    case Db2PathTermKind::Identifier:
    case Db2PathTermKind::String:
      if (auto error = append(term.value, term.origin)) return error;
      break;
    case Db2PathTermKind::SystemPath:
      for (const auto schema : db2SystemPath)
        if (auto error = append(schema, term.origin)) return error;
      break;
    case Db2PathTermKind::CurrentPath:
      if (context.db2RoutinePath) {
        for (const auto &schema : *context.db2RoutinePath)
          if (auto error = append(schema, term.origin)) return error;
      } else {
        resolved = false;
      }
      break;
    case Db2PathTermKind::HostVariable:
    case Db2PathTermKind::PackagePath:
    case Db2PathTermKind::User:
      resolved = false;
      break;
    }
  }
  context.db2RoutinePath = resolved ? std::make_shared<const std::vector<std::string>>(std::move(written)) : nullptr;
  return {};
}
} // namespace quesail::sql::compiler
