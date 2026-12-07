#pragma once

#include "quesail/table_design.hpp"
#include <QObject>
#include <functional>
#include <optional>

class TablePane;
namespace quesail { class QueryService; }

class TableDesignController final : public QObject {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    using HasDataDraft = std::function<bool(const QString &, const quesail::CatalogNode &)>;

    TableDesignController(TablePane &, quesail::QueryService &, ResolveProfile, HasDataDraft);

signals:
    void activityChanged();
    void operationFinished();
    void statusChanged(const QString &);
    void errorOccurred(const QString &title, const QString &detail);
    void structureSaved(const QString &profileId, const quesail::CatalogNode &);

private:
    enum class Operation { Idle, Read, Save };
    void reload();
    void save();
    void start(Operation, const QString &id, const QString &message);
    void complete(const QString &id, const quesail::TableDesignResult &);

    TablePane &pane_;
    quesail::QueryService &service_;
    ResolveProfile resolveProfile_;
    HasDataDraft hasDataDraft_;
    Operation operation_ = Operation::Idle;
    QString requestId_;
};
