#pragma once

#include "navidog/debugger.hpp"

namespace navidog {
bool interSystemsDebuggerAvailable();

class AtelierDebugFrames {
public:
    // Atelier sends base64 XML packets prefixed by their encoded length and a pipe.
    QVector<QByteArray> push(QByteArray bytes);
private:
    QByteArray pending_;
    qsizetype length_ = 0;
};

class InterSystemsDebugger {
public:
    InterSystemsDebugger(ConnectionProfile, DebugSession::Factory);
    ~InterSystemsDebugger();
    DebugCapabilities inspect(const CatalogNode&, const Cancellation&);
    DebugSnapshot start(const DebugStart&, const QVector<DebugBreakpoint>&, const QStringList&,
                        const Cancellation&, const Cancellation& targetCancel);
    DebugSnapshot advance(DebugCommand, const Cancellation&);
    DebugSnapshot refresh(int, const QVector<DebugBreakpoint>&, const QStringList&, const Cancellation&);
    DebugSnapshot stop();
    std::optional<DebugSnapshot> heartbeat();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
