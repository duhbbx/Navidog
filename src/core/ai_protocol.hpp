#pragma once
#include "quesail/ai_completion.hpp"

namespace quesail {
QJsonObject aiProviderBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools);
QJsonObject aiProviderReply(AiApi api, const QJsonObject &reply);
}
