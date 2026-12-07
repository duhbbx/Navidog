#pragma once

#include "quesail/query_safety.hpp"
#include <QObject>
#include <QThreadPool>
#include <functional>

class QWidget;

class QuerySafetyController final : public QObject {
public:
    using Findings = QVector<quesail::QuerySafetyFinding>;
    using Delivery = std::function<void(Findings)>;

    explicit QuerySafetyController(QObject* parent);
    ~QuerySafetyController() override;

    void assess(const quesail::ConnectionProfile&, const QString& schema, const QString& sql,
                const QVector<quesail::BoundQueryStatement>&, const quesail::QuerySafetyPolicy&,
                bool measure, bool live, const quesail::Cancellation&, Delivery,
                quesail::ImpactQueryTrace = {});

    static bool confirm(QWidget* anchor, const quesail::ConnectionProfile&, const QString& schema,
                        const quesail::QuerySafetyPolicy&, const Findings&);

private:
    void measure(const quesail::ConnectionProfile&, const QString& schema,
                 const QVector<quesail::BoundQueryStatement>&, const quesail::QuerySafetyPolicy&,
                 bool live, Findings, const quesail::Cancellation&, Delivery, quesail::ImpactQueryTrace);
    QThreadPool analysis_, probes_;
    bool liveProbeActive_ = false;
};
