#pragma once

#include "quesail/database_types.hpp"
#include <QPlainTextEdit>
#include <QPointer>
#include <functional>

class SqlEditor;

struct QueryMessageSource {
    QPointer<QTextDocument> document;
    int revision = -1;
    int start = 0;
    int length = 0;
};

class QueryMessages final : public QPlainTextEdit {
public:
    explicit QueryMessages(SqlEditor& editor);
    void setDatabaseKind(quesail::DatabaseKind kind) { kind_ = kind; }
    void appendSql(const QString& heading, const QString& displaySql,
                   const QueryMessageSource& = {}, int begin = 0, int end = 0);
    void appendOutcome(const QString &summary, bool failed);
    std::function<void(const QString&)> statusChanged;
    std::function<bool()> hasAiError;
    std::function<void()> fixWithAi;

protected:
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    bool locate(const QTextBlock&);
    SqlEditor& editor_;
    quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
};
