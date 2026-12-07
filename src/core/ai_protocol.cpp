#include "ai_protocol.hpp"
#include <QJsonDocument>

namespace quesail {
namespace {
QString role(const QJsonObject &message) { return message.value("role").toString(); }
QString content(const QJsonObject &message) { return message.value("content").toString(); }

QString callArguments(const QJsonObject &call) {
    return call.value("function").toObject().value("arguments").toString();
}

QJsonObject normalizedCall(const QString &id, const QString &name, const QString &arguments) {
    return {{"id", id}, {"type", "function"},
            {"function", QJsonObject{{"name", name}, {"arguments", arguments}}}};
}

QJsonObject chatBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools) {
    QJsonObject body{{"model", model.model}, {"messages", messages}, {"stream", false}};
    QJsonArray definitions;
    for (const auto &entry : tools) {
        const auto definition = entry.toObject();
        definitions.append(QJsonObject{{"type", "function"},
            {"function", QJsonObject{{"name", definition.value("name")},
                {"description", definition.value("description")}, {"parameters", definition.value("inputSchema")}}}});
    }
    if (!definitions.isEmpty())
        body.insert("tools", definitions);
    if (!model.reasoning.isEmpty())
        body.insert("reasoning_effort", model.reasoning);
    if (model.outputTokens > 0)
        body.insert(model.endpoint.host() == "api.openai.com" ? "max_completion_tokens" : "max_tokens", model.outputTokens);
    return body;
}

QJsonObject responsesBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools) {
    QJsonArray input;
    for (const auto &entry : messages) {
        const auto message = entry.toObject();
        const auto author = role(message);
        if (author == "tool") {
            input.append(QJsonObject{{"type", "function_call_output"}, {"call_id", message.value("tool_call_id")},
                                      {"output", content(message)}});
        } else if (author == "assistant" && message.value("providerItems").isArray()) {
            for (const auto &item : message.value("providerItems").toArray())
                input.append(item);
        } else {
            input.append(QJsonObject{{"role", author}, {"content", content(message)}});
        }
    }
    QJsonArray definitions;
    for (const auto &entry : tools) {
        const auto definition = entry.toObject();
        definitions.append(QJsonObject{{"type", "function"}, {"name", definition.value("name")},
            {"description", definition.value("description")}, {"parameters", definition.value("inputSchema")},
            {"strict", false}});
    }
    QJsonObject body{{"model", model.model}, {"input", input}, {"store", false}, {"stream", false}};
    if (!definitions.isEmpty()) {
        body.insert("tools", definitions);
        body.insert("include", QJsonArray{"reasoning.encrypted_content"});
    }
    if (!model.reasoning.isEmpty())
        body.insert("reasoning", QJsonObject{{"effort", model.reasoning}});
    if (model.outputTokens > 0)
        body.insert("max_output_tokens", model.outputTokens);
    return body;
}

QJsonObject anthropicBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools) {
    QStringList system;
    QJsonArray conversation;
    auto append = [&conversation](const QString &author, const QJsonArray &blocks) {
        if (!conversation.isEmpty() && role(conversation.last().toObject()) == author) {
            auto previous = conversation.last().toObject().value("content").toArray();
            for (const auto &block : blocks)
                previous.append(block);
            conversation.replace(conversation.size() - 1, QJsonObject{{"role", author}, {"content", previous}});
        } else {
            conversation.append(QJsonObject{{"role", author}, {"content", blocks}});
        }
    };
    for (const auto &entry : messages) {
        const auto message = entry.toObject();
        const auto author = role(message);
        if (author == "system") {
            system.append(content(message));
            continue;
        }
        if (author == "tool") {
            const auto text = content(message);
            const bool error = QJsonDocument::fromJson(text.toUtf8()).object().contains("error");
            append("user", {QJsonObject{{"type", "tool_result"}, {"tool_use_id", message.value("tool_call_id")},
                                       {"content", text}, {"is_error", error}}});
            continue;
        }
        QJsonArray blocks;
        if (author == "assistant" && message.value("providerItems").isArray()) {
            blocks = message.value("providerItems").toArray();
        } else {
            if (!content(message).isEmpty())
                blocks.append(QJsonObject{{"type", "text"}, {"text", content(message)}});
            for (const auto &value : message.value("tool_calls").toArray()) {
                const auto call = value.toObject();
                blocks.append(QJsonObject{{"type", "tool_use"}, {"id", call.value("id")},
                    {"name", call.value("function").toObject().value("name")},
                    {"input", QJsonDocument::fromJson(callArguments(call).toUtf8()).object()}});
            }
        }
        if (!blocks.isEmpty())
            append(author, blocks);
    }
    QJsonObject body{{"model", model.model}, {"system", system.join("\n\n")}, {"messages", conversation},
                     {"max_tokens", model.outputTokens > 0 ? model.outputTokens : 4096}};
    QJsonArray definitions;
    for (const auto &entry : tools) {
        const auto definition = entry.toObject();
        definitions.append(QJsonObject{{"name", definition.value("name")}, {"description", definition.value("description")},
                                       {"input_schema", definition.value("inputSchema")}});
    }
    if (!definitions.isEmpty())
        body.insert("tools", definitions);
    return body;
}

QString textPieces(const QJsonArray &blocks, const QString &type) {
    QString text;
    for (const auto &entry : blocks) {
        const auto block = entry.toObject();
        if (block.value("type").toString() == type)
            text += block.value("text").toString();
    }
    return text;
}
}

QJsonObject aiProviderBody(const AiModelRequest &model, const QJsonArray &messages, const QJsonArray &tools) {
    switch (model.api) {
    case AiApi::OpenAiResponses: return responsesBody(model, messages, tools);
    case AiApi::AnthropicMessages: return anthropicBody(model, messages, tools);
    default: return chatBody(model, messages, tools);
    }
}

QJsonObject aiProviderReply(AiApi api, const QJsonObject &reply) {
    QJsonArray calls, providerItems;
    QString answer;
    if (api == AiApi::ChatCompletions) {
        const auto choices = reply.value("choices").toArray();
        if (choices.isEmpty())
            return {};
        const auto message = choices.first().toObject().value("message").toObject();
        answer = message.value("content").toString() + textPieces(message.value("content").toArray(), "text");
        calls = message.value("tool_calls").toArray();
    } else if (api == AiApi::OpenAiResponses) {
        providerItems = reply.value("output").toArray();
        for (const auto &value : std::as_const(providerItems)) {
            const auto item = value.toObject();
            const auto type = item.value("type").toString();
            if (type == "message")
                answer += textPieces(item.value("content").toArray(), "output_text");
            else if (type == "function_call")
                calls.append(normalizedCall(item.value("call_id").toString(),
                    item.value("name").toString(), item.value("arguments").toString()));
        }
    } else {
        providerItems = reply.value("content").toArray();
        answer = textPieces(providerItems, "text");
        for (const auto &value : std::as_const(providerItems)) {
            const auto item = value.toObject();
            if (item.value("type").toString() == "tool_use")
                calls.append(normalizedCall(item.value("id").toString(), item.value("name").toString(),
                    QString::fromUtf8(QJsonDocument(item.value("input").toObject()).toJson(QJsonDocument::Compact))));
        }
    }
    if (answer.trimmed().isEmpty() && calls.isEmpty())
        return {};
    QJsonObject message{{"role", "assistant"}, {"content", answer}};
    if (!calls.isEmpty())
        message.insert("tool_calls", calls);
    if (!providerItems.isEmpty())
        message.insert("providerItems", providerItems);
    return message;
}
}
