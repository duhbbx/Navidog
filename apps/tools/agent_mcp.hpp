#pragma once
#include "quesail/agent_access.hpp"
#include <cstdio>

void writeAgentJson(FILE *stream, const QJsonObject &object);
int runAgentStdioMcp(const QString &workspace, const quesail::AgentScope &scope, bool readOnly, bool allowReviewRequest);
int runAgentHttpMcp(const QString &workspace, const quesail::AgentScope &scope, int port, bool readOnly);
