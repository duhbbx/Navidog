#pragma once

#include "quesail/debugger.hpp"

namespace quesail {

class YashanDebugger {
public:
    YashanDebugger(ConnectionProfile, DebugSession::Factory);
    DebugCapabilities inspect(const CatalogNode&, const Cancellation&);
    DebugSnapshot start(const DebugStart&, const QVector<DebugBreakpoint>&, const QStringList&, const Cancellation&);
    DebugSnapshot advance(DebugCommand, const Cancellation&);
    DebugSnapshot refresh(int, const QVector<DebugBreakpoint>&, const QStringList&, const Cancellation&);
    DebugSnapshot stop();

private:
    struct Source {
        qint64 id = 0;
        int subprogram = 0, version = 0;
        QString schema, name, text;
    };
    Source readSource(Database&, const CatalogNode&, const Cancellation&);
    QVector<int> lines(const QVector<DebugBreakpoint>&) const;
    DebugSnapshot update(JdbcDebugAction, const Cancellation&);
    void close();

    ConnectionProfile profile_;
    DebugSession::Factory factory_;
    std::unique_ptr<Database> session_, catalog_;
    QMap<qint64, Source> sources_;
    Source target_;
    CatalogNode node_;
    QVector<int> lines_;
    QStringList expressions_;
    DebugSnapshot snapshot_;
    QString invocation_;
    bool ready_ = false;
    int frame_ = 0;
};

}
