#pragma once
#include "agent_access.hpp"
#include <QObject>
#include <QSet>
#include <memory>

class QProcess;
class QTemporaryDir;

namespace quesail {

enum class AiCliKind { Codex, ClaudeCode };
QString aiCliExecutable(AiCliKind kind, const QString &configured = {});

class AiLocalCli final : public QObject {
    Q_OBJECT
public:
    explicit AiLocalCli(QObject *parent = nullptr);
    ~AiLocalCli() override;
    bool active() const;
    void run(AiCliKind kind, const QString &executable, const QString &model, const QString &prompt,
             const QString &directory = {}, const AgentScope &scope = {}, bool requestWriteReview = false,
             bool finalMessageOnly = false);
    void probe(AiCliKind kind, const QString &executable);
    void cancel();

signals:
    void answerDelta(const QString &text);
    void answerReset();
    void completed(const QString &answer);
    void versionReady(const QString &version);
    void failed(const QString &message);
    void reviewSubmitted(const QString &id);
    void toolObserved(const QString &name, const QJsonObject &arguments);

private:
    void start(const QString &path, const QStringList &arguments, const QByteArray &input, bool probe);
    void collect();
    void parseCodexEvent(const QByteArray &line);
    void parseClaudeEvent(const QByteArray &line);
    QProcess *process_;
    std::unique_ptr<QTemporaryDir> runDirectory_;
    QByteArray output_;
    QString answer_;
    QSet<QString> reviewCalls_;
    QString error_;
    AiCliKind kind_ = AiCliKind::Codex;
    bool probe_ = false, cancelled_ = false, finalMessageOnly_ = false;
};

}
