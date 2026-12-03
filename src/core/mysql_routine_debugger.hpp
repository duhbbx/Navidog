#pragma once

#include "navidog/debugger.hpp"

namespace navidog {

// Executes an instrumented copy only on the explicitly selected test
// connection.
class MySqlRoutineDebugger {
  public:
    MySqlRoutineDebugger(ConnectionProfile, DebugSession::Factory);
    ~MySqlRoutineDebugger();
    DebugCapabilities inspect(const CatalogNode &, const Cancellation &);
    DebugSnapshot start(const DebugStart &, QVector<DebugBreakpoint>,
                        const Cancellation &, const Cancellation &);
    DebugSnapshot advance(DebugCommand, const Cancellation &);
    DebugSnapshot refresh(QVector<DebugBreakpoint>);
    DebugSnapshot stop();
    DebugSnapshot heartbeat();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace navidog
