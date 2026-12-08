#include "ai_protocol.hpp"
#include <QJsonDocument>

namespace quesail {
namespace {
constexpr qsizetype maxStreamContentBytes = 1024 * 1024;
constexpr qsizetype maxStreamEventBytes = 8 * 1024 * 1024;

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
    QJsonObject body{{"model", model.model}, {"messages", messages}, {"stream", model.stream}};
    if (model.stream && model.endpoint.host() == "api.openai.com")
        body.insert("stream_options", QJsonObject{{"include_usage", true}});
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
    if (const auto limit = aiEffectiveOutputTokens(model); limit > 0)
        body.insert(model.endpoint.host() == "api.openai.com" ? "max_completion_tokens" : "max_tokens", limit);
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
    QJsonObject body{{"model", model.model}, {"input", input}, {"store", false}, {"stream", model.stream}};
    if (!definitions.isEmpty()) {
        body.insert("tools", definitions);
        body.insert("include", QJsonArray{"reasoning.encrypted_content"});
    }
    if (!model.reasoning.isEmpty())
        body.insert("reasoning", QJsonObject{{"effort", model.reasoning}});
    if (const auto limit = aiEffectiveOutputTokens(model); limit > 0)
        body.insert("max_output_tokens", limit);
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
    if (model.stream)
        body.insert("stream", true);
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
        const auto choice = choices.first().toObject();
        const auto reason = choice.value("finish_reason").toString();
        if (reason == "length" || reason == "content_filter")
            return {};
        const auto message = choice.value("message").toObject();
        answer = message.value("content").toString() + textPieces(message.value("content").toArray(), "text");
        calls = message.value("tool_calls").toArray();
    } else if (api == AiApi::OpenAiResponses) {
        const auto status = reply.value("status").toString();
        if (!status.isEmpty() && status != "completed")
            return {};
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
        if (reply.value("stop_reason") == "max_tokens")
            return {};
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
    const auto usage = reply.value("usage").toObject();
    const auto input = usage.value(api == AiApi::ChatCompletions ? "prompt_tokens" : "input_tokens");
    const auto output = usage.value(api == AiApi::ChatCompletions ? "completion_tokens" : "output_tokens");
    if (input.isDouble() || output.isDouble())
        message.insert("usage", QJsonObject{{"input", input}, {"output", output}});
    return message;
}
QString AiStreamReply::append(const QByteArray &chunk) {
    if (!error_.isEmpty())
        return {};
    buffer_.append(chunk);
    QString deltas;
    qsizetype offset = 0;
    for (auto end = buffer_.indexOf('\n'); end >= 0; end = buffer_.indexOf('\n', offset)) {
        auto line = buffer_.mid(offset, end - offset);
        offset = end + 1;
        if (line.endsWith('\r'))
            line.chop(1);
        if (line.isEmpty()) {
            if (!payload_.isEmpty())
                deltas += event(payload_, eventType_);
            payload_.clear();
            eventType_.clear();
            if (!error_.isEmpty())
                break;
            continue;
        }
        if (line.startsWith("data:")) {
            if (payload_.size() + line.size() + 1 > maxStreamEventBytes) {
                error_ = QStringLiteral("模型返回的单个流式事件超过大小限制。");
                break;
            }
            if (!payload_.isEmpty())
                payload_.append('\n');
            payload_.append(line.mid(line.startsWith("data: ") ? 6 : 5));
        } else if (line.startsWith("event:")) {
            eventType_ = line.mid(6).trimmed();
        }
    }
    buffer_.remove(0, offset);
    if (error_.isEmpty() && buffer_.size() + payload_.size() > maxStreamEventBytes)
        error_ = QStringLiteral("模型返回的单个流式事件超过大小限制。");
    return deltas;
}

bool AiStreamReply::accountContent(qsizetype bytes) {
    if (bytes > maxStreamContentBytes - contentBytes_) {
        error_ = QStringLiteral("模型正文或工具参数超过 1 MiB 的内容上限。请分段生成。");
        return false;
    }
    contentBytes_ += bytes;
    return true;
}

QString AiStreamReply::finish() {
    auto trailing = append("\n\n");
    if (!done_ && error_.isEmpty())
        error_ = QStringLiteral("模型连接在回复完成前断开。");
    return trailing;
}

QString AiStreamReply::event(const QByteArray &payload, const QByteArray &eventType) {
    if (!error_.isEmpty() || (done_ && api_ != AiApi::ChatCompletions))
        return {};
    if (payload.trimmed() == "[DONE]") {
        if (api_ == AiApi::ChatCompletions && items_.isEmpty())
            done_ = true;
        return {};
    }
    const auto json = QJsonDocument::fromJson(payload);
    if (!json.isObject()) {
        if (!done_)
            error_ = QStringLiteral("模型返回了无法读取的流式数据。");
        return {};
    }
    const auto value = json.object();
    // Chat Completions can send usage after the choice's finish_reason.
    if (api_ == AiApi::ChatCompletions) {
        const auto reported = value.value("usage").toObject();
        for (const QString key : {"prompt_tokens", "completion_tokens"})
            if (reported.value(key).isDouble())
                usage_.insert(key, reported.value(key));
    }
    if (done_)
        return {};
    const auto type = value.value("type").toString(QString::fromUtf8(eventType));
    if (type == "error" || value.contains("error")) {
        error_ = QStringLiteral("模型服务报告流式请求失败。");
        return {};
    }
    switch (api_) {
    case AiApi::ChatCompletions: return chatEvent(value);
    case AiApi::OpenAiResponses: return responsesEvent(type, value);
    case AiApi::AnthropicMessages: return anthropicEvent(type, value);
    }
    return {};
}

QString AiStreamReply::chatEvent(const QJsonObject &value) {
    const auto choices = value.value("choices").toArray();
    if (choices.isEmpty())
        return {};
    const auto choice = choices.first().toObject();
    const auto delta = choice.value("delta").toObject();
    const auto part = content(delta) + textPieces(delta.value("content").toArray(), "text");
    if (!accountContent(part.toUtf8().size()))
        return {};
    text_ += part;
    for (const auto &entry : delta.value("tool_calls").toArray()) {
        const auto call = entry.toObject();
        const auto index = call.value("index").toInt(-1);
        if (index < 0 || index >= 16) {
            error_ = QStringLiteral("模型返回了无效的工具调用编号。");
            return part;
        }
        const auto prior = items_.value(index);
        const auto priorFunction = prior.value("function").toObject();
        const auto function = call.value("function").toObject();
        const auto id = call.value("id").toString();
        const auto name = function.value("name").toString();
        const auto arguments = function.value("arguments").toString();
        if (!accountContent(id.toUtf8().size() + name.toUtf8().size() + arguments.toUtf8().size()))
            return part;
        items_.insert(index, normalizedCall(
            prior.value("id").toString() + id,
            priorFunction.value("name").toString() + name,
            priorFunction.value("arguments").toString() + arguments));
    }
    const auto reason = choice.value("finish_reason").toString();
    if (reason == "length" || reason == "content_filter") {
        error_ = QStringLiteral("模型在回复完成前停止了输出。");
    } else if (!reason.isEmpty()) {
        if (!items_.isEmpty() && reason != "tool_calls")
            error_ = QStringLiteral("模型返回了未完成的工具调用。");
        else
            done_ = true;
    }
    return part;
}

QString AiStreamReply::responsesEvent(const QString &type, const QJsonObject &value) {
    if (type == "response.output_text.delta") {
        const auto part = value.value("delta").toString();
        return accountContent(part.toUtf8().size()) ? part : QString{};
    }
    if (type == "response.completed") {
        const auto response = value.value("response").toObject();
        const auto status = response.value("status").toString();
        if (status.isEmpty() || status == "completed") {
            // The completed event includes the earlier text deltas again.
            contentBytes_ = 0;
            const auto output = QJsonDocument(response.value("output").toArray()).toJson(QJsonDocument::Compact);
            if (accountContent(output.size())) {
                finalMessage_ = aiProviderReply(api_, response);
                done_ = true;
            }
        }
    } else if (type == "response.incomplete" || type == "response.failed") {
        error_ = QStringLiteral("模型在回复完成前停止了输出。");
    }
    return {};
}

QString AiStreamReply::anthropicEvent(const QString &type, const QJsonObject &value) {
    const auto reported = (type == "message_start" ? value.value("message").toObject() : value)
        .value("usage").toObject();
    for (const QString key : {"input_tokens", "output_tokens"})
        if (reported.value(key).isDouble())
            usage_.insert(key, reported.value(key));
    if (type == "message_stop") {
        done_ = openBlocks_.isEmpty();
        return {};
    }
    if (type == "message_delta" && value.value("delta").toObject().value("stop_reason") == "max_tokens") {
        error_ = QStringLiteral("模型已达到输出上限。");
        return {};
    }
    if (type != "content_block_start" && type != "content_block_delta" && type != "content_block_stop")
        return {};
    const auto index = value.value("index").toInt(-1);
    if (index < 0 || index >= 128 || (type == "content_block_start" ? items_.contains(index) : !openBlocks_.contains(index))) {
        error_ = QStringLiteral("模型返回了无效的回复片段。");
        return {};
    }
    if (type == "content_block_start") {
        const auto block = value.value("content_block").toObject();
        if (!accountContent(QJsonDocument(block).toJson(QJsonDocument::Compact).size()))
            return {};
        items_.insert(index, block);
        openBlocks_.insert(index);
        return block.value("type") == "text" ? block.value("text").toString() : QString{};
    }
    if (type == "content_block_stop") {
        openBlocks_.remove(index);
        if (partialInputs_.contains(index)) {
            const auto input = QJsonDocument::fromJson(partialInputs_.take(index).toUtf8());
            if (!input.isObject()) {
                error_ = QStringLiteral("模型返回了不完整的工具参数。");
                return {};
            }
            items_[index].insert("input", input.object());
        }
        return {};
    }
    const auto delta = value.value("delta").toObject();
    const auto kind = delta.value("type").toString();
    if (kind == "input_json_delta") {
        const auto part = delta.value("partial_json").toString();
        if (!part.isEmpty() && accountContent(part.toUtf8().size()))
            partialInputs_[index] += part;
        return {};
    }
    const auto key = kind == "text_delta" ? QStringLiteral("text") :
                     kind == "thinking_delta" ? QStringLiteral("thinking") :
                     kind == "signature_delta" ? QStringLiteral("signature") : QString{};
    if (key.isEmpty())
        return {};
    const auto part = delta.value(key).toString();
    if (!accountContent(part.toUtf8().size()))
        return {};
    auto &block = items_[index];
    block.insert(key, block.value(key).toString() + part);
    return kind == "text_delta" ? part : QString{};
}

QJsonObject AiStreamReply::message() const {
    if (!done_ || !error_.isEmpty() || !partialInputs_.isEmpty())
        return {};
    if (api_ == AiApi::OpenAiResponses)
        return finalMessage_;
    QJsonArray items;
    for (const auto &item : items_)
        items.append(item);
    if (api_ == AiApi::AnthropicMessages)
        return aiProviderReply(api_, {{"content", items}, {"usage", usage_}});
    return aiProviderReply(api_, {{"usage", usage_}, {"choices", QJsonArray{QJsonObject{
        {"message", QJsonObject{{"content", text_}, {"tool_calls", items}}}}}}});
}

}
