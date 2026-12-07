#pragma once
#include "agent_access.hpp"

namespace quesail {
QString agentDesktopServerName(const QString &workspace);
QJsonArray agentDesktopTools();
AgentToolResult requestAgentDesktop(const QString &workspace, const QString &name, QJsonObject arguments,
                                    const Cancellation &cancel = {});
}
