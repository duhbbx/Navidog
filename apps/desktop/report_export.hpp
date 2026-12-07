#pragma once

#include "quesail/er_model.hpp"
#include "dictionary_document.hpp"
#include "export_paths.hpp"

namespace quesail { struct DatabaseDictionary; }

namespace quesail::ui {
enum class ReportDocumentFormat { Pdf, Word };
void exportDatabaseDictionary(const DatabaseDictionary&, const QString& path, ReportDocumentFormat,
                              const Cancellation&);
void exportDatabaseDictionary(const DatabaseDictionary&, const DictionaryLayout&, const QString& path,
                              ReportDocumentFormat, const Cancellation&);
}

namespace quesail::ui::er {
enum ExportFormat { Markdown = 1, Pdf = 2, Word = 4 };
QString exportReport(const quesail::er::Project&, const QString& destination, int formats,
                     const quesail::Cancellation&, const std::function<void(int,int)>& progress = {},
                     const ExportContext& context = {});
}
