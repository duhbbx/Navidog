#pragma once

#include "quesail/debugger.hpp"

namespace quesail {
class DamengDebugger {
public:
    explicit DamengDebugger(ConnectionProfile);
    ~DamengDebugger();
    DebugCapabilities inspect(const CatalogNode&, const Cancellation&);
    DebugSnapshot start(const DebugStart&, const QVector<DebugBreakpoint>&, const QStringList&,
                        const Cancellation&, const Cancellation& target);
    DebugSnapshot advance(DebugCommand, const Cancellation&);
    DebugSnapshot refresh(int frame, const QVector<DebugBreakpoint>&, const QStringList&, const Cancellation&);
    DebugSnapshot stop();
    std::optional<DebugSnapshot> heartbeat();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
