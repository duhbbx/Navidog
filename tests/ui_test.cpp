#include "sqlite_fixture.hpp"
#include "task_center.hpp"
#include "ssh_terminal.hpp"
#include "ssh_pane.hpp"
#include "redis_browser_pane.hpp"
#include "redis_tools_dialog.hpp"
#include "redis_workspace_tools.hpp"
#include "redis_value_formats.hpp"
#include "quesail/database.hpp"
#include "agent_mcp_settings.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "workspace_session_store.hpp"
#include "quesail/ssh_tunnel.hpp"
#include <QButtonGroup>
#include <QInputDialog>
#include "components.hpp"
#include "java_launch_dialog.hpp"
#include <QSettings>
#include <QStandardItemModel>
#include "debug_pane.hpp"
#include "debug_controller.hpp"
#include "mysql_accounts_pane.hpp"
#include "server_accounts_pane.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/node_actions.hpp"
#include "query_snippet_controller.hpp"
#include "query_session_controller.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include <algorithm>
#include <QtTest>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QToolButton>
#include <QTableView>
#include <QTabWidget>
#include <QTabBar>
#include <QAbstractButton>
#include <QAbstractTextDocumentLayout>
#include <QTreeWidget>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QDropEvent>
#include <QMimeData>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QProcess>
#include <QStandardPaths>
#include <QPushButton>
#include <QLineEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QMenu>
#include <QAction>
#include <QComboBox>
#include <QCompleter>
#include <QInputDialog>
#include <QInputMethodEvent>
#include "message_dialog.hpp"
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QStyleOptionViewItem>
#include <QClipboard>
#include <QTextLayout>
#include <QListView>
#include "ai_assistant.hpp"
#include "main_window.hpp"
#include "export_paths.hpp"
#include "metadata_controller.hpp"
#include "application_help.hpp"
#include "startup_timing.hpp"
#include "operation_monitor.hpp"
#include "quesail/operation_timing.hpp"
#include "navigation_pane.hpp"
#include "quick_entry_bar.hpp"
#include "sql_formatting.hpp"
#include "sql_conversion.hpp"
#include "sql_optimization.hpp"
#include "editor_sql_tools.hpp"
#include "application_settings.hpp"
#include "mysql_event_dialog.hpp"
#include "scheduled_jobs_dialog.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include "dictionary_wizard.hpp"
#include <QListWidget>
#include <QLocale>
#include <QStackedWidget>
#include "editor.hpp"
#include "table_pane.hpp"
#include "data_pane.hpp"
#include "source_pane.hpp"
#include "quesail/sequence_design.hpp"
#include "sequence_dialog.hpp"
#include "quesail/trigger_design.hpp"
#include "objects_pane.hpp"
#include "query_pane.hpp"
#include "er_pane.hpp"
#include "result_grid.hpp"
#include "connection_dialog.hpp"
#include "quesail/driver_packages.hpp"
#include "connection_controller.hpp"
#include "namespace_dialog.hpp"
#include "object_dialogs.hpp"
#include "table_task_dialog.hpp"
#include "table_report_dialog.hpp"
#include <QGraphicsView>
#include <QTreeView>
#include <QStandardItemModel>
#include <QAccessible>
#include <QGraphicsScene>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QHelpEvent>
#include <QToolTip>
#include <QScreen>
#include <QFontMetrics>
#include <QRegularExpression>
#include <QTextBlock>
#include <QAbstractTextDocumentLayout>
#include <QTextLayout>
#include <QTextBrowser>
#include <QTextEdit>

namespace {
QString withSqliteFixture(const QString& directory) {
    quesail::ProfileStore store(quesail::localStorePath(directory));
    auto workspace = store.loadWorkspace();
    const auto existing = std::find_if(workspace.connections.cbegin(), workspace.connections.cend(),
        [](const auto& profile) { return profile.id == "sqlite-fixture"; });
    if (existing == workspace.connections.cend()) {
        quesail::ConnectionProfile profile;
        profile.id = "sqlite-fixture";
        profile.name = "SQLite test fixture";
        profile.database = quesail::test::sqliteFixture(directory);
        workspace.connections.prepend(profile);
        store.saveWorkspace(workspace);
    }
    return directory;
}
} // namespace

class UiTest : public QObject {
    Q_OBJECT
    static void checkDialogAfterMouseRelease(QWidget* target,const QPoint& point,const QString& identity) {
        int opened = 0;
        QTimer closeDialog;
        connect(&closeDialog,&QTimer::timeout,target,[&] {
            for (auto* dialog : target->window()->findChildren<QDialog*>()) {
                if (dialog->isVisible() && (dialog->objectName() == identity || dialog->windowTitle() == identity)) {
                    ++opened;
                    dialog->reject();
                    break;
                }
            }
        });
        closeDialog.start(5);
        QTest::mouseClick(target,Qt::LeftButton,Qt::NoModifier,point);
        QTest::mouseDClick(target,Qt::LeftButton,Qt::NoModifier,point);
        QTest::qWait(25);
        const auto prematurelyOpened = opened;
        QTest::mouseRelease(target,Qt::LeftButton,Qt::NoModifier,point);
        QCOMPARE(prematurelyOpened,0);
        QTRY_COMPARE(opened,1);
        QVERIFY(!QApplication::activeModalWidget());
    }

private slots:
    void startupDoesNotCreateExampleConnection() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        quesail::removeRetiredDemo(directory.path());
        MainWindow window(directory.path());
        const auto *tree = window.findChild<QTreeWidget*>("connectionTree");
        const auto *pane = window.findChild<QueryPane*>();
        QVERIFY(tree && pane);
        QCOMPARE(tree->topLevelItemCount(), 0);
        QVERIFY(pane->profileId.isEmpty());
        QCOMPARE(window.findChild<quesail::QueryService*>()->sessionCount(), 0);
        QVERIFY(!QFileInfo::exists(directory.filePath("harbor-demo.db")));
        QVERIFY(quesail::ProfileStore(quesail::localStorePath(directory.path())).load().isEmpty());
    }

    void retiredConnectionKeepsSqlDraftAndUnrecognizedDatabaseFile() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto storePath = localStorePath(directory.path());
        ConnectionProfile retired;
        retired.id = "harbor-demo";
        retired.name = "Legacy sample";
        retired.database = directory.filePath("harbor-demo.db");
        QFile legacyFile(retired.database);
        QVERIFY(legacyFile.open(QIODevice::WriteOnly));
        const QByteArray contents("preserved legacy database file");
        QCOMPARE(legacyFile.write(contents), contents.size());
        legacyFile.close();
        auto retained = retired;
        retained.id = "user-sqlite";
        retained.name = "User connection";
        ProfileStore(storePath).save({retired, retained});
        const QString sql = "SELECT 'saved query draft';";
        const QJsonArray tabs{
            QJsonObject{{"kind", "data"}, {"profileId", retired.id}, {"object", "orders"}},
            QJsonObject{{"kind", "query"}, {"profileId", retired.id}, {"sql", sql},
                        {"schema", "main"}, {"file", QJsonObject{{"modified", true}}}}};
        LocalStore(storePath).putDocument("workspace-session", QJsonDocument(QJsonObject{
            {"queries", tabs}, {"active", 1}}).toJson(QJsonDocument::Compact));
        removeRetiredDemo(directory.path());
        const auto savedProfiles = QJsonDocument::fromJson(*LocalStore(storePath).document("connections"))
                                      .object()["connections"].toArray();
        QCOMPARE(savedProfiles.size(), 1);
        QCOMPARE(savedProfiles.first().toObject()["id"].toString(), retained.id);
        {
            MainWindow window(directory.path());
            const auto *tree = window.findChild<QTreeWidget*>("connectionTree");
            auto *workspace = window.findChild<QTabWidget*>("queryTabs");
            QVERIFY(tree && workspace);
            QCOMPARE(tree->topLevelItemCount(), 1);
            QCOMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toString(), retained.id);
            QCOMPARE(workspace->count(), 1);
            const auto *pane = qobject_cast<QueryPane*>(workspace->currentWidget());
            QVERIFY(pane && pane->profileId.isEmpty() && pane->schema.isEmpty());
            QCOMPARE(pane->editor->toPlainText(), sql);
            QVERIFY(pane->dirty());
            QVERIFY(window.close());
        }
        MainWindow restored(directory.path());
        QVERIFY(restored.restoredSession());
        const auto *pane = restored.findChild<QueryPane*>();
        QVERIFY(pane && pane->profileId.isEmpty());
        QCOMPARE(pane->editor->toPlainText(), sql);
        ProfileStore(storePath).save({});
        removeRetiredDemo(directory.path());
        QVERIFY(legacyFile.open(QIODevice::ReadOnly));
        QCOMPARE(legacyFile.readAll(), contents);
    }

    void aiDraftKeepsTheRequestConnection() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        quesail::ConnectionProfile first;
        first.id = "ai-fixture-first";
        first.name = "First fixture";
        first.database = quesail::test::sqliteFixture(directory.path());
        auto second = first;
        second.id = "ai-fixture-second";
        second.name = "Second fixture";
        quesail::ProfileStore(quesail::localStorePath(directory.path())).save({first, second});

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QPointer<QTcpSocket> request;
        QByteArray received;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            request = server.nextPendingConnection();
            connect(request, &QTcpSocket::readyRead, &server, [&] { received += request->readAll(); });
        });

        QSettings settings;
        const auto oldEndpoint = settings.value("ai/endpoint");
        const auto oldModel = settings.value("ai/model");
        const auto restore = qScopeGuard([&] {
            if (oldEndpoint.isValid()) settings.setValue("ai/endpoint", oldEndpoint);
            else settings.remove("ai/endpoint");
            if (oldModel.isValid()) settings.setValue("ai/model", oldModel);
            else settings.remove("ai/model");
        });
        settings.setValue("ai/endpoint", QString("http://127.0.0.1:%1/v1").arg(server.serverPort()));
        settings.setValue("ai/model", "fixture");

        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.resize(1250, 810);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(original);
        original->profileId = first.id;
        original->database = first.database;
        original->editor->setPlainText("SELECT id FROM customers;");
        original->editor->selectAll();

        auto *action = window.findChild<QAction *>("menuAiAssistant");
        QVERIFY(action);
        action->trigger();
        auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
        QVERIFY(assistant && assistant->isVisible());
        auto *sidebar = window.findChild<QSplitter *>("aiWorkspaceSplitter");
        auto *mode = assistant->findChild<QComboBox *>("aiMode");
        auto *model = assistant->findChild<QComboBox *>("aiActiveModel");
        auto *send = assistant->findChild<QPushButton *>("aiSend");
        auto *expand = assistant->findChild<QPushButton *>("aiExpandConversation");
        QVERIFY(sidebar && mode && model && send && expand);
        QCOMPARE(sidebar->widget(1), static_cast<QWidget *>(assistant));
        sidebar->setSizes({580, 330});
        QCoreApplication::processEvents();
        auto *toolbar = window.findChild<QWidget *>("globalToolbar");
        QVERIFY(toolbar);
        QCOMPARE(assistant->mapTo(&window, QPoint()).y(), toolbar->mapTo(&window, QPoint()).y());
        QCOMPARE(mode->geometry().center().y(), model->geometry().center().y());
        QCOMPARE(model->geometry().center().y(), send->geometry().center().y());
        mode->showPopup();
        auto *operationMenu = mode->findChild<QFrame *>("aiOperationPopup");
        auto *operations = mode->findChild<QListWidget *>("aiOperationOptions");
        auto *agentTab = mode->findChild<QPushButton *>("aiOperationAgent");
        QVERIFY(operationMenu && operationMenu->isVisible() && operations && agentTab);
        QCOMPARE(operations->findItems("生成样例", Qt::MatchExactly).size(), 1);
        QCOMPARE(mode->currentData().toString(), QString("ask"));
        QTest::keyClick(operations, Qt::Key_Right);
        QTRY_VERIFY(agentTab->isChecked());
        QCOMPARE(mode->currentData().toString(), QString("ask"));
        const auto drafts = operations->findItems("生成 SQL 草稿", Qt::MatchExactly);
        QCOMPARE(drafts.size(), 1);
        QCOMPARE(operations->findItems("直接执行 SQL", Qt::MatchExactly).size(), 1);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty())
            QVERIFY(operationMenu->grab().save(QDir(path).filePath("ai-operation-agent.png")));
        operations->setCurrentItem(drafts.front());
        QTest::keyClick(operations, Qt::Key_Return);
        QTRY_VERIFY(!operationMenu->isVisible());
        QCOMPARE(mode->currentData().toString(), QString("agent/draft"));
        mode->showPopup();
        QVERIFY(agentTab->isChecked());
        QTest::keyClick(operations, Qt::Key_Left);
        QTRY_VERIFY(mode->findChild<QPushButton *>("aiOperationAsk")->isChecked());
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty())
            QVERIFY(operationMenu->grab().save(QDir(path).filePath("ai-operation-ask.png")));
        QTest::keyClick(operations, Qt::Key_Escape);
        QTRY_VERIFY(!operationMenu->isVisible());
        QCOMPARE(mode->currentData().toString(), QString("agent/draft"));
        expand->click();
        QVERIFY(sidebar->widget(0)->isHidden());
        expand->click();
        QVERIFY(sidebar->widget(0)->isVisible());
        action->trigger();
        QVERIFY(assistant->isHidden());
        action->trigger();
        QVERIFY(assistant->isVisible());
        auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
        auto *composerSplit = assistant->findChild<QSplitter *>("aiComposerSplit");
        QVERIFY(question && composerSplit && composerSplit->orientation() == Qt::Vertical);
        auto *grip = composerSplit->handle(1);
        const auto startingHeight = question->height();
        QVERIFY(startingHeight >= 44 && startingHeight < 110);
        question->setPlainText("待发送草稿");
        const auto center = grip->rect().center();
        QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(grip, center - QPoint(0, 64));
        QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(question->height() > startingHeight);
        QCOMPARE(question->toPlainText(), QString("待发送草稿"));
        const auto grownHeight = question->height();
        QApplication::setActiveWindow(&window);
        grip->setFocus();
        QTest::keyClick(grip, Qt::Key_Down);
        QTRY_VERIFY(question->height() < grownHeight);
        QVERIFY(question->height() >= question->minimumHeight());
        question->clear();
        auto *attach = window.findChild<QAction *>("menuSendSelectionToAi");
        QVERIFY(attach);
        attach->trigger();
        QVERIFY(assistant->findChild<QLabel *>("aiEditorAttachment")->isVisible());
        QVERIFY(question->toPlainText().isEmpty());
        original->editor->moveCursor(QTextCursor::End);

        window.findChild<QToolButton *>("newQuery")->click();
        auto *other = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(other && other != original);
        other->profileId = second.id;
        other->database = second.database;
        other->editor->setPlainText("SELECT 99;");
        question->setPlainText("写一条测试 SQL");
        QTest::keyClick(question, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(received.contains("SELECT id FROM customers;"));
        QVERIFY(received.contains("currentTab"));
        QVERIFY(received.contains("Generate SQL for the latest request"));
        QVERIFY(!received.contains("\"tools\":"));
        QVERIFY(!received.contains("SELECT 99;"));
        QVERIFY(!assistant->findChild<QPushButton *>("aiClearHistory")->isEnabled());
        QVERIFY(!assistant->findChild<QPushButton *>("aiNewChat")->isEnabled());

        const QString markdown = "## 查询草稿\n\n按 **客户** 统计，字段为 `customer_id`。👩‍💻\n\n"
                                 "- 用于检查 SQL 草稿\n\n"
                                 "| 字段 | 示例 |\n| --- | --- |\n| 编号 | 42 |\n\n"
                                 "```sql\nSELECT 42;\n```\n\n"
                                 "```json\n{\"total\": 42,\n\n"
                                 " \"label\": \"A long sample label that wraps inside the narrow conversation pane\",\n"
                                 " \"ready\": true}\n```\n";
        const auto replyJson = [&request](const QString &text) {
            const auto answer = QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{
                {"message", QJsonObject{{"content", text}}}}}}}).toJson(QJsonDocument::Compact);
            request->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                           QByteArray::number(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
            request->disconnectFromHost();
        };
        const auto delta = [](const QString &text) {
            return QByteArray("data: ") + QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{
                {"delta", QJsonObject{{"content", text}}}}}}}).toJson(QJsonDocument::Compact) + "\r\n\r\n";
        };
        QVERIFY(received.contains("\"stream\":true"));
        request->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
        const QString chunkEnd = "用于检查 SQL 草稿";
        const auto splitAt = markdown.indexOf(chunkEnd) + chunkEnd.size();
        request->write(delta(markdown.left(splitAt)));
        QTRY_VERIFY(assistant->findChild<QTextBrowser *>("aiPendingResponse") &&
            assistant->findChild<QTextBrowser *>("aiPendingResponse")->isVisible());
        auto *streamed = assistant->findChild<QTextBrowser *>("aiPendingResponse");
        QVERIFY(!streamed->toPlainText().contains(chunkEnd));
        QTRY_VERIFY(streamed->toPlainText().contains("查询草稿"));
        QTRY_VERIFY(streamed->toPlainText().contains(chunkEnd));
        QVERIFY(streamed->toPlainText().contains("👩‍💻"));
        QVERIFY(!streamed->toPlainText().contains(QChar::ReplacementCharacter));
        QVERIFY(request->state() == QAbstractSocket::ConnectedState);
        QVERIFY(!question->isReadOnly());
        QTest::keyClicks(question, "next draft");
        QTest::keyClick(question, Qt::Key_Enter, Qt::MetaModifier);
        QCOMPARE(question->toPlainText(), QString("next draft"));
        request->write(delta(markdown.mid(splitAt)) + "data: [DONE]\r\n\r\n");
        request->disconnectFromHost();
        QTRY_VERIFY(assistant->findChild<QTextBrowser *>("aiResponse") &&
                    assistant->findChild<QTextBrowser *>("aiResponse")->isVisible());
        auto *displayed = assistant->findChild<QTextBrowser *>("aiResponse");
        QCOMPARE(question->toPlainText(), QString("next draft"));
        auto *open = assistant->findChild<QPushButton *>("aiOpenDraft");
        QVERIFY(open && open->isEnabled());
        QVERIFY(displayed->document()->begin().blockFormat().headingLevel() == 2);
        QVERIFY(displayed->document()->find("客户").charFormat().fontWeight() >= QFont::Bold);
        QVERIFY(displayed->document()->toHtml().contains("<table"));
        QVERIFY(!displayed->toPlainText().contains("```"));
        QCOMPARE(displayed->document()->find("SELECT").charFormat().foreground().color(), QColor("#315bb0"));
        QCOMPARE(displayed->document()->find("true").charFormat().foreground().color(), QColor("#315bb0"));
        auto *chat = displayed->document();
        const auto body = chat->defaultFont();
        const auto bodyPoints = body.pointSizeF() > 0 ? body.pointSizeF() : body.pixelSize() * 72.0 / displayed->logicalDpiY();
        QCOMPARE(chat->find("查询草稿").charFormat().fontPointSize(), bodyPoints + 1.5);
        QVERIFY(chat->find("customer_id").charFormat().fontPointSize() < bodyPoints);
        QVERIFY(chat->find("SELECT").charFormat().fontPointSize() < bodyPoints);

        const auto firstCode = chat->find("total").block();
        const auto lastCode = chat->find("ready").block();
        QVERIFY(firstCode.isValid() && firstCode.next().text().isEmpty() && lastCode.isValid());
        auto *documentLayout = chat->documentLayout();
        const auto firstRect = documentLayout->blockBoundingRect(firstCode);
        const auto lastRect = documentLayout->blockBoundingRect(lastCode);
        QImage background(chat->size().toSize(), QImage::Format_RGB32);
        background.fill(Qt::white);
        QPainter painter(&background);
        QAbstractTextDocumentLayout::PaintContext paintContext;
        documentLayout->draw(&painter, paintContext);
        painter.end();
        const int firstX = qCeil(firstRect.left() + firstCode.blockFormat().leftMargin());
        const int lastX = qFloor(firstRect.right());
        const auto codeBackground = QColor("#edf3f8").rgb();
        QVERIFY(firstX >= 0 && firstX < lastX && lastX <= background.width());
        for (int y = qCeil(firstRect.top()) + 1; y < qFloor(lastRect.bottom()) - 1; ++y) {
            const auto *pixels = reinterpret_cast<const QRgb *>(background.constScanLine(y));
            QVERIFY2(std::find(pixels + firstX, pixels + lastX, codeBackground) != pixels + lastX,
                     qPrintable(QString("Missing code background on row %1").arg(y)));
        }

        if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
            auto *scroll = assistant->findChild<QScrollArea *>("aiTranscript");
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
            QVERIFY(assistant->grab().save(QDir(path).filePath("ai-chat-format-and-grip.png")));
        }
        QVERIFY(!displayed->openExternalLinks());
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::white);
        const auto imagePath = directory.filePath("fixture.png");
        QVERIFY(image.save(imagePath));
        QVERIFY(!displayed->document()->resource(QTextDocument::ImageResource, QUrl::fromLocalFile(imagePath)).isValid());
        const auto sendFollowingQuestion = [&](const QString &text) {
            received.clear();
            question->setPlainText(text);
            assistant->findChild<QPushButton *>("aiSend")->click();
        };
        const auto requestMessages = [&received] {
            const auto start = received.indexOf("\r\n\r\n");
            return start < 0 ? QJsonArray{} : QJsonDocument::fromJson(received.mid(start + 4)).object().value("messages").toArray();
        };
        sendFollowingQuestion("上一条 SQL 返回什么？");
        QTRY_COMPARE(requestMessages().size(), 4);
        QCOMPARE(requestMessages().at(1).toObject().value("content").toString(), QString("写一条测试 SQL"));
        QCOMPARE(requestMessages().at(2).toObject().value("content").toString(), markdown);
        replyJson("它会返回一个值。");
        QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 2);
        QCOMPARE(assistant->findChildren<QTextBrowser *>("aiAsked").size(), 2);

        sendFollowingQuestion("把前两轮总结成一句话。");
        QTRY_COMPARE(requestMessages().size(), 6);
        QCOMPARE(requestMessages().at(4).toObject().value("content").toString(), QString("它会返回一个值。"));
        replyJson("前两轮确认了这条查询返回固定值。");
        QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 3);
        QTRY_VERIFY(open->isEnabled());
        const auto *transcript = assistant->findChild<QScrollArea *>("aiTranscript");
        QVERIFY(transcript);
        QTRY_COMPARE(transcript->verticalScrollBar()->value(), transcript->verticalScrollBar()->maximum());
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(assistant->grab().save(QDir(path).filePath("ai-conversation.png")));
        }
        QSignalSpy execution(&window, &MainWindow::queryFinished);
        open->click();
        auto *draft = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(draft && draft != original && draft != other);
        QCOMPARE(draft->profileId, first.id);
        QCOMPARE(draft->editor->toPlainText(), QString("SELECT 42;"));
        QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;"));
        QCOMPARE(other->editor->toPlainText(), QString("SELECT 99;"));
        QCOMPARE(execution.size(), 0);

        tabs->setCurrentWidget(other);
        other->editor->setPlainText("SELECT 99;\nSELECT missing FROM specimen;");
        quesail::QueryOutcome failed;
        failed.sessionId = other->sessionId;
        failed.failedStatement = 1;
        failed.result.error = "fixture column missing";
        failed.statementTrace.push_back({0, 0, 10, "SELECT 99;"});
        failed.statementTrace.push_back({1, 11, 40, "SELECT missing FROM specimen;"});
        const auto sql = other->editor->toPlainText();
        other->applyOutcome(failed, "fixture execution error", &second,
            {other->editor->document(), other->editor->document()->revision(), 0, int(sql.size())});
        QVERIFY(other->messages->hasAiError());
        question->clear();
        other->messages->fixWithAi();
        QCOMPARE(execution.size(), 0);
        QVERIFY(question->toPlainText().contains("修正"));
        received.clear();
        assistant->findChild<QPushButton *>("aiSend")->click();
        QTRY_VERIFY(received.contains("SELECT missing FROM specimen;"));
        QVERIFY(received.contains("fixture column missing"));
        QVERIFY(!received.contains("SELECT 99;"));
        QCOMPARE(requestMessages().size(), 8);
        const auto earlier = QJsonDocument::fromJson(requestMessages().at(1).toObject().value("content").toString().toUtf8()).object();
        QCOMPARE(earlier.value("question").toString(), QString("写一条测试 SQL"));
        QVERIFY(earlier.value("historicalDatabaseContext").toString().contains(first.name));
        QCOMPARE(requestMessages().at(2).toObject().value("content").toString(), markdown);
        question->setPlainText("保留正在写的草稿");
        assistant->findChild<QPushButton *>("aiStop")->click();
        QCOMPARE(question->toPlainText(), QString("保留正在写的草稿"));
        auto *history = assistant->findChild<QPushButton *>("aiHistory");
        QVERIFY(history && history->isEnabled());
        QVERIFY(assistant->findChildren<QTextBrowser *>("aiResponse").last()->toPlainText().contains("已停止"));
        history->click();
        auto *historySearch = assistant->findChild<QLineEdit *>("aiHistorySearch");
        auto *historyList = assistant->findChild<QListWidget *>("aiHistoryList");
        QVERIFY(historySearch && historyList);
        QCOMPARE(historyList->count(), 1);
        historySearch->setText("没有匹配的内容");
        QCOMPARE(historyList->item(0)->text(), QString("没有匹配的对话"));
        historySearch->setText("测试 SQL");
        QCOMPARE(historyList->count(), 1);
        QCOMPARE(historyList->item(0)->text().section('\n', 0, 0), QString("写一条测试 SQL"));
        assistant->findChild<QPushButton *>("aiHistoryPin")->click();
        QVERIFY(historyList->item(0)->text().startsWith("置顶"));
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_ASSISTANT_CAPTURE"); !path.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(assistant->findChild<QFrame *>("aiHistoryPopup")->grab().save(QDir(path).filePath("ai-history.png")));
        }
        QTimer::singleShot(0, assistant, [assistant] {
            auto *editor = assistant->findChild<QDialog *>("aiChatTextDialog");
            QVERIFY(editor);
            editor->findChild<QLineEdit *>("aiChatTextValue")->setText("SQL 草稿验证");
            editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        assistant->findChild<QPushButton *>("aiHistoryRename")->click();
        QCOMPARE(assistant->findChild<QLabel *>("aiConversationTitle")->text(), QString("SQL 草稿验证"));
        history->click();
        historySearch->setText("草稿验证");
        QTest::keyClick(historySearch, Qt::Key_Return);
        QCOMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 4);
        open = assistant->findChild<QPushButton *>("aiOpenDraft");
        QVERIFY(open && open->isEnabled());
        auto prefs = quesail::loadAiAssistantPreferences(quesail::localStorePath(directory.path()));
        prefs.draftTarget = quesail::AiDraftTarget::MatchingEditor;
        quesail::saveAiAssistantPreferences(quesail::localStorePath(directory.path()), prefs);
        assistant->reloadModelSettings();
        const auto count = tabs->count();
        open->click();
        QCOMPARE(tabs->count(), count);
        QCOMPARE(tabs->currentWidget(), original);
        QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;\n\nSELECT 42;"));
        QCOMPARE(other->editor->toPlainText(), sql);
        original->editor->undo();
        QCOMPARE(original->editor->toPlainText(), QString("SELECT id FROM customers;"));
        QCOMPARE(execution.size(), 0);

        assistant->findChild<QPushButton *>("aiNewChat")->click();
        sendFollowingQuestion("记住这个问题的内部代号");
        QTRY_COMPARE(requestMessages().size(), 2);
        const auto longReply = QString("编号 replay-fixture-head。\n\n") +
            QString("这是为了填满历史预算的测试段落。\n\n").repeated(2100) + "replay-fixture-tail";
        replyJson(longReply);
        QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 1);
        sendFollowingQuestion("刚才给出的代号是什么");
        QTRY_COMPARE(requestMessages().size(), 4);
        const auto replayed = requestMessages().at(2).toObject().value("content").toString();
        QVERIFY(replayed.contains("replay-fixture-head") && replayed.contains("replay-fixture-tail"));
        QVERIFY(replayed.size() < longReply.size());
        assistant->findChild<QPushButton *>("aiStop")->click();
        sendFollowingQuestion("继续回答刚才的问题");
        QTRY_COMPARE(requestMessages().size(), 6);
        QCOMPARE(requestMessages().at(3).toObject().value("content").toString(), QString("刚才给出的代号是什么"));
        QVERIFY(requestMessages().at(4).toObject().value("content").toString().contains("did not finish"));
        assistant->findChild<QPushButton *>("aiStop")->click();

        assistant->findChild<QPushButton *>("aiNewChat")->click();
        tabs->setCurrentWidget(original);
        received.clear();
        question->setPlainText("返回两段独立的查询");
        QTest::keyClick(question, Qt::Key_Enter, Qt::MetaModifier);
        QTRY_COMPARE(requestMessages().size(), 2);
        replyJson("两条查询\n\n```sql\nSELECT 51;\n```\n\n```sql\nSELECT 52;\n```\n");
        QTRY_COMPARE(assistant->findChildren<QTextBrowser *>("aiResponse").size(), 1);
        auto *answer = assistant->findChild<QTextBrowser *>("aiResponse");
        QVector<QUrl> copyLinks, executeLinks;
        for (auto block = answer->document()->begin(); block.isValid(); block = block.next())
            for (auto part = block.begin(); !part.atEnd(); ++part) {
                const auto href = part.fragment().charFormat().anchorHref();
                if (href.endsWith("/copy")) copyLinks.append(QUrl(href));
                if (href.endsWith("/run")) executeLinks.append(QUrl(href));
            }
        QCOMPARE(copyLinks.size(), 2);
        QCOMPARE(executeLinks.size(), 2);
        Q_EMIT answer->anchorClicked(copyLinks.at(1));
        QCOMPARE(QApplication::clipboard()->text(), QString("SELECT 52;"));
        const auto beforeRun = tabs->count();
        Q_EMIT answer->anchorClicked(executeLinks.at(0));
        QTRY_COMPARE(execution.size(), 1);
        QCOMPARE(tabs->currentWidget(), original);
        QCOMPARE(tabs->count(), beforeRun);
        QVERIFY(original->editor->toPlainText().endsWith("SELECT 51;"));
        original->setSafetyReviewPending(true);
        Q_EMIT answer->anchorClicked(executeLinks.at(1));
        original->setSafetyReviewPending(false);
        QTRY_COMPARE(execution.size(), 2);
        QCOMPARE(tabs->count(), beforeRun + 1);
        auto *fresh = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(fresh && fresh != original);
        QCOMPARE(fresh->profileId, first.id);
        QCOMPARE(fresh->editor->toPlainText(), QString("SELECT 52;"));
    }

    void aiScopeMemoryOrganizesThenRequiresSavingAndMatchesExactScope() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "memory-profile";
        profile.name = "Memory fixture";
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "analytics";
        ProfileStore(workspace).save({profile});
        const QString original = "金额单位按万元呈现";
        const QString proposed = "月活使用有效账单口径";
        int automaticRequests = 0;
        QJsonObject automaticBody;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            const auto bytes = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes] {
                *bytes += socket->readAll();
                const auto start = bytes->indexOf("\r\n\r\n");
                if (start < 0)
                    return;
                static const QRegularExpression lengthHeader("Content-Length: (\\d+)",
                                                           QRegularExpression::CaseInsensitiveOption);
                const auto length = lengthHeader.match(QString::fromLatin1(bytes->left(start))).captured(1).toInt();
                if (length <= 0 || bytes->size() < start + 4 + length)
                    return;
                const auto request = QJsonDocument::fromJson(bytes->mid(start + 4, length)).object();
                const auto message = request.value("messages").toArray().last().toObject().value("content").toString();
                const auto input = QJsonDocument::fromJson(message.toUtf8()).object();
                if (input.contains("recentConversation")) {
                    ++automaticRequests;
                    automaticBody = input;
                }
                const auto answer = input.contains("recentConversation") ? proposed :
                    QStringLiteral("收到。") + input.value("scopeMemory").toString();
                const auto response = QJsonDocument(QJsonObject{{"choices", QJsonArray{
                    QJsonObject{{"message", QJsonObject{{"content", answer}}}}}}}).toJson(QJsonDocument::Compact);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
        });
        AiProfile model;
        model.id = "memory-model";
        model.name = "Memory fixture";
        model.model = "fixture";
        model.sendApiKey = false;
        model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
        saveAiProfiles(workspace, {{model}, model.id});

        AiQueryContext context;
        context.profileId = profile.id;
        context.profileName = profile.name;
        context.executionIdentity = "memory-fixture-connection";
        context.database = profile.database;
        context.driver = profile.driver;
        context.schema = "billing";
        QHash<QString, AiProfileSecrets> sessionSecrets;
        AiAssistant assistant(directory.path(), [&](bool) { return context; }, [&] { return QVector<ConnectionProfile>{profile}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
        assistant.resize(580, 720);
        assistant.show();
        auto *mode = assistant.findChild<QComboBox *>("aiMode");
        mode->setCurrentIndex(mode->findData("ask"));
        auto *memoryAction = assistant.findChild<QAction *>("aiEditScopeMemory");
        QVERIFY(memoryAction);
        const auto edit = [&](const std::function<void(QDialog &)> &update) {
            QTimer::singleShot(0, &assistant, [&] {
                auto *dialog = assistant.findChild<QDialog *>("aiScopeMemoryDialog");
                QVERIFY(dialog);
                const auto close = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
                update(*dialog);
            });
            memoryAction->trigger();
        };
        const auto preview = [&] {
            QString text;
            QTimer::singleShot(0, &assistant, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                const auto close = qScopeGuard([dialog] { dialog->reject(); });
                text = dialog->findChild<QPlainTextEdit *>()->toPlainText();
            });
            assistant.findChild<QPushButton *>("aiPreview")->click();
            return text;
        };
        edit([&](QDialog &dialog) {
            dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->setPlainText(original);
            dialog.findChild<QCheckBox *>("aiScopeMemoryAutomatic")->setChecked(true);
            dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
        });
        QVERIFY(preview().contains(original));
        auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
        auto *send = assistant.findChild<QPushButton *>("aiSend");
        for (int index = 0; index < 3; ++index) {
            question->setPlainText(QString("术语示例 %1").arg(index));
            send->click();
            QTRY_VERIFY(send->isVisible());
        }
        QTRY_COMPARE(automaticRequests, 1);
        QTRY_VERIFY(assistant.findChild<QLabel *>("aiStatus")->text().contains("已整理记忆建议"));
        QCOMPARE(automaticBody.value("recentConversation").toArray().size(), 3);
        QVERIFY(preview().contains(original));
        QVERIFY(!preview().contains(proposed));
        context.schema = "BILLING";
        QVERIFY(!preview().contains(original));
        context.schema = "billing";
        edit([&](QDialog &dialog) {
            auto *proposal = dialog.findChild<QPushButton *>("aiApplyScopeMemorySuggestion");
            QVERIFY(proposal->isVisible());
            proposal->click();
            QCOMPARE(dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->toPlainText(), proposed);
            dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
        });
        assistant.findChild<QPushButton *>("aiNewChat")->click();
        QVERIFY(preview().contains(proposed));
        context.schema = "BILLING";
        QVERIFY(!preview().contains(proposed));
        context.schema = "billing";
        context.database = "another";
        QVERIFY(!preview().contains(proposed));
        context.database = profile.database;
        context.executionIdentity = "different-connection";
        QVERIFY(!preview().contains(proposed));
        context.executionIdentity = "memory-fixture-connection";
        edit([&](QDialog &dialog) {
            dialog.findChild<QPlainTextEdit *>("aiScopeMemoryText")->clear();
            dialog.findChild<QPushButton *>("aiSaveScopeMemory")->click();
        });
        QVERIFY(!preview().contains(proposed));
    }

    void aiContextFollowsTabsAndPinsManualDatabase() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto workspace = localStorePath(dir.path());
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QPointer<QTcpSocket> socket;
        QByteArray request;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, &server, [&] { request += socket->readAll(); });
        });
        AiProfile model;
        model.id = "scope-model";
        model.name = "Context fixture";
        model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
        model.model = "fixture";
        model.sendApiKey = false;
        saveAiProfiles(workspace, {{model}, model.id});
        auto preferences = loadAiAssistantPreferences(workspace);
        preferences.sendCurrentSql = true;
        saveAiAssistantPreferences(workspace, preferences);

        ConnectionProfile connection;
        connection.id = "scope-connection";
        connection.name = "测试 PostgreSQL";
        connection.driver = DatabaseKind::PostgreSQL;
        connection.database = "default_catalog";
        auto activeDatabase = QString("default_catalog");
        auto makeContext = [&](const QString &id, const QString &database, const QString &schema) {
            AiQueryContext context;
            if (id == connection.id) {
                context.profileId = id;
                context.profileName = connection.name;
                context.identity = "test-scope";
                context.driver = connection.driver;
                context.database = database;
                context.schema = schema;
            }
            return context;
        };
        auto active = [&](bool includeSql) {
            auto context = makeContext(connection.id, activeDatabase, "active_schema");
            context.tabKind = "表数据";
            context.objectName = "fixture_current_table";
            context.objectKind = "table";
            context.hasCurrentSql = true;
            if (includeSql)
                context.currentSql = "SELECT 'current-editor-fixture'";
            return context;
        };
        QHash<QString, AiProfileSecrets> sessionSecrets;
        AiAssistant assistant(dir.path(), active, [&] { return QVector<ConnectionProfile>{connection}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
        assistant.resize(480, 700);
        assistant.setSystemObjectVisibility([] { return false; });
        assistant.setContextSources(makeContext, [](const auto &) {
            return QVector<CatalogNode>{{"database", "manual_catalog", "manual_catalog"},
                {"database", "template1", "template1"},
                {"schema", "manual_schema", "manual_catalog", "manual_schema"},
                {"schema", "pg_catalog", "manual_catalog", "pg_catalog"}};
        });
        assistant.show();
        auto *contextPicker = assistant.findChild<QComboBox *>("aiContextPicker");
        auto *databasePicker = assistant.findChild<QComboBox *>("aiContextDatabase");
        auto *schemaPicker = assistant.findChild<QComboBox *>("aiContextSchema");
        auto *templatePicker = assistant.findChild<QPushButton *>("aiTemplatePicker");
        auto *skillPicker = assistant.findChild<QPushButton *>("aiSkillPicker");
        auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
        auto *send = assistant.findChild<QPushButton *>("aiSend");
        QVERIFY(contextPicker && databasePicker && schemaPicker && templatePicker && skillPicker && question && send);
        QVERIFY(!assistant.findChild<QLabel *>("aiQueryContext"));
        QCOMPARE(question->frameShape(), QFrame::NoFrame);
        QVERIFY(schemaPicker->isVisible() && templatePicker->isVisible() && skillPicker->isVisible());
        const auto schemaImage = quesail::ui::objectIcon("schema").pixmap(16, 16).toImage();
        QCOMPARE(schemaPicker->itemIcon(schemaPicker->currentIndex()).pixmap(16, 16).toImage(), schemaImage);
        QCOMPARE(contextPicker->geometry().center().y(), schemaPicker->geometry().center().y());
        QCOMPARE(templatePicker->geometry().center().y(), skillPicker->geometry().center().y());
        QCOMPARE(schemaPicker->geometry().center().y(), skillPicker->geometry().center().y());
        QCOMPARE(contextPicker->currentText(), QString("跟随标签页"));
        QVERIFY(contextPicker->accessibleDescription().contains("fixture_current_table"));
        question->setPlainText("Inspect the active tab.");
        send->click();
        QTRY_VERIFY(request.contains("current-editor-fixture"));
        QVERIFY(request.contains("fixture_current_table"));
        QVERIFY(request.contains("default_catalog"));
        const QByteArray body = R"({"choices":[{"message":{"content":"Fixture reply."}}]})";
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
        QTRY_VERIFY(contextPicker->isEnabled());

        const auto selectOption = [](QComboBox *picker, const QString &query, const QString &id,
                                                const QString &capture = {}) {
            picker->showPopup();
            auto *popup = picker->findChild<QFrame *>("contextPickerPopup");
            QVERIFY(popup && popup->isVisible());
            auto *search = popup->findChild<QLineEdit *>("contextPickerSearch");
            QVERIFY(search);
            search->setText(query);
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_CONTEXT_CAPTURE"); !capture.isEmpty() && !path.isEmpty())
                QVERIFY(popup->grab().save(QDir(path).filePath(capture)));
            QTest::keyClick(search, Qt::Key_Return);
            QVERIFY(!popup->isVisible());
            QCOMPARE(picker->currentData().toString(), id);
        };
        selectOption(contextPicker, "PostgreSQL", connection.id, "ai-connection-menu.png");
        QCOMPARE(contextPicker->currentText(), connection.name);
        selectOption(databasePicker, "manual_cat", "manual_catalog", "ai-database-menu.png");
        QCOMPARE(databasePicker->findData("template1"), -1);
        selectOption(schemaPicker, "manual_schema", "manual_schema");
        schemaPicker->showPopup();
        QCOMPARE(schemaPicker->itemIcon(0).pixmap(16, 16).toImage(), schemaImage);
        QCOMPARE(schemaPicker->itemIcon(schemaPicker->findData("manual_schema")).pixmap(16, 16).toImage(), schemaImage);
        schemaPicker->hidePopup();
        QCOMPARE(schemaPicker->findData("pg_catalog"), -1);
        activeDatabase = "another_active_catalog";
        assistant.refreshContext();
        QCOMPARE(databasePicker->currentText(), QString("manual_catalog"));
        QCOMPARE(schemaPicker->currentText(), QString("manual_schema"));
        request.clear();
        question->setPlainText("Use the chosen database.");
        send->click();
        QTRY_VERIFY(request.contains("manual_schema"));
        QVERIFY(request.contains("manual_catalog"));
        QVERIFY(!request.contains("another_active_catalog"));
        QVERIFY(!request.contains("current-editor-fixture"));
        QVERIFY(!request.contains("fixture_current_table"));
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
        QTRY_VERIFY(contextPicker->isEnabled());
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_CONTEXT_CAPTURE"); !path.isEmpty())
            QVERIFY(assistant.grab().save(QDir(path).filePath("ai-compact-workspace.png")));
        QHash<QString, AiProfileSecrets> restoredSecrets;
        AiAssistant restored(dir.path(), active, [&] { return QVector<ConnectionProfile>{connection}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, restoredSecrets, [] {}, [] {}, nullptr);
        restored.setContextSources(makeContext, [](const auto &) { return QVector<CatalogNode>{}; });
        QCOMPARE(restored.findChild<QComboBox *>("aiContextDatabase")->currentText(), QString("manual_catalog"));
        QCOMPARE(restored.findChild<QComboBox *>("aiContextSchema")->currentText(), QString("manual_schema"));

        selectOption(contextPicker, "跟随", QString{});
        QCOMPARE(contextPicker->currentText(), QString("跟随标签页"));
        QCOMPARE(databasePicker->currentText(), QString("another_active_catalog"));
        const auto checkScope = [&](DatabaseKind driver, bool database, bool schema) {
            connection.driver = driver;
            assistant.refreshContext();
            QCOMPARE(databasePicker->isVisible(), database);
            QCOMPARE(schemaPicker->isVisible(), schema);
            QVERIFY(templatePicker->isVisible() && skillPicker->isVisible());
        };
        checkScope(DatabaseKind::MySQL, true, false);
        checkScope(DatabaseKind::OceanBase, true, false);
        checkScope(DatabaseKind::HighGo, true, true);
        checkScope(DatabaseKind::Oracle, false, true);
        checkScope(DatabaseKind::SQLite, false, false);
        checkScope(DatabaseKind::DuckDb, false, true);
        checkScope(DatabaseKind::MongoDb, true, false);
        checkScope(DatabaseKind::Kafka, false, false);
        checkScope(DatabaseKind::Etcd, false, false);
    }

    void aiComposerUsesCodexCliForWriteReview() {
#ifdef Q_OS_WIN
        QSKIP("The Codex CLI fixture uses a POSIX script.");
#endif
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile fixture(dir.filePath("codex-review-fixture"));
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        QVERIFY(fixture.write(R"SH(#!/bin/sh
cat >/dev/null
case "$*" in
  *"-a never"*"--sandbox read-only"*--read-only*--allow-review-request*'mcp_servers.quesail.tools.quesail_propose_sql.approval_mode="approve"'*) ;;
  *) exit 1 ;;
esac
printf '%s\n' '{"type":"item.completed","item":{"type":"agent_message","text":"CLI review fixture"}}'
)SH") > 0);
        QVERIFY(fixture.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        fixture.close();

        const auto workspace = localStorePath(dir.path());
        ConnectionProfile connection;
        connection.id = "cli-review-connection";
        connection.driver = DatabaseKind::SQLite;
        connection.database = dir.filePath("fixture.sqlite");
        ProfileStore(workspace).save({connection});
        QJsonObject policy;
        setAgentPermission(policy, connection, AgentPermission::ReadOnly);
        setAgentWriteReview(policy, connection, true);
        saveAgentPolicy(workspace, policy);
        AiProfile model;
        model.id = "cli-review-model";
        model.name = "Codex review fixture";
        model.provider = AiProviderKind::Codex;
        model.executable = fixture.fileName();
        saveAiProfiles(workspace, {{model}, model.id});

        AiQueryContext context;
        context.profileId = connection.id;
        context.driver = connection.driver;
        context.database = connection.database;
        context.schema = "main";
        QHash<QString, AiProfileSecrets> sessionSecrets;
        AiAssistant assistant(dir.path(), [&](bool) { return context; }, [&] { return QVector<ConnectionProfile>{connection}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, nullptr);
        assistant.show();
        auto *mode = assistant.findChild<QComboBox *>("aiMode");
        auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
        auto *sendButton = assistant.findChild<QPushButton *>("aiSend");
        QVERIFY(mode && question && sendButton);
        const auto review = mode->findData("agent/review");
        QVERIFY(review >= 0);
        mode->setCurrentIndex(review);
        question->setPlainText("Submit an update for review.");
        sendButton->click();
        QTRY_VERIFY(assistant.findChild<QTextBrowser *>("aiResponse"));
        QCOMPARE(assistant.findChild<QTextBrowser *>("aiResponse")->toPlainText().trimmed(), QString("CLI review fixture"));
    }

    void apiAgentExecutesOnlyTheStructuredSqlCall() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "api-harness-sqlite";
        profile.name = "Harness fixture";
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(directory.path());
        ProfileStore(workspace).save({profile});
        QJsonObject policy;
        setAgentPermission(policy, profile, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);

        const QString script = "CREATE TABLE main.harness_receipts (id INTEGER);\n"
                               "INSERT INTO main.harness_receipts VALUES (7);";
        const QString failingScript = "INSERT INTO main.harness_receipts VALUES (11);\n"
                                      "INSERT INTO main.harness_missing VALUES (12);";
        const QString malformedIndex = "CREATE INDEX harness_index (id);";
        const QString correctedIndex = "CREATE INDEX harness_index ON harness_receipts (id);";
        const QString firstProgress = "我会先准备测试表。";
        const QString secondProgress = "我会按当前模式修正对象名。";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QVector<QJsonObject> requests;
        std::function<void()> resumeSecondReply;
        const auto sqlCall = [](int step, const QString &sql) {
            const auto arguments = QJsonDocument(QJsonObject{{"sql", sql}}).toJson(QJsonDocument::Compact);
            const QJsonObject function{{"name", "quesail_execute_sql"}, {"arguments", QString::fromUtf8(arguments)}};
            const QJsonObject call{{"id", QString("write-%1").arg(step)}, {"type", "function"}, {"function", function}};
            return QJsonObject{{"tool_calls", QJsonArray{call}}};
        };
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            auto bytes = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes] {
                *bytes += socket->readAll();
                const auto start = bytes->indexOf("\r\n\r\n");
                if (start < 0)
                    return;
                static const QRegularExpression contentLength("Content-Length: (\\d+)",
                    QRegularExpression::CaseInsensitiveOption);
                const auto length = contentLength.match(QString::fromLatin1(bytes->left(start))).captured(1).toInt();
                if (length <= 0 || bytes->size() < start + 4 + length)
                    return;
                requests.push_back(QJsonDocument::fromJson(bytes->mid(start + 4, length)).object());
                const auto step = requests.size();
                QJsonObject reply;
                if (step == 1) {
                    reply = sqlCall(step, "INSERT INTO other.harness_receipts VALUES (8);");
                    reply.insert("content", firstProgress);
                } else if (step == 2) {
                    reply = sqlCall(step, script);
                    reply.insert("content", secondProgress);
                } else if (step == 3)
                    reply = sqlCall(step, "INSERT INTO main.harness_receipts VALUES (9);");
                else if (step == 5 || step == 6)
                    reply = sqlCall(step, failingScript);
                else if (step == 7)
                    reply = sqlCall(step, "INSERT INTO main.harness_receipts VALUES (11);");
                else if (step == 9)
                    reply = sqlCall(step, "DELETE FROM main.harness_receipts;");
                else if (step == 11)
                    reply = sqlCall(step, malformedIndex);
                else if (step == 13)
                    reply = sqlCall(step, correctedIndex);
                else
                    reply = {{"content", "已完成。\n\n```sql\nINSERT INTO main.harness_receipts VALUES (10);\n```"}};
                const QJsonObject usage{{"prompt_tokens", 51}, {"completion_tokens", 9}};
                QByteArray response;
                QByteArray contentType = "application/json";
                if (step == 1) {
                    const auto frame = [](const QJsonObject &event) {
                        return "data: " + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
                    };
                    const QJsonObject textDelta{{"content", firstProgress}, {"reasoning_content", "private-fixture"}};
                    auto call = reply.value("tool_calls").toArray().first().toObject();
                    call.insert("index", 0);
                    const QJsonObject toolDelta{{"tool_calls", QJsonArray{call}}};
                    const QJsonObject textChoice{{"delta", textDelta}};
                    const QJsonObject toolChoice{{"delta", toolDelta}, {"finish_reason", "tool_calls"}};
                    response = frame({{"choices", QJsonArray{textChoice}}}) + frame({{"choices", QJsonArray{toolChoice}}}) +
                        frame({{"usage", usage}}) + "data: [DONE]\n\n";
                    contentType = "text/event-stream";
                } else {
                    const QJsonObject choice{{"message", reply}};
                    response = QJsonDocument(QJsonObject{{"choices", QJsonArray{choice}}, {"usage", usage}})
                        .toJson(QJsonDocument::Compact);
                }
                const auto respond = [socket, contentType, response] {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + contentType + "\r\nConnection: close\r\nContent-Length: " +
                                  QByteArray::number(response.size()) + "\r\n\r\n" + response);
                    socket->disconnectFromHost();
                };
                if (step == 2)
                    resumeSecondReply = respond;
                else
                    respond();
            });
        });
        AiProfile model;
        model.id = "api-harness-fixture";
        model.name = "Harness fixture";
        model.model = "fixture";
        model.sendApiKey = false;
        model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
        saveAiProfiles(workspace, {{model}, model.id});

        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.resize(1200, 800);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(original);
        original->profileId = profile.id;
        original->database = profile.database;
        window.findChild<QAction *>("menuAiAssistant")->trigger();
        auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
        auto *mode = assistant->findChild<QComboBox *>("aiMode");
        auto *send = assistant->findChild<QPushButton *>("aiSend");
        mode->setCurrentIndex(mode->findData("agent/direct"));
        assistant->findChild<QPlainTextEdit *>("aiQuestion")->setPlainText("创建测试表并插入一行");
        send->click();
        QTRY_VERIFY(bool(resumeSecondReply));
        auto *liveProgress = assistant->findChild<QTextBrowser *>("aiAgentProgress");
        QVERIFY(liveProgress && liveProgress->isVisible());
        QCOMPARE(liveProgress->toPlainText(), firstProgress);
        resumeSecondReply();
        QTRY_VERIFY(send->isVisible() && requests.size() == 4);
        QVERIFY(QJsonDocument(requests.first().value("tools").toArray()).toJson().contains("quesail_execute_sql"));
        const auto receipt = [&requests](int step) {
            const auto message = requests.at(step).value("messages").toArray().last().toObject();
            return QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
        };
        QCOMPARE(receipt(1).value("error").toObject().value("code").toString(), QString("SQL_PREFLIGHT_REJECTED"));
        QCOMPARE(receipt(2).value("state").toString(), QString("executed"));
        QCOMPARE(receipt(2).value("attemptedStatements").toInt(), 2);
        QCOMPARE(receipt(2).value("executedStatements").toInt(), 2);
        QVERIFY(receipt(2).value("committed").toBool());
        QCOMPARE(receipt(2).value("affectedRows").toInt(), 1);
        QCOMPARE(receipt(3).value("error").toObject().value("code").toString(), QString("SQL_ALREADY_DISPATCHED"));
        auto *card = assistant->findChild<QFrame *>("aiSqlAction");
        QVERIFY(card);
        QCOMPARE(card->findChild<QPlainTextEdit *>("aiSqlText")->toPlainText(), script);
        QCOMPARE(card->property("sqlState").toString(), QString("executed"));
        const auto answer = assistant->findChild<QTextBrowser *>("aiResponse")->toPlainText();
        QVERIFY(answer.contains("已完成"));
        QVERIFY(!answer.contains(firstProgress));
        auto *progressToggle = assistant->findChild<QPushButton *>("aiAgentProgressToggle");
        auto *savedProgress = assistant->findChild<QTextBrowser *>("aiAgentProgress");
        QVERIFY(progressToggle && savedProgress && savedProgress->isHidden());
        progressToggle->click();
        QTRY_VERIFY(savedProgress->isVisible());
        const auto expectedProgress = firstProgress + "\n\n" + secondProgress;
        QCOMPARE(savedProgress->toPlainText(), expectedProgress);
        const auto history = QJsonDocument::fromJson(readWorkspaceSecret(workspace, "ai-history-v2")).array();
        QVERIFY(!history.isEmpty());
        QCOMPARE(history.last().toObject().value("agentProgress").toString(), expectedProgress);
        QHash<QString, AiProfileSecrets> restoredSecrets;
        AiAssistant restored(directory.path(), [](bool) { return AiQueryContext{}; },
                             [profile] { return QVector<ConnectionProfile>{profile}; }, {}, {}, {}, restoredSecrets,
                             {}, {}, nullptr);
        auto *restoredProgress = restored.findChild<QTextBrowser *>("aiAgentProgress");
        QVERIFY(restoredProgress);
        QCOMPARE(restoredProgress->toPlainText(), expectedProgress);
        QVERIFY(assistant->findChild<QPlainTextEdit *>("aiToolTrace")->toPlainText().contains("输入 204 · 输出 36"));
        auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
        tabs->setCurrentWidget(original);
        question->setPlainText("测试脚本中第二条 SQL 执行失败后的回滚");
        send->click();
        QTRY_VERIFY(send->isVisible() && requests.size() == 8);
        const auto failed = receipt(5);
        QCOMPARE(failed.value("state").toString(), QString("failed"));
        QCOMPARE(failed.value("failedStatement").toInt(), 2);
        QCOMPARE(failed.value("attemptedStatements").toInt(), 2);
        QVERIFY(failed.value("rolledBack").toBool());
        QVERIFY(!failed.value("executionUnknown").toBool());
        QVERIFY(failed.value("canRetry").toBool());
        QVERIFY(failed.value("detail").toString().contains("harness_missing"));
        QCOMPARE(receipt(6).value("error").toObject().value("code").toString(), QString("SQL_RETRY_REQUIRES_CORRECTION"));
        const auto corrected = receipt(7);
        QCOMPARE(corrected.value("state").toString(), QString("executed"));
        QVERIFY(corrected.value("committed").toBool());
        QVERIFY(!corrected.value("canRetry").toBool(true));

        QTimer confirmation;
        bool rejected = false;
        connect(&confirmation, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<quesail::ui::MessageDialog *>("confirmQuerySafety");
            if (dialog && dialog->isVisible()) {
                rejected = true;
                dialog->reject();
            }
        });
        tabs->setCurrentWidget(original);
        confirmation.start(10);
        question->setPlainText("清空测试表，验证查询安全确认");
        send->click();
        QTRY_VERIFY(send->isVisible() && requests.size() == 10);
        QVERIFY(rejected);
        QCOMPARE(receipt(9).value("state").toString(), QString("cancelled"));
        QVERIFY(!receipt(9).value("canRetry").toBool(true));
        const auto rows = connectDatabase(profile)->execute("SELECT id FROM harness_receipts ORDER BY id", {}, cancellation()).rows;
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.first().first().toInt(), 7);
        QCOMPARE(rows.last().first().toInt(), 11);

        tabs->setCurrentWidget(original);
        question->setPlainText("创建测试索引");
        send->click();
        QTRY_VERIFY(send->isVisible() && requests.size() == 12);
        const auto rejectedIndex = receipt(11).value("error").toObject();
        QCOMPARE(rejectedIndex.value("code").toString(), QString("SQL_PREFLIGHT_REJECTED"));
        const auto detail = rejectedIndex.value("message").toString();
        QVERIFY2(detail.contains("expected 'ON'"), qPrintable(detail));
        QVERIFY(detail.contains("附近 SQL"));

        tabs->setCurrentWidget(original);
        question->setPlainText("修正上次的错误并继续执行");
        send->click();
        QTRY_VERIFY(send->isVisible() && requests.size() == 14);
        const auto followUp = QJsonDocument(requests.at(12).value("messages").toArray()).toJson(QJsonDocument::Compact);
        QVERIFY(followUp.contains("expected 'ON'"));
        QVERIFY(followUp.contains(malformedIndex.toUtf8()));
        QVERIFY(!followUp.contains("harness_missing"));
        QCOMPARE(receipt(13).value("state").toString(), QString("executed"));
    }

    void aiExecutesSqlFromChatOnTheOriginalDatabase() {
#ifdef Q_OS_WIN
        QSKIP("The Codex CLI fixture uses a POSIX script.");
#endif
        using namespace quesail;
        QTemporaryDir directory, otherDirectory;
        QVERIFY(directory.isValid() && otherDirectory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile first, second;
        first.id = "ai-chat-sql-first";
        first.name = "审批测试 · SQLite";
        first.driver = DatabaseKind::SQLite;
        first.database = quesail::test::sqliteFixture(directory.path());
        second = first;
        second.id = "ai-chat-sql-second";
        second.name = "另一个连接";
        second.database = quesail::test::sqliteFixture(otherDirectory.path());
        ProfileStore(workspace).save({first, second});
        QJsonObject policy;
        setAgentPermission(policy, first, AgentPermission::FullAccess);
        setAgentPermission(policy, second, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);

        const QString reviewSql = "CREATE TABLE chat_reviewed (id INTEGER);";
        const QString directSql = "CREATE TABLE main.chat_direct (id INTEGER);\nINSERT INTO main.chat_direct VALUES (7);";
        const QString sampleSql = "CREATE TABLE main.chat_example (id INTEGER);";
        const QString extraSampleSql = "CREATE TABLE main.chat_extra_example (id INTEGER);";
        QVERIFY(!canExecuteAgentDirectSql(workspace, directSql, first, second.database, {}));
        const auto review = submitScopedAgentReview(workspace, {first.id, first.database, {}}, {{"sql", reviewSql}});
        QVERIFY2(bool(review), qPrintable(review.message));
        const auto packet = [](const QJsonObject &item) {
            return QJsonDocument(QJsonObject{{"type", "item.completed"}, {"item", item}}).toJson(QJsonDocument::Compact) + '\n';
        };
        QFile fixture(directory.filePath("codex-chat-sql-fixture"));
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        QByteArray script = "#!/bin/sh\ncat > \"$(dirname \"$0\")/last-prompt\"\ncase \"$*\" in\n";
        script += "*--allow-review-request*) cat <<'REVIEW'\n";
        script += packet({{"type", "mcp_tool_call"}, {"server", "quesail"}, {"tool", "quesail_propose_sql"},
            {"status", "completed"}, {"result", QJsonObject{{"content", QJsonArray{
                QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(review.json()).toJson(QJsonDocument::Compact))}}
            }}}}});
        script += packet({{"type", "agent_message"}, {"text", "请查看这次写入申请。"}});
        script += "REVIEW\n;;\n*)\n"
                  "dir=$(dirname \"$0\")\n"
                  "i=0; until test -f \"$dir/release-direct\"; do\n"
                  "  test \"$i\" -lt 150 || exit 1\n"
                  "  i=$((i + 1)); sleep 0.05\n"
                  "done\n"
                  "if grep -q recover_fixture_only \"$dir/last-prompt\"; then cat <<'RECOVER'\n";
        script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_direct VALUES (10);\n```\n"}});
        script += "RECOVER\nelif grep -q fail_batch_fixture_only \"$dir/last-prompt\"; then cat <<'FAIL_BATCH'\n";
        script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_direct VALUES (8);\n"
            "INSERT INTO main.chat_missing VALUES (5);\nINSERT INTO main.chat_direct VALUES (9);\n```\n"}});
        script += "FAIL_BATCH\nelif grep -q fail_single_fixture_only \"$dir/last-prompt\"; then cat <<'FAIL_SINGLE'\n";
        script += packet({{"type", "agent_message"}, {"text", "```sql\nINSERT INTO main.chat_missing VALUES (5);\n```\n"}});
        script += "FAIL_SINGLE\nelif grep -q risk_fixture_only \"$dir/last-prompt\"; then cat <<'RISK'\n";
        script += packet({{"type", "agent_message"}, {"text", "```sql\nDELETE FROM main.chat_direct;\n```\n"}});
        script += "RISK\nelif grep -q explain_fixture_only \"$dir/last-prompt\"; then cat <<'SAMPLE'\n";
        script += packet({{"type", "agent_message"}, {"text", "这是草稿。\n\n```sql\n" + sampleSql + "\n```\n\n第二段。\n\n```sql\n" + extraSampleSql + "\n```\n"}});
        script += "SAMPLE\nelse cat <<'DIRECT'\n";
        script += packet({{"type", "agent_message"}, {"text", "我会先检查当前数据库。"}});
        script += packet({{"type", "agent_message"}, {"text", "```sql\n" + directSql + "\n```\n"}});
        script += "DIRECT\nfi\n;;\nesac\n";
        QVERIFY(fixture.write(script) == script.size());
        QVERIFY(fixture.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        fixture.close();
        AiProfile model;
        model.id = "chat-sql-cli-fixture";
        model.name = "Codex CLI fixture";
        model.provider = AiProviderKind::Codex;
        model.executable = fixture.fileName();
        saveAiProfiles(workspace, {{model}, model.id});

        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.resize(1200, 800);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *original = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(original);
        original->profileId = first.id;
        original->database = first.database;
        window.findChild<QAction *>("menuAiAssistant")->trigger();
        auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
        QVERIFY(assistant && assistant->isVisible());
        auto *mode = assistant->findChild<QComboBox *>("aiMode");
        auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
        auto *send = assistant->findChild<QPushButton *>("aiSend");
        const auto statusImage = [](const QFrame *card) {
            const auto *icon = card->findChild<QLabel *>("aiSqlStateIcon");
            return icon ? icon->property("pixmap").value<QPixmap>().toImage() : QImage{};
        };
        const auto tableExists = [](const ConnectionProfile &profile, const QString &table) {
            return connectDatabase(profile)->execute(
                "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = '" + table + "'", {}, cancellation()).rows.size() == 1;
        };

        QApplication::setActiveWindow(&window);
        question->setFocus();
        QTRY_VERIFY(question->hasFocus());
        QTest::keyClicks(question, "@customers");
        QListView *objects = nullptr;
        for (auto *widget : QApplication::allWidgets())
            if (widget->objectName() == "aiObjectSuggestions" && qobject_cast<QListView *>(widget))
                objects = qobject_cast<QListView *>(widget);
        QVERIFY(objects);
        QTRY_VERIFY(objects->isVisible() && objects->currentIndex().data().toString().endsWith("customers"));
        QTest::keyClick(question, Qt::Key_Return);
        QVERIFY(question->toPlainText().contains("customers "));
        assistant->findChild<QCheckBox *>("aiIncludeSchema")->setChecked(false);

        QVERIFY(mode->findData("agent/review") >= 0);
        mode->setCurrentIndex(mode->findData("agent/review"));
        question->setPlainText("提交建表审批");
        send->click();
        QTRY_VERIFY(send->isVisible() && assistant->findChild<QFrame *>("aiSqlAction"));
        auto *reviewCard = assistant->findChild<QFrame *>("aiSqlAction");
        QVERIFY(!reviewCard->property("direct").toBool());
        const auto *reviewScript = reviewCard->findChild<QPlainTextEdit *>("aiSqlText");
        QCOMPARE(reviewScript->frameShape(), QFrame::NoFrame);
        QCOMPARE(reviewScript->toPlainText(), reviewSql);
        QTRY_VERIFY(!reviewScript->document()->firstBlock().layout()->formats().isEmpty());
        QCOMPARE(reviewCard->findChild<QLabel *>("aiSqlState")->text(), QString("待审核"));
        const auto pendingIcon = statusImage(reviewCard);
        QVERIFY(!pendingIcon.isNull());
        auto *copyReview = reviewCard->findChild<QPushButton *>("aiSqlCopy");
        QVERIFY(copyReview);
        copyReview->click();
        QCOMPARE(QApplication::clipboard()->text(), reviewSql);
        QCOMPARE(copyReview->text(), QString("已复制"));
        QVERIFY(!tableExists(first, "chat_reviewed"));
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
            QVERIFY(assistant->grab().save(QDir(path).filePath("ai-inline-review.png")));
        reviewCard->findChild<QPushButton *>("aiSqlConfirm")->click();
        QTRY_COMPARE(reviewCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
        const auto executedIcon = statusImage(reviewCard);
        QVERIFY(!executedIcon.isNull() && executedIcon != pendingIcon);
        QVERIFY(copyReview->isEnabled());
        QCOMPARE(agentReviews(workspace).first().toObject().value("state").toString(), QString("executed"));
        QVERIFY(tableExists(first, "chat_reviewed"));

        const auto gatePath = directory.filePath("release-direct");
        const auto releaseReply = [&gatePath] {
            QFile gate(gatePath);
            return gate.open(QIODevice::WriteOnly);
        };
        tabs->setCurrentWidget(original);
        QVERIFY(mode->findData("agent/direct") >= 0);
        mode->setCurrentIndex(mode->findData("agent/direct"));
        // Object tabs supply SQLite's explicit main schema; query editors use the implicit default.
        original->schema = "main";
        question->setPlainText("直接执行建表并插入一行");
        send->click();
        QTRY_VERIFY(!send->isVisible());
        window.findChild<QToolButton *>("newQuery")->click();
        auto *otherTab = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(otherTab && otherTab != original);
        otherTab->profileId = second.id;
        otherTab->database = second.database;
        QVERIFY(!tableExists(first, "chat_direct"));
        QVERIFY(releaseReply());
        QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 2);
        auto *directCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
        QVERIFY(directCard->property("direct").toBool());
        QVERIFY(!directCard->findChild<QPushButton *>("aiSqlConfirm"));
        auto *directScript = directCard->findChild<QPlainTextEdit *>("aiSqlText");
        QCOMPARE(directScript->toPlainText(), directSql);
        QVERIFY(directScript->isReadOnly());
        QTRY_COMPARE(directCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
            QVERIFY(directCard->grab().save(QDir(path).filePath("ai-direct-card.png")));
        auto *resizeHandle = directCard->findChild<QWidget *>("aiSqlResizeHandle");
        QVERIFY(resizeHandle);
        QTRY_VERIFY(resizeHandle->isVisible());
        QCOMPARE(resizeHandle->cursor().shape(), Qt::SizeVerCursor);
        const auto height = directScript->height();
        const auto handlePoint = resizeHandle->rect().center();
        const QPoint delta(0, 38);
        const auto globalPoint = resizeHandle->mapToGlobal(handlePoint);
        QTest::mousePress(resizeHandle, Qt::LeftButton, Qt::NoModifier, handlePoint);
        QMouseEvent drag(QEvent::MouseMove, handlePoint + delta, globalPoint + delta,
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(resizeHandle, &drag);
        QTest::mouseRelease(resizeHandle, Qt::LeftButton, Qt::NoModifier, handlePoint);
        QTRY_COMPARE(directScript->height(), height + delta.y());
        QTest::keyClick(resizeHandle, Qt::Key_Up);
        QCOMPARE(directScript->height(), height + delta.y() - directScript->fontMetrics().lineSpacing());
        QTRY_VERIFY(!directScript->document()->lastBlock().layout()->formats().isEmpty());
        QTRY_COMPARE(directCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
        QCOMPARE(statusImage(directCard), executedIcon);
        auto selection = directScript->textCursor();
        selection.select(QTextCursor::WordUnderCursor);
        directScript->setTextCursor(selection);
        QVERIFY(selection.hasSelection());
        directCard->findChild<QPushButton *>("aiSqlCopy")->click();
        QCOMPARE(QApplication::clipboard()->text(), directSql);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
            QVERIFY(assistant->grab().save(QDir(path).filePath("ai-inline-direct.png")));
        QCOMPARE(agentReviews(workspace).size(), 1);
        const auto verified = connectDatabase(first)->execute("SELECT id FROM chat_direct", {}, cancellation());
        QCOMPARE(verified.rows.size(), 1);
        QCOMPARE(verified.rows.first().first().toInt(), 7);
        QVERIFY(!tableExists(second, "chat_direct"));

        QVERIFY(QFile::remove(gatePath));
        tabs->setCurrentWidget(original);
        original->schema = "main";
        question->setPlainText("再次准备脚本");
        send->click();
        QTRY_VERIFY(!send->isVisible());
        setAgentPermission(policy, first, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);
        QVERIFY(releaseReply());
        QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 3);
        auto *revokedCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
        QFile prompt(directory.filePath("last-prompt"));
        QVERIFY(prompt.open(QIODevice::ReadOnly));
        const auto replay = prompt.readAll();
        QVERIFY(replay.contains(R"({"action":"write_review","state":"executed"})"));
        QVERIFY(replay.contains(R"({"action":"direct_execution","state":"executed"})"));
        auto *errorState = revokedCard->findChild<QLabel *>("aiSqlState");
        auto *errorIcon = revokedCard->findChild<QLabel *>("aiSqlStateIcon");
        auto *copyError = revokedCard->findChild<QPushButton *>("aiSqlCopyError");
        QVERIFY(errorState && errorIcon && copyError);
        QTRY_VERIFY(errorState->text().contains("缺少「数据读写」") && copyError->isVisible());
        QVERIFY(errorState->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
        QVERIFY(errorState->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard));
        QVERIFY(errorState->alignment().testFlag(Qt::AlignTop));
        QCOMPARE(errorIcon->geometry().top(), errorState->geometry().top());
        errorState->setSelection(0, errorState->text().size());
        QCOMPARE(errorState->selectedText(), errorState->text());
        copyError->click();
        QCOMPARE(QApplication::clipboard()->text(), errorState->text());
        auto *openDraft = revokedCard->findChild<QPushButton *>("aiOpenDraft");
        QVERIFY(openDraft && openDraft->isVisible() && openDraft->isEnabled());
        const auto oldTabCount = tabs->count();
        openDraft->click();
        QTRY_COMPARE(tabs->count(), oldTabCount + 1);
        auto *draft = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(draft);
        QCOMPARE(draft->editor->toPlainText(), directSql);
        QCOMPARE(draft->profileId, first.id);
        QCOMPARE(draft->database, first.database);
        QVERIFY(!draft->executing);
        tabs->setCurrentWidget(original);
        if (const auto path = qEnvironmentVariable("QUESAIL_AI_INLINE_CAPTURE"); !path.isEmpty())
            QVERIFY(revokedCard->grab().save(QDir(path).filePath("ai-inline-error.png")));
        QCOMPARE(agentReviews(workspace).size(), 1);

        setAgentPermission(policy, first, AgentPermission::FullAccess);
        saveAgentPolicy(workspace, policy);
        question->setPlainText("只解释，不执行 explain_fixture_only");
        send->click();
        QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 4);
        auto *example = assistant->findChildren<QFrame *>("aiSqlAction").last();
        QTRY_VERIFY(example->findChild<QLabel *>("aiSqlState")->text().startsWith("未执行"));
        QCOMPARE(example->findChild<QLabel *>("aiSqlTitle")->text(), QString("SQL 草稿"));
        QCOMPARE(example->findChild<QPlainTextEdit *>("aiSqlText")->toPlainText(), sampleSql + "\n\n" + extraSampleSql);
        auto *openExample = example->findChild<QPushButton *>("aiOpenDraft");
        QVERIFY(openExample);
        QTRY_VERIFY(openExample->isVisible() && openExample->isEnabled());
        openExample->click();
        auto *exampleTab = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(exampleTab && exampleTab != original);
        QCOMPARE(exampleTab->editor->toPlainText(), sampleSql + "\n\n" + extraSampleSql);
        QCOMPARE(exampleTab->profileId, first.id);
        QVERIFY(!tableExists(first, "chat_example"));
        QVERIFY(!tableExists(first, "chat_extra_example"));
        tabs->setCurrentWidget(original);

        QTimer confirmation;
        bool askedToConfirm = false;
        connect(&confirmation, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<quesail::ui::MessageDialog *>("confirmQuerySafety");
            if (dialog && dialog->isVisible()) {
                askedToConfirm = true;
                dialog->reject();
            }
        });
        confirmation.start(10);
        question->setPlainText("清空表 risk_fixture_only");
        send->click();
        QTRY_VERIFY(askedToConfirm);
        confirmation.stop();
        QTRY_VERIFY(send->isVisible() && assistant->findChildren<QFrame *>("aiSqlAction").size() == 5);
        auto *highRisk = assistant->findChildren<QFrame *>("aiSqlAction").last();
        QTRY_COMPARE(highRisk->findChild<QLabel *>("aiSqlState")->text(), QString("已取消"));
        QCOMPARE(connectDatabase(first)->execute("SELECT id FROM chat_direct", {}, cancellation()).rows.size(), 1);

        const auto rejected = submitScopedAgentReview(workspace, {second.id, second.database, {}},
                                                       {{"sql", "CREATE TABLE chat_rejected (id INTEGER);"}});
        QVERIFY2(bool(rejected), qPrintable(rejected.message));
        auto *tools = assistant->findChild<QPushButton *>("aiSessionTools");
        QVERIFY(tools);
        auto *toolMenu = tools->findChild<QMenu *>();
        QVERIFY(toolMenu);
        const auto actions = toolMenu->actions();
        const auto showPending = std::find_if(actions.cbegin(), actions.cend(), [](const auto *action) {
            return action->text() == "在对话中查看待审核 SQL";
        });
        QVERIFY(showPending != actions.cend());
        (*showPending)->trigger();
        const auto cards = assistant->findChildren<QFrame *>("aiSqlAction");
        QCOMPARE(cards.size(), 6);
        auto *rejectedCard = cards.last();
        QCOMPARE(statusImage(rejectedCard), pendingIcon);
        rejectedCard->findChild<QPushButton *>("aiSqlReject")->click();
        QTRY_COMPARE(rejectedCard->findChild<QLabel *>("aiSqlState")->text(), QString("已拒绝"));
        const auto rejectedIcon = statusImage(rejectedCard);
        QVERIFY(!rejectedIcon.isNull() && rejectedIcon != pendingIcon && rejectedIcon != executedIcon);
        QVERIFY(!tableExists(second, "chat_rejected"));

        auto *queryService = window.findChild<QueryService *>();
        auto *queryController = window.findChild<QuerySessionController *>();
        QVERIFY(queryService && queryController);
        QSignalSpy executions(queryService, &QueryService::completed);
        QSignalSpy popupErrors(queryController, &QuerySessionController::errorOccurred);
        const auto readIds = [&first] {
            return connectDatabase(first)->execute("SELECT id FROM chat_direct ORDER BY id", {}, cancellation());
        };

        question->setPlainText("执行故意失败的单条语句 fail_single_fixture_only");
        send->click();
        QTRY_COMPARE(executions.size(), 1);
        const auto singleFailure = executions.at(0).first().value<QueryOutcome>();
        QCOMPARE(singleFailure.failedStatement, 0);
        QCOMPARE(singleFailure.attemptedStatements, 1);
        QVERIFY(singleFailure.result.error.contains("no such table"));
        auto *singleCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
        const auto *singleError = singleCard->findChild<QLabel *>("aiSqlState");
        QTRY_VERIFY(singleError->text().startsWith("执行失败 · 第 1 条 SQL"));
        QVERIFY(singleError->text().contains(singleFailure.result.error));
        singleCard->findChild<QPushButton *>("aiSqlCopyError")->click();
        QCOMPARE(QApplication::clipboard()->text(), singleError->text());
        auto *failedTab = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(failedTab);
        QVERIFY(failedTab->messages->toPlainText().contains("第 1 条语句失败"));
        QVERIFY(failedTab->messages->toPlainText().contains("chat_missing"));
        QCOMPARE(readIds().rows.size(), 1);

        question->setPlainText("执行第二条会失败的脚本 fail_batch_fixture_only");
        send->click();
        QTRY_COMPARE(executions.size(), 2);
        const auto batchFailure = executions.at(1).first().value<QueryOutcome>();
        QCOMPARE(batchFailure.failedStatement, 1);
        QCOMPARE(batchFailure.attemptedStatements, 2);
        QCOMPARE(batchFailure.transactionState, TransactionState::Idle);
        auto *batchCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
        const auto *batchError = batchCard->findChild<QLabel *>("aiSqlState");
        QTRY_VERIFY(batchError->text().startsWith("执行失败 · 第 2 条 SQL"));
        QVERIFY(batchError->text().contains(batchFailure.result.error));
        auto *batchTab = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(batchTab && batchTab->autoCommit->isChecked());
        QVERIFY(batchTab->messages->toPlainText().contains("第 2 条语句失败"));
        const auto afterBatch = readIds();
        QVERIFY2(afterBatch.error.isEmpty(), qPrintable(afterBatch.error));
        QCOMPARE(afterBatch.rows.size(), 2);
        QCOMPARE(afterBatch.rows.at(0).at(0).toInt(), 7);
        QCOMPARE(afterBatch.rows.at(1).at(0).toInt(), 8);

        question->setPlainText("在本会话继续执行新语句 recover_fixture_only");
        send->click();
        QTRY_COMPARE(executions.size(), 3);
        const auto finished = executions.at(2).first().value<QueryOutcome>();
        QVERIFY2(finished.result.error.isEmpty(), qPrintable(finished.result.error));
        auto *recoveryCard = assistant->findChildren<QFrame *>("aiSqlAction").last();
        QTRY_COMPARE(recoveryCard->findChild<QLabel *>("aiSqlState")->text(), QString("已执行"));
        const auto afterRecovery = readIds();
        QCOMPARE(afterRecovery.rows.size(), 3);
        QCOMPARE(afterRecovery.rows.at(2).at(0).toInt(), 10);
        QFile recoveryPrompt(directory.filePath("last-prompt"));
        QVERIFY(recoveryPrompt.open(QIODevice::ReadOnly));
        QVERIFY(recoveryPrompt.readAll().contains(R"({"action":"direct_execution","state":"failed"})"));
        QCOMPARE(popupErrors.size(), 0);
        QCOMPARE(agentReviews(workspace).size(), 2);
    }

    void aiTranscriptFoldsLongSqlAndUsesSavedDensity() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        auto preferences = loadAiAssistantPreferences(workspace);
        QCOMPARE(preferences.density, AiChatDensity::Compact);
        QStringList lines;
        for (int i = 1; i <= 15; ++i)
            lines.append(QString("SELECT %1;").arg(i));
        const auto sql = lines.join('\n');
        const auto fenced = QString("```sql\n%1\n```").arg(sql);
        writeWorkspaceSecret(workspace, "ai-history-v2", QJsonDocument(QJsonArray{
            QJsonObject{{"session", "density-fixture"}, {"question", "Example"},
                        {"answer", "Read the results below.\n\n" + fenced}},
            QJsonObject{{"session", "density-fixture"}, {"question", "Direct SQL"},
                        {"answer", fenced}, {"directId", "fixture"}, {"directState", "executed"}}
        }).toJson());

        QHash<QString, AiProfileSecrets> secrets;
        AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
            [] { return QVector<ConnectionProfile>{}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
        assistant.resize(650, 720);
        assistant.show();
        auto *response = assistant.findChild<QTextBrowser *>("aiResponse");
        QVERIFY(response);
        const auto link = [response](const QString &suffix) {
            for (auto block = response->document()->begin(); block.isValid(); block = block.next())
                for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
                    const auto href = fragment.fragment().charFormat().anchorHref();
                    if (href.endsWith(suffix)) return QUrl(href);
                }
            return QUrl{};
        };
        const auto previousClipboard = QApplication::clipboard()->text();
        const auto restoreClipboard = qScopeGuard([&] { QApplication::clipboard()->setText(previousClipboard); });
        QVERIFY(response->toPlainText().contains("SELECT 1;"));
        QVERIFY(!response->toPlainText().contains("SELECT 15;"));
        QVERIFY(!link("/fold").isEmpty());
        emit response->anchorClicked(link("/copy"));
        QCOMPARE(QApplication::clipboard()->text(), sql);
        emit response->anchorClicked(link("/fold"));
        QVERIFY(response->toPlainText().contains("SELECT 15;"));
        QVERIFY(response->toPlainText().contains("折叠 SQL"));

        qreal previousHeight = 0;
        for (const auto density : {AiChatDensity::Dense, AiChatDensity::Compact,
                                   AiChatDensity::Medium, AiChatDensity::Relaxed}) {
            preferences.density = density;
            saveAiAssistantPreferences(workspace, preferences);
            QCOMPARE(loadAiAssistantPreferences(workspace).density, density);
            assistant.reloadModelSettings();
            const auto height = response->document()->begin().blockFormat().lineHeight();
            QVERIFY(height > previousHeight);
            previousHeight = height;
        }
        QVERIFY(response->toPlainText().contains("SELECT 15;"));
        emit response->anchorClicked(link("/fold"));
        QVERIFY(!response->toPlainText().contains("SELECT 15;"));

        auto *card = assistant.findChild<QFrame *>("aiSqlAction");
        QVERIFY(card);
        auto *preview = card->findChild<QPlainTextEdit *>("aiSqlText");
        auto *fold = card->findChild<QPushButton *>("aiSqlFold");
        QVERIFY(preview && fold);
        QVERIFY(!preview->toPlainText().contains("SELECT 15;"));
        card->findChild<QPushButton *>("aiSqlCopy")->click();
        QCOMPARE(QApplication::clipboard()->text(), sql);
        fold->click();
        QCOMPARE(preview->toPlainText(), sql);
        fold->click();
        QVERIFY(!preview->toPlainText().contains("SELECT 15;"));

        auto *schema = assistant.findChild<QCheckBox *>("aiIncludeSchema");
        auto *summary = assistant.findChild<QLabel *>("aiAttachmentSummary");
        QVERIFY(schema && summary);
        schema->setChecked(false);
        schema->setChecked(true);
        QVERIFY(!summary->text().contains("表结构"));
    }

    void aiTranscriptCopiesOneSelectionAcrossTurns() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto turn = [](const QString &question, const QString &answer) {
            return QJsonObject{{"session", "copy-fixture"}, {"question", question}, {"answer", answer}};
        };
        writeWorkspaceSecret(localStorePath(directory.path()), "ai-history-v2", QJsonDocument(QJsonArray{
            turn("First question", "First **reply**"),
            turn("Second question", "Second reply")
        }).toJson());

        QHash<QString, AiProfileSecrets> secrets;
        AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
            [] { return QVector<ConnectionProfile>{}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
        assistant.resize(640, 750);
        assistant.show();
        const auto questions = assistant.findChildren<QTextBrowser *>("aiAsked");
        const auto replies = assistant.findChildren<QTextBrowser *>("aiResponse");
        QCOMPARE(questions.size(), 2);
        QCOMPARE(replies.size(), 2);
        auto *transcript = assistant.findChild<QScrollArea *>("aiTranscript");
        QTRY_VERIFY(questions.front()->isVisible() && replies.back()->isVisible());
        QTRY_COMPARE(transcript->verticalScrollBar()->maximum(), 0);

        const auto precedingClipboard = QApplication::clipboard()->text();
        const auto restoreClipboard = qScopeGuard([&] { QApplication::clipboard()->setText(precedingClipboard); });
        const auto copyAcross = [&](QTextBrowser *from, QTextCursor start, QTextBrowser *to, QTextCursor end) {
            auto *surface = from->viewport();
            const auto press = from->cursorRect(start).center();
            const auto target = to->viewport()->mapToGlobal(to->cursorRect(end).center());
            const auto local = surface->mapFromGlobal(target);
            QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, press);
            QMouseEvent move(QEvent::MouseMove, local, target, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(surface, &move);
            QMouseEvent release(QEvent::MouseButtonRelease, local, target, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(surface, &release);
            QTest::keySequence(from, QKeySequence::Copy);
            return QApplication::clipboard()->text();
        };
        QTextCursor first(questions.front()->document()), last(replies.back()->document());
        last.movePosition(QTextCursor::End);
        const QString expected = "First question\n\nFirst reply\n\nSecond question\n\nSecond reply";
        QCOMPARE(copyAcross(questions.front(), first, replies.back(), last), expected);
        QCOMPARE(copyAcross(replies.back(), last, questions.front(), first), expected);
        QCOMPARE(questions.front()->extraSelections().size(), 1);
        QCOMPARE(replies.back()->extraSelections().size(), 1);
        QTest::mouseClick(replies.front()->viewport(), Qt::LeftButton, Qt::NoModifier,
                          replies.front()->cursorRect().center());
        QVERIFY(questions.front()->extraSelections().isEmpty());
        QVERIFY(replies.back()->extraSelections().isEmpty());

        assistant.findChild<QSplitter *>("aiComposerSplit")->setSizes({82, 650});
        auto *scroll = transcript->verticalScrollBar();
        QTRY_VERIFY(scroll->maximum() > 0);
        scroll->setValue(0);
        auto *surface = questions.front()->viewport();
        const auto edge = transcript->viewport()->mapToGlobal(QPoint(12, transcript->viewport()->height() - 3));
        QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, questions.front()->cursorRect(first).center());
        QMouseEvent drag(QEvent::MouseMove, surface->mapFromGlobal(edge), edge,
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &drag);
        QTRY_COMPARE(scroll->value(), scroll->maximum());
        QMouseEvent drop(QEvent::MouseButtonRelease, surface->mapFromGlobal(edge), edge,
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(surface, &drop);
        QTest::keySequence(questions.front(), QKeySequence::Copy);
        QCOMPARE(QApplication::clipboard()->text(), expected);
    }

    void aiComposerHidesPlaceholderDuringImeComposition() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QHash<QString, AiProfileSecrets> secrets;
        AiAssistant assistant(directory.path(), [](bool) { return AiQueryContext{}; },
            [] { return QVector<ConnectionProfile>{}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
        assistant.show();
        auto *question = assistant.findChild<QPlainTextEdit *>("aiQuestion");
        QVERIFY(question);
        question->setFocus();
        const auto hint = question->placeholderText();
        QVERIFY(!hint.isEmpty());

        QInputMethodEvent preedit(QStringLiteral("te"), {});
        QApplication::sendEvent(question, &preedit);
        QVERIFY(question->document()->isEmpty());
        QCOMPARE(question->textCursor().block().layout()->preeditAreaText(), QStringLiteral("te"));
        QVERIFY(question->placeholderText().isEmpty());

        QInputMethodEvent cancel;
        QApplication::sendEvent(question, &cancel);
        QVERIFY(question->toPlainText().isEmpty());
        QCOMPARE(question->placeholderText(), hint);

        QInputMethodEvent next(QStringLiteral("wen"), {});
        QApplication::sendEvent(question, &next);
        QVERIFY(question->placeholderText().isEmpty());
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("问"));
        QApplication::sendEvent(question, &commit);
        QCOMPARE(question->toPlainText(), QStringLiteral("问"));
        QCOMPARE(question->placeholderText(), hint);
        question->clear();
        QCOMPARE(question->placeholderText(), hint);
    }

    void aiComposerUsesScopedMentionsAndSavedPreferences() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto workspace = localStorePath(dir.path());
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray received;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto *request = server.nextPendingConnection();
            connect(request, &QTcpSocket::readyRead, &server, [&, request] { received += request->readAll(); });
        });
        AiProfile model;
        model.id = "loopback-ai";
        model.name = "AI fixture";
        model.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
        model.model = "fixture";
        model.sendApiKey = false;
        saveAiProfiles(workspace, {{model}, model.id});
        AiAssistantPreferences prefs;
        prefs.sendResultPreview = true;
        prefs.globalPrompt = "fixture-global-instructions";
        prefs.templates = {{"Review SQL", "fixture-template-instructions"}};
        const auto skillRoot = dir.filePath("test-skills");
        QVERIFY(QDir().mkpath(QDir(skillRoot).filePath("compact-test-skill")));
        QFile skill(QDir(skillRoot).filePath("compact-test-skill/SKILL.md"));
        QVERIFY(skill.open(QIODevice::WriteOnly));
        QVERIFY(skill.write("---\nname: compact-test-skill\ndescription: Composer fixture\n---\nfixture-selected-skill\n") > 0);
        skill.close();
        prefs.useCustomSkillDirectory = true;
        prefs.skillDirectory = skillRoot;
        saveAiAssistantPreferences(workspace, prefs);

        auto metadata = std::make_shared<MetadataSnapshot>();
        metadata->verified = true;
        metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = "table";
        table.schema = "public";
        table.name = "customers";
        table.columns.append(MetadataColumn{"customer_id", "integer"});
        auto other = table;
        other.schema = "restricted";
        other.name = "customers_private";
        metadata->objects = {table, other};
        AiQueryContext context;
        context.profileId = "fixture";
        context.profileName = "Demo";
        context.identity = "fixture-identity";
        context.database = "demo";
        context.schema = "public";
        context.result = {{"rows", QJsonArray{QJsonArray{"fixture-preview"}}}};
        QHash<QString, AiProfileSecrets> sessionSecrets;
        QMainWindow host;
        host.resize(540, 690);
        auto *assistant = new AiAssistant(dir.path(), [&](bool) { return context; }, [] { return QVector<ConnectionProfile>{}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, sessionSecrets, [] {}, [] {}, &host);
        host.setCentralWidget(assistant);
        host.show();
        host.activateWindow();
        auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
        auto *modelPicker = assistant->findChild<QComboBox *>("aiActiveModel");
        QVERIFY(question && modelPicker);
        const auto manual = modelPicker->findText("手动输入模型 ID");
        QVERIFY(manual >= 0);
        QTimer::singleShot(0, assistant, [assistant] {
            auto *editor = assistant->findChild<QDialog *>("aiChatTextDialog");
            QVERIFY(editor);
            editor->findChild<QLineEdit *>("aiChatTextValue")->setText("fixture-temporary-model");
            editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        QVERIFY(QMetaObject::invokeMethod(modelPicker, "activated", Qt::DirectConnection, Q_ARG(int, manual)));
        QCOMPARE(modelPicker->currentText(), QString("fixture-temporary-model"));
        QCOMPARE(loadAiProfiles(workspace).entries.front().model, QString("fixture"));
        QApplication::setActiveWindow(&host);
        question->setFocus();
        QTRY_VERIFY(question->hasFocus());
        question->insertPlainText("查看");
        QTest::keyClicks(question, "@cus");
        QListView *suggestions = nullptr;
        for (auto *widget : QApplication::allWidgets())
            if (widget->objectName() == "aiObjectSuggestions")
                suggestions = qobject_cast<QListView *>(widget);
        QVERIFY(suggestions);
        QVERIFY(!suggestions->isVisible());
        metadata->refreshedMs -= MetadataSnapshot::ttlMs;
        context.metadata = metadata;
        QTRY_VERIFY(suggestions->isVisible());
        QCOMPARE(suggestions->model()->rowCount(), 1);
        QCOMPARE(suggestions->model()->index(0, 0).data().toString(), QString("public.customers"));
        QTest::keyClick(question, Qt::Key_Return);
        QCOMPARE(question->toPlainText(), QString("查看@public.customers "));
        QVERIFY(assistant->findChild<QCheckBox *>("aiIncludeSchema")->isChecked());

        auto *templatePicker = assistant->findChild<QPushButton *>("aiTemplatePicker");
        auto *skillPicker = assistant->findChild<QPushButton *>("aiSkillPicker");
        auto *templates = assistant->findChild<QMenu *>("aiUsePromptTemplates");
        QVERIFY(templatePicker && skillPicker && templates);
        templatePicker->click();
        QVERIFY(templates->isVisible());
        QVERIFY(!templates->actions().isEmpty());
        templates->actions().front()->trigger();
        templates->hide();
        QVERIFY(templatePicker->property("active").toBool());
        QTimer::singleShot(0, assistant, [assistant] {
            auto *dialog = assistant->findChild<QDialog *>("aiSkillDialog");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([dialog] { if (dialog->isVisible()) dialog->reject(); });
            auto *choices = dialog->findChild<QComboBox *>();
            const auto index = choices->findText("compact-test-skill", Qt::MatchStartsWith);
            QVERIFY(index >= 0);
            choices->setCurrentIndex(index);
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        skillPicker->click();
        QVERIFY(skillPicker->property("active").toBool());
        assistant->findChild<QPushButton *>("aiSend")->click();
        QTRY_VERIFY(received.contains("fixture-template-instructions"));
        QVERIFY(received.contains("fixture-selected-skill"));
        QVERIFY(received.contains("fixture-global-instructions"));
        QVERIFY(received.contains("fixture-temporary-model"));
        QVERIFY(received.contains("fixture-preview"));
        QVERIFY(received.contains("customer_id"));
        QVERIFY(received.contains("cached"));
        QVERIFY(!received.contains("customers_private"));
        assistant->findChild<QPushButton *>("aiStop")->click();
    }

    void aiComposerDiscoversAndSwitchesProviderModels() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QList<QByteArray> requests;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, request = QByteArray{}]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n")) return;
                requests.append(request);
                const QByteArray body = R"({"data":[{"id":"fixture-flash"},{"id":"fixture-pro"}]})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        AiProfile apiProfile;
        apiProfile.id = "loopback-models";
        apiProfile.name = "Example API";
        apiProfile.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.serverPort());
        apiProfile.model = "fixture-configured";
        apiProfile.sendApiKey = false;
        AiProfile cliProfile;
        cliProfile.id = "local-cli";
        cliProfile.name = "Local CLI";
        cliProfile.provider = AiProviderKind::Codex;
        const auto workspace = localStorePath(directory.path());
        saveAiProfiles(workspace, {{apiProfile, cliProfile}, apiProfile.id});

        QHash<QString, AiProfileSecrets> sessionSecrets;
        QMainWindow host;
        host.resize(540, 640);
        auto *assistant = new AiAssistant(directory.path(), [](bool) { return AiQueryContext{}; },
            [] { return QVector<ConnectionProfile>{}; }, [](const auto &, const auto &, auto) { return false; },
            [](const auto &) { return false; }, [](const auto &) { return std::optional<ConnectionProfile>{}; },
            sessionSecrets, [] {}, [] {}, &host);
        host.setCentralWidget(assistant);
        host.show();

        auto *picker = static_cast<quesail::ui::ContextSelect *>(assistant->findChild<QComboBox *>("aiActiveModel"));
        QVERIFY(picker);
        const auto *mode = assistant->findChild<QComboBox *>("aiMode");
        QVERIFY(mode);
        QVERIFY(mode->fontMetrics().height() <= assistant->fontMetrics().height());
        QVERIFY(picker->fontMetrics().height() <= assistant->fontMetrics().height());
        QCOMPARE(picker->currentText(), apiProfile.model);
        QVERIFY(requests.isEmpty());

        picker->showPopup();
        auto *popup = picker->findChild<QFrame *>("contextPickerPopup");
        QVERIFY(popup && popup->isVisible());
        auto *search = popup->findChild<QLineEdit *>("contextPickerSearch");
        auto *tree = popup->findChild<QTreeView *>("contextPickerTree");
        QVERIFY(search && tree);
        search->setText("fixture-pro");
        QTRY_VERIFY(picker->findText("fixture-pro") >= 0);
        QCOMPARE(tree->currentIndex().data().toString(), QString("fixture-pro"));
        QCOMPARE(requests.size(), 1);
        QVERIFY(requests.front().startsWith("GET /v1/models "));
        QCOMPARE(picker->currentText(), apiProfile.model);
        picker->hidePopup();
        picker->showPopup();
        QCOMPARE(tree->model()->rowCount(), 2);
        QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 4);
        QCOMPARE(tree->model()->rowCount(tree->model()->index(1, 0)), 2);
        const auto *manage = popup->findChild<QPushButton *>("aiManageModels");
        QVERIFY(manage && manage->isVisible());
        if (const auto path = qEnvironmentVariable("QUESAIL_MODEL_PICKER_CAPTURE"); !path.isEmpty()) {
            QVERIFY(popup->grab().save(QDir(path).filePath("ai-model-picker.png")));
            QVERIFY(assistant->grab().save(QDir(path).filePath("ai-composer.png")));
        }

        search->setText("Example API");
        QCOMPARE(tree->model()->rowCount(), 1);
        QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 4);
        search->setText("fixture-pro");
        QCOMPARE(tree->model()->rowCount(), 1);
        QCOMPARE(tree->model()->rowCount(tree->model()->index(0, 0)), 1);
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(picker->currentText(), QString("fixture-pro"));
        QCOMPARE(picker->currentData().toString(), apiProfile.id);
        QCOMPARE(loadAiProfiles(workspace).entries.front().model, apiProfile.model);

        picker->showPopup();
        QVERIFY(popup->isVisible());
        QTest::qWait(50);
        QCOMPARE(requests.size(), 1);
        picker->hidePopup();
    }

    void aiModelsLiveInApplicationPreferences() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = quesail::localStorePath(directory.path());
        QTcpServer discovery;
        QVERIFY(discovery.listen(QHostAddress::LocalHost));
        QByteArray discoveryRequest;
        connect(&discovery, &QTcpServer::newConnection, this, [&] {
            auto *socket = discovery.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                discoveryRequest += socket->readAll();
                if (!discoveryRequest.contains("\r\n\r\n")) return;
                const QByteArray body = R"({"data":[{"id":"updated"}]})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        quesail::AiProfile original;
        original.id = "preferences-fixture";
        original.name = "本机模型服务";
        original.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions").arg(discovery.serverPort());
        original.model = "before";
        auto second = original;
        second.id = "second-fixture";
        second.name = "团队模型网关";
        auto offline = original;
        offline.id = "offline-fixture";
        offline.name = "本机 Codex";
        offline.provider = quesail::AiProviderKind::Codex;
        offline.executable = directory.filePath("uninstalled-cli");
        quesail::saveAiProfiles(workspace, {{original, second, offline}, original.id});
        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.show();
        window.findChild<QAction *>("menuAiAssistant")->trigger();
        auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
        QVERIFY(assistant && !assistant->findChild<QPushButton *>("aiModelSettings"));
        const auto edit = [&](bool commit) {
            QTimer::singleShot(0, &window, [&window, &directory, &workspace, commit] {
                auto *dialog = window.findChild<QDialog *>("applicationSettings");
                QVERIFY(dialog);
                const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
                auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
                QVERIFY(categories);
                QCOMPARE(categories->findItems("AI", Qt::MatchExactly).size(), 1);
                categories->setCurrentItem(categories->findItems("AI", Qt::MatchExactly).first());
                auto *page = dialog->findChild<QWidget *>("aiModelPreferences");
                QVERIFY(page && page->isVisible());
                auto *statementLimit = page->findChild<QSpinBox *>("aiSqlStatementLimit");
                auto *byteLimit = page->findChild<QSpinBox *>("aiSqlByteLimit");
                QVERIFY(statementLimit && byteLimit);
                QCOMPARE(statementLimit->value(), 12);
                QCOMPARE(byteLimit->value(), 12000);
                statementLimit->setValue(20);
                byteLimit->setValue(24000);
                auto *list = page->findChild<QTreeWidget *>("aiProfileList");
                QVERIFY(list && list->isVisible());
                QCOMPARE(list->topLevelItemCount(), 3);
                QCOMPARE(list->topLevelItem(0)->text(3), QString("当前"));
                if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                    QCoreApplication::processEvents();
                    QVERIFY(dialog->grab().save(QDir(path).filePath("ai-profiles.png")));
                }
                page->findChild<QPushButton *>("aiEditProfile")->click();
                auto *remember = page->findChild<QCheckBox *>("aiRememberCredentials");
                QVERIFY(remember && remember->isChecked());
                page->findChild<QLineEdit *>("aiApiKey")->setText("fixture-persisted-api-key");
                page->findChild<QComboBox *>("aiModel")->setEditText("updated");
                page->findChild<QComboBox *>("aiReasoningLevel")->setEditText("extra-high");
                page->findChild<QSpinBox *>("aiMaxRetries")->setValue(3);
                page->findChild<QComboBox *>("aiContextTokens")->setEditText("8192");
                page->findChild<QComboBox *>("aiOutputTokens")->setEditText("256");
                auto *modelEditor = page->findChild<QDialog *>("aiProfileEditor");
                QVERIFY(modelEditor && modelEditor->isVisible() && modelEditor->isModal());
                QTest::keyClick(modelEditor, Qt::Key_Escape);
                QVERIFY(modelEditor->isVisible());
                QVERIFY(!modelEditor->close());
                QVERIFY(modelEditor->isVisible());
                page->findChild<QPushButton *>(commit ? "aiFinishProfile" : "aiBackToProfiles")->click();
                QVERIFY(!modelEditor->isVisible());
                if (commit) {
                    QCOMPARE(quesail::loadAiProfiles(workspace).entries.front().model, QString("updated"));
                }
                list->setCurrentItem(list->topLevelItem(1));
                page->findChild<QPushButton *>("aiMakeCurrentProfile")->click();
                page->findChild<QPushButton *>("aiEditProfile")->click();
                page->findChild<QComboBox *>("aiModel")->setEditText("second-updated");
                page->findChild<QLineEdit *>("aiApiKey")->setText("fixture-session-api-key");
                remember->setChecked(false);
                page->findChild<QPushButton *>(commit ? "aiFinishProfile" : "aiBackToProfiles")->click();
                auto *fontSize = page->findChild<QComboBox *>("aiChatFontSize");
                fontSize->setCurrentIndex(fontSize->findData(16));
                auto *density = page->findChild<QComboBox *>("aiChatDensity");
                QVERIFY(density);
                QCOMPARE(density->count(), 4);
                QCOMPARE(density->currentText(), QString("紧凑"));
                density->setCurrentIndex(density->findData(int(quesail::AiChatDensity::Relaxed)));
                page->findChild<QComboBox *>("aiDefaultMode")->setCurrentIndex(1);
                page->findChild<QCheckBox *>("aiSendResultPreview")->setChecked(true);
                page->findChild<QComboBox *>("aiDraftTarget")->setCurrentIndex(1);
                page->findChild<QCheckBox *>("aiCustomSkillDirectory")->setChecked(true);
                page->findChild<QLineEdit *>("aiSkillDirectory")->setText(directory.path());
                page->findChild<QCheckBox *>("aiAutoSkills")->setChecked(true);
                page->findChild<QSpinBox *>("aiGlobalRetries")->setValue(5);
                page->findChild<QPlainTextEdit *>("aiGlobalPrompt")->setPlainText("请使用明确的表别名。");
                QTimer::singleShot(0, dialog, [dialog] {
                    auto *editor = dialog->findChild<QDialog *>("aiPromptTemplateEditor");
                    QVERIFY(editor);
                    auto rejectTemplate = qScopeGuard([editor] { if (editor->isVisible()) editor->reject(); });
                    editor->findChild<QLineEdit *>("aiPromptTemplateName")->setText("审阅查询");
                    editor->findChild<QPlainTextEdit *>("aiPromptTemplateBody")->setPlainText("检查索引的使用情况。");
                    editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
                });
                page->findChild<QPushButton *>("aiAddPromptTemplate")->click();
                QCOMPARE(page->findChild<QListWidget *>("aiPromptTemplates")->item(0)->text(), QString("审阅查询"));
                if (commit) {
                    if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                        auto *field = page->findChild<QPlainTextEdit *>("aiGlobalPrompt");
                        for (auto *parent = field->parentWidget(); parent; parent = parent->parentWidget()) {
                            if (auto *scroll = qobject_cast<QScrollArea *>(parent)) {
                                scroll->ensureWidgetVisible(field);
                                break;
                            }
                        }
                        QCoreApplication::processEvents();
                        QVERIFY(dialog->grab().save(QDir(path).filePath("ai-assistant-preferences.png")));
                    }
                }
                dialog->findChild<QDialogButtonBox *>()->button(commit ? QDialogButtonBox::Save : QDialogButtonBox::Cancel)->click();
            });
            window.findChild<QAction *>("applicationSettingsAction")->trigger();
        };
        edit(false);
        QCOMPARE(quesail::loadAiProfiles(workspace).entries.front().model, QString("before"));
        QVERIFY(quesail::loadAiProfileSecrets(workspace, original).key.isEmpty());
        QVERIFY(!quesail::loadAiAssistantPreferences(workspace).sendResultPreview);
        edit(true);
        const auto preferences = quesail::loadAiAssistantPreferences(workspace);
        QVERIFY(preferences.sendResultPreview && preferences.autoSkills && preferences.useCustomSkillDirectory);
        QCOMPARE(preferences.draftTarget, quesail::AiDraftTarget::MatchingEditor);
        QCOMPARE(preferences.density, quesail::AiChatDensity::Relaxed);
        QCOMPARE(preferences.skillDirectory, directory.path());
        QCOMPARE(preferences.maxRetries.value_or(-1), 5);
        QCOMPARE(preferences.sqlStatementLimit, 20);
        QCOMPARE(preferences.sqlByteLimit, 24000);
        QCOMPARE(preferences.globalPrompt, QString("请使用明确的表别名。"));
        QCOMPARE(preferences.templates.value("审阅查询").toString(), QString("检查索引的使用情况。"));
        const auto saved = quesail::loadAiProfiles(workspace).entries.front();
        QCOMPARE(saved.model, QString("updated"));
        QCOMPARE(saved.maxRetries, 3);
        QCOMPARE(saved.reasoning, QString("extra-high"));
        QCOMPARE(saved.contextTokens, 8192);
        QCOMPARE(saved.outputTokens, 256);
        QCOMPARE(quesail::loadAiProfileSecrets(workspace, saved).key, QByteArray("fixture-persisted-api-key"));
        QVERIFY(quesail::loadAiProfileSecrets(workspace, second).key.isEmpty());
        QCOMPARE(quesail::loadAiProfiles(workspace).entries.at(1).model, QString("second-updated"));
        QCOMPARE(quesail::loadAiProfiles(workspace).entries.at(2).executable, offline.executable);
        QCOMPARE(assistant->findChild<QComboBox *>("aiActiveModel")->currentData().toString(), second.id);
        QCOMPARE(assistant->findChild<QPlainTextEdit *>("aiQuestion")->font().pointSize(), 16);
        assistant->findChild<QPushButton *>("aiNewChat")->click();
        QCOMPARE(assistant->findChild<QComboBox *>("aiMode")->currentData().toString(), QString("agent"));

        window.hide();
        MainWindow reopened(directory.path(), nullptr, nullptr, false);
        reopened.show();
        discoveryRequest.clear();
        QTimer::singleShot(0, &reopened, [&] {
            auto *dialog = reopened.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto closeSettings = qScopeGuard([dialog] { dialog->reject(); });
            dialog->findChild<QListWidget *>("settingsCategories")->setCurrentRow(aiSettingsCategory);
            auto *list = dialog->findChild<QTreeWidget *>("aiProfileList");
            list->setCurrentItem(list->topLevelItem(0));
            dialog->findChild<QPushButton *>("aiEditProfile")->click();
            const auto cancel = qScopeGuard([dialog] { dialog->findChild<QPushButton *>("aiBackToProfiles")->click(); });
            auto *key = dialog->findChild<QLineEdit *>("aiApiKey");
            QVERIFY(key->text().isEmpty());
            QVERIFY(key->placeholderText().contains("已加密保存"));
            dialog->findChild<QPushButton *>("aiDiscoverModels")->click();
            QTRY_VERIFY(discoveryRequest.contains("fixture-persisted-api-key"));
        });
        reopened.findChild<QAction *>("applicationSettingsAction")->trigger();
    }

    void mcpConnectionManagementUsesGlobalPermission() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto store = localStorePath(directory.path());
        const auto file = quesail::test::sqliteFixture(directory.path());
        ConnectionProfile original;
        original.id = "private-source";
        original.name = "Private source";
        original.driver = DatabaseKind::SQLite;
        original.database = file;
        original.advanced.initialSql = "SELECT 99";
        ProfileStore(store).save({original});
        AgentPreferences prefs;
        prefs.desktopControls = true;
        saveAgentPreferences(store, prefs);
        QJsonObject policy;
        setAgentPermission(policy, original, AgentPermission::FullAccess);
        const auto grant = [&](AgentPermission permission) {
            setAgentDefaultPermission(policy, permission);
            saveAgentPolicy(store, policy);
        };
        MainWindow window(directory.path(), nullptr, nullptr, false);
        const auto add = [&] {
            return window.runAgentConnectionAction("quesail_add_connection",
                {{"name", "Added fixture"}, {"driver", "sqlite"}, {"database", file}});
        };
        const auto erase = [&](const QString &id) {
            return window.runAgentConnectionAction("quesail_delete_connection", {{"connection", id}});
        };
        const auto error = [](const QJsonObject &reply) { return reply.value("error").toObject().value("code").toString(); };
        grant(AgentPermission::ReadOnly);
        QCOMPARE(error(add()), QString("ACCESS_DENIED"));
        QCOMPARE(error(erase(original.id)), QString("ACCESS_DENIED"));
        grant(AgentPermission::DataWrite);
        const auto added = add();
        QCOMPARE(added.value("state").toString(), QString("created"));
        const auto id = added.value("connection").toString();
        QVERIFY(!id.isEmpty());
        const auto copied = window.runAgentConnectionAction("quesail_duplicate_connection", {{"connection", original.id}});
        QCOMPARE(copied.value("state").toString(), QString("duplicated"));
        const auto profiles = ProfileStore(store).load();
        const auto copyId = copied.value("connection").toString();
        const auto copy = std::find_if(profiles.cbegin(), profiles.cend(), [&](const auto &p) { return p.id == copyId; });
        QVERIFY(copy != profiles.cend());
        QVERIFY(copy->advanced.initialSql.isEmpty());
        QVERIFY(!copy->savePassword);
        QCOMPARE(copy->credentialSource, CredentialSource::Prompt);
        QCOMPARE(error(erase(id)), QString("ACCESS_DENIED"));
        grant(AgentPermission::FullAccess);
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *query = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(query);
        const auto previous = query->profileId;
        query->profileId = id;
        query->editor->setPlainText("SELECT 1");
        query->editor->document()->setModified(true);
        QCOMPARE(error(erase(id)), QString("CONNECTION_BUSY"));
        query->profileId = previous;
        QCOMPARE(erase(id).value("state").toString(), QString("deleted"));
        QCOMPARE(error(erase(id)), QString("CONNECTION_NOT_FOUND"));
        QVERIFY(QFileInfo::exists(file));
        const auto remaining = ProfileStore(store).load();
        QVERIFY(std::none_of(remaining.cbegin(), remaining.cend(), [&](const auto &entry) { return entry.id == id; }));
    }

    void mcpPreferencesShowAndSaveCapabilities() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto workspace = localStorePath(dir.path());
        ConnectionProfile connection;
        connection.id = "preferences-fixture";
        connection.name = "本地示例";
        connection.driver = DatabaseKind::SQLite;
        connection.database = quesail::test::sqliteFixture(dir.path());
        auto ocean = connection;
        ocean.id = "oceanbase-fixture";
        ocean.name = "OceanBase fixture";
        ocean.driver = DatabaseKind::OceanBase;
        ocean.database = "test";
        auto oracle = ocean;
        oracle.id = "oceanbase-oracle-fixture";
        oracle.name = "OceanBase Oracle fixture";
        oracle.driver = DatabaseKind::OceanBaseOracle;
        QVector<ConnectionProfile> profiles{connection, ocean, oracle};
        for (int index = 0; index < 12; ++index) {
            auto extra = ocean;
            extra.id = QString("scroll-fixture-%1").arg(index);
            extra.name = QString("滚动测试 %1").arg(index);
            profiles.append(extra);
        }
        ProfileStore(workspace).save(profiles);
        MainWindow window(dir.path(), nullptr, nullptr, false);
        window.show();
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
            categories->setCurrentRow(mcpSettingsCategory);
            auto *tabs = dialog->findChild<QTabWidget *>("mcpSettingsTabs");
            QVERIFY(tabs && tabs->isVisible());
            QCOMPARE(tabs->count(), 3);
            auto *clients = tabs->findChild<QComboBox *>("mcpClientFormat");
            clients->setCurrentIndex(2);
            const auto config = QJsonDocument::fromJson(tabs->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText().toUtf8()).object();
            QCOMPARE(config.value("servers").toObject().value("quesail").toObject().value("type").toString(), QString("stdio"));
            clients->setCurrentIndex(3);
            const auto codex = tabs->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText();
            QVERIFY(codex.contains("[mcp_servers.quesail]") && codex.contains("quesail-cli"));
            tabs->findChild<QSpinBox *>("mcpQueryTimeout")->setValue(25);
            auto *statementLimit = tabs->findChild<QSpinBox *>("mcpQueryStatementLimit");
            QVERIFY(statementLimit);
            QCOMPARE(statementLimit->value(), 1);
            statementLimit->setValue(4);
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-preferences.png")));
            }
            tabs->setCurrentIndex(1);
            auto *searchTools = tabs->findChild<QLineEdit *>("mcpCapabilitySearch");
            auto *toolCategories = tabs->findChild<QListWidget *>("mcpCapabilityCategories");
            QVERIFY(searchTools && toolCategories);
            auto *limits = tabs->findChild<QLabel *>("mcpSqlLimits");
            QVERIFY(limits && limits->text().contains("200 条") && limits->text().contains("12 条"));
            toolCategories->setCurrentRow(1);
            auto *disableCategory = tabs->findChild<QPushButton *>("mcpDisableCategory");
            auto *enableCategory = tabs->findChild<QPushButton *>("mcpEnableCategory");
            QVERIFY(disableCategory && enableCategory && disableCategory->isVisible());
            disableCategory->click();
            QVERIFY(enableCategory->isEnabled() && !disableCategory->isEnabled());
            enableCategory->click();
            QVERIFY(!enableCategory->isEnabled());
            toolCategories->setCurrentRow(0);
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-capabilities.png")));
            }
            searchTools->setText("quesail_query");
            QFrame *sqlCard = nullptr;
            for (auto *card : tabs->currentWidget()->findChildren<QFrame *>()) {
                if (card->property("toolSet").toString() == "SQL 查询") sqlCard = card;
                else if (card->property("toolSet").isValid()) QVERIFY(card->isHidden());
            }
            QVERIFY(sqlCard && sqlCard->isVisible());
            auto *groupToggle = sqlCard->findChild<QCheckBox *>("mcpToolSetToggle");
            QVERIFY(groupToggle && groupToggle->isChecked());
            groupToggle->click();
            auto *enabledOnly = tabs->findChild<QCheckBox *>("mcpEnabledOnly");
            enabledOnly->setChecked(true);
            QVERIFY(sqlCard->isHidden());
            enabledOnly->setChecked(false);
            QVERIFY(sqlCard->isVisible());
            groupToggle->click();
            QTimer::singleShot(0, dialog, [&] {
                auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
                QVERIFY(detail && detail->isVisible());
                const auto closeDetail = qScopeGuard([&] { detail->accept(); });
                const auto switches = detail->findChildren<QCheckBox *>("mcpIndividualTool");
                QCOMPARE(switches.size(), 3);
                for (auto *tool : switches) {
                    QVERIFY(tool->isChecked());
                    if (tool->property("toolId").toString() == "quesail_query") tool->click();
                }
                auto *apply = detail->findChild<QPushButton *>("mcpApplyToolSet");
                QVERIFY(apply && apply->isEnabled());
                for (auto *disclosure : detail->findChildren<QToolButton *>("mcpToolDisclosure")) {
                    QCOMPARE(disclosure->iconSize(), QSize(13, 13));
                    QCOMPARE(disclosure->arrowType(), Qt::NoArrow);
                    if (disclosure->property("toolId").toString() == "quesail_query") {
                        const auto collapsed = disclosure->icon().cacheKey();
                        disclosure->click();
                        QVERIFY(disclosure->icon().cacheKey() != collapsed);
                        QCOMPARE(disclosure->iconSize(), QSize(13, 13));
                    }
                }
                bool showsLimit = false, showsSession = false;
                for (const auto *text : detail->findChildren<QLabel *>()) {
                    showsLimit |= text->isVisible() && text->text().contains("最多 1 条只读 SQL");
                    showsSession |= text->isVisible() && text->text() == "session";
                }
                QVERIFY(showsLimit && showsSession);
                if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                    QCoreApplication::processEvents();
                    QVERIFY(detail->grab().save(QDir(path).filePath("mcp-tool-details.png")));
                }
                detail->findChild<QTabWidget *>()->setCurrentIndex(1);
                auto *coverage = detail->findChild<QTreeWidget *>("mcpCoverageList");
                auto *filter = detail->findChild<QLineEdit *>("mcpCoverageSearch");
                auto *toolFilter = detail->findChild<QComboBox *>("mcpCoverageTool");
                auto *savedOnly = detail->findChild<QCheckBox *>("mcpCoverageSavedOnly");
                QVERIFY(coverage && filter && toolFilter && savedOnly);
                const auto driverKeys = [&] {
                    QStringList keys;
                    for (QTreeWidgetItemIterator item(coverage); *item; ++item) {
                        const auto key = (*item)->data(0, Qt::UserRole).toString();
                        if (!key.isEmpty()) keys.append(key);
                    }
                    return keys;
                };
                for (const auto &driver : {QString("sqlite"), QString("oceanbase")}) {
                    filter->setText(driver);
                    QCOMPARE(driverKeys(), QStringList{driver});
                }
                filter->clear();
                toolFilter->setCurrentIndex(toolFilter->findData("quesail_query"));
                QVERIFY(driverKeys().contains("sqlite") && driverKeys().contains("highgo"));
                savedOnly->setChecked(true);
                const auto savedKeys = driverKeys();
                QVERIFY(savedKeys.contains("sqlite") && savedKeys.contains("oceanbase"));
                QVERIFY(!savedKeys.contains("highgo") && !savedKeys.contains("oceanbase-oracle"));
                savedOnly->setChecked(false);
                toolFilter->setCurrentIndex(0);
                if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                    QCoreApplication::processEvents();
                    QVERIFY(detail->grab().save(QDir(path).filePath("mcp-coverage.png")));
                }
            });
            sqlCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
            QVERIFY(sqlCard->findChild<QLabel *>("mcpCapabilityCount")->text().contains("2 / 3"));
            QVERIFY(!loadAgentPreferences(workspace).disabledTools.contains("quesail_query"));
            QTimer::singleShot(0, dialog, [&] {
                auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
                QVERIFY(detail && detail->isVisible());
                const auto closeDetail = qScopeGuard([&] { detail->accept(); });
                auto *apply = detail->findChild<QPushButton *>("mcpApplyToolSet");
                QVERIFY(apply && apply->isEnabled());
                apply->click();
                QVERIFY(!apply->isEnabled());
                const auto stored = loadAgentPreferences(workspace);
                QVERIFY(stored.disabledTools.contains("quesail_query"));
                QCOMPARE(stored.queryTimeoutSeconds, 10);
                QCOMPARE(stored.queryStatementLimit, 1);
            });
            sqlCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
            searchTools->setText("COMMENT ON");
            QFrame *reviewCard = nullptr;
            for (auto *card : tabs->currentWidget()->findChildren<QFrame *>())
                if (card->property("toolSet").toString() == "SQL 审核") reviewCard = card;
            QVERIFY(reviewCard && reviewCard->isVisible() && sqlCard->isHidden());
            QTimer::singleShot(0, dialog, [&] {
                auto *detail = dialog->findChild<QDialog *>("mcpToolSetDetails");
                QVERIFY(detail && detail->isVisible());
                const auto closeDetail = qScopeGuard([&] { detail->accept(); });
                for (auto *disclosure : detail->findChildren<QToolButton *>("mcpToolDisclosure"))
                    if (disclosure->property("toolId").toString() == "quesail_propose_sql") disclosure->click();
                const auto labels = detail->findChildren<QLabel *>();
                QVERIFY(std::any_of(labels.cbegin(), labels.cend(), [](const QLabel *text) {
                    return text->isVisible() && text->text().contains("瀚高 HighGo 的「完全访问」") &&
                           text->text().contains("COMMENT ON") && text->text().contains("ALTER SEQUENCE");
                }));
            });
            reviewCard->findChild<QPushButton *>("mcpCapabilityDetails")->click();
            tabs->setCurrentIndex(2);
            auto *defaultPermission = tabs->currentWidget()->findChild<QButtonGroup *>("mcpDefaultPermission");
            auto *defaultScope = tabs->currentWidget()->findChild<QComboBox *>("mcpDefaultDatabaseScope");
            auto *overridePermission = tabs->currentWidget()->findChild<QComboBox *>("mcpConnectionPermission");
            auto *driverIcon = tabs->currentWidget()->findChild<QLabel *>("mcpConnectionDriverIcon");
            QVERIFY(defaultPermission && defaultScope && overridePermission && driverIcon);
            QCOMPARE(defaultScope->currentText(), QString("所有数据库"));
            QCOMPARE(overridePermission->currentData().toInt(), int(AgentPermission::Inherit));
            QCOMPARE(driverIcon->pixmap().toImage(), quesail::ui::databaseIcon(connection.driver).pixmap(22, 22).toImage());
            defaultPermission->button(int(AgentPermission::DataWrite))->click();
            auto *guide = tabs->currentWidget()->findChild<QToolButton *>("mcpPermissionGuide");
            QVERIFY(guide && !guide->isChecked());
            QCOMPARE(guide->iconSize(), QSize(13, 13));
            const auto collapsedIcon = guide->icon().cacheKey();
            guide->click();
            QVERIFY(guide->isChecked());
            QVERIFY(guide->icon().cacheKey() != collapsedIcon);
            QVERIFY(tabs->currentWidget()->findChild<QWidget *>("mcpPermissionMatrix")->isVisible());
            for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>("mcpConnectionPermission")) {
                const auto *effective = select->parentWidget()->findChild<QLabel *>("mcpEffectivePermission");
                QVERIFY(effective);
                if (select->accessibleName().startsWith(ocean.name)) {
                    auto *scope = select->parentWidget()->findChild<QPushButton *>("mcpConnectionDatabaseScope");
                    QVERIFY(scope && scope->isVisible());
                    QVERIFY(scope->height() >= 28);
                    QVERIFY(scope->geometry().right() < select->geometry().left());
                    QVERIFY(select->findData(int(AgentPermission::FullAccess)) >= 0);
                    QVERIFY(effective->text().contains("全局继承「数据读写」 · 生效「数据读写」"));
                    QVERIFY(effective->text().endsWith("所有数据库"));
                    defaultScope->setCurrentIndex(defaultScope->findData(false));
                    QVERIFY(effective->text().endsWith("连接默认数据库"));
                    defaultScope->setCurrentIndex(defaultScope->findData(true));
                }
                if (select->accessibleName().startsWith(oracle.name)) {
                    QCOMPARE(select->findData(int(AgentPermission::FullAccess)), -1);
                    QVERIFY(effective->text().contains("全局继承「数据读写」 · 生效「仅结构」"));
                    QVERIFY(effective->text().contains("当前驱动的 MCP 仅支持读取结构"));
                }
            }
            auto *scroll = qobject_cast<QScrollArea *>(tabs->currentWidget());
            QVERIFY(scroll);
            auto *filters = scroll->findChild<QFrame *>("mcpPermissionFilters");
            QVERIFY(filters);
            auto *search = filters->findChild<QLineEdit *>("mcpConnectionAuthorizationSearch");
            auto *onlyAllowed = filters->findChild<QCheckBox *>("mcpAuthorizedConnectionsOnly");
            QVERIFY(search && onlyAllowed);
            auto *scrollBar = scroll->verticalScrollBar();
            QTRY_VERIFY(filters->y() > 0 && scrollBar->maximum() > filters->y() + 40);
            const int filterOffset = filters->y();
            scrollBar->setValue(filterOffset / 2);
            QCOMPARE(filters->y(), filterOffset - scrollBar->value());
            scrollBar->setValue(filterOffset + 20);
            QCOMPARE(filters->y(), 0);
            scrollBar->setValue(scrollBar->maximum());
            QCOMPARE(filters->y(), 0);
            QVERIFY(filters->rect().contains(onlyAllowed->geometry()));
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-permissions-sticky.png")));
            }
            search->setText(ocean.name);
            for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>("mcpConnectionPermission"))
                QCOMPARE(!select->parentWidget()->isHidden(), select->accessibleName().startsWith(ocean.name));
            search->clear();
            scrollBar->setValue(0);
            QTRY_VERIFY(filters->y() > 0);
            for (auto *select : tabs->currentWidget()->findChildren<QComboBox *>())
                if (select->accessibleName().startsWith(connection.name)) select->setCurrentIndex(select->findData(int(AgentPermission::ReadOnly)));
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(path).filePath("mcp-permissions.png")));
            }
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        window.findChild<QAction *>("applicationSettingsAction")->trigger();
        QCOMPARE(loadAgentPreferences(workspace).queryTimeoutSeconds, 25);
        QCOMPARE(loadAgentPreferences(workspace).queryStatementLimit, 4);
        QVERIFY(loadAgentPreferences(workspace).disabledTools.contains("quesail_query"));
        QCOMPARE(agentDefaultPermission(loadAgentPolicy(workspace)), AgentPermission::DataWrite);
        QVERIFY(agentDefaultAllDatabases(loadAgentPolicy(workspace)));
        QCOMPARE(agentPermission(loadAgentPolicy(workspace), connection), AgentPermission::ReadOnly);
    }

    void aiAuthorizationShortcutOpensTheOriginalDatabasePermissions() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        ConnectionProfile first;
        first.id = "authorization-original";
        first.name = "原连接";
        first.driver = DatabaseKind::PostgreSQL;
        first.host = "127.0.0.1";
        first.database = "postgres";
        auto second = first;
        second.id = "authorization-other";
        second.name = "当前标签页连接";
        second.database = "another_db";
        ProfileStore(workspace).save({first, second});
        QJsonObject policy;
        setAgentPermission(policy, first, AgentPermission::ReadOnly);
        setAgentPermission(policy, second, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);
        AiProfile model;
        model.id = "authorization-model";
        model.name = "Authorization test";
        model.model = "test";
        model.endpoint = "http://127.0.0.1:1/v1";
        saveAiProfiles(workspace, {{model}, model.id});

        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.resize(1200, 800);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane);
        const QString targetDatabase = "warehouse";
        pane->profileId = first.id;
        pane->database = targetDatabase;
        window.findChild<QAction *>("menuAiAssistant")->trigger();
        auto *assistant = window.findChild<AiAssistant *>("aiAssistant");
        QVERIFY(assistant && assistant->isVisible());
        assistant->findChild<QCheckBox *>("aiIncludeSchema")->setChecked(false);
        auto *mode = assistant->findChild<QComboBox *>("aiMode");
        auto *question = assistant->findChild<QPlainTextEdit *>("aiQuestion");
        auto *send = assistant->findChild<QPushButton *>("aiSend");
        auto *status = assistant->findChild<QLabel *>("aiStatus");
        QVERIFY(status);
        QVERIFY(!assistant->findChild<QPushButton *>("aiConfigureAuthorization"));
        QVERIFY(mode->findData("agent/direct") >= 0);
        mode->setCurrentIndex(mode->findData("agent/direct"));
        question->setPlainText("生成表");
        send->click();
        QVERIFY(status->text().startsWith("直接执行需要"));
        QCOMPARE(status->textFormat(), Qt::RichText);
        QVERIFY(status->text().contains("<a href=\"data-write\">数据读写</a>"));
        QVERIFY(status->text().contains("<a href=\"full-access\">完全访问</a>"));

        pane->profileId = second.id;
        pane->database = second.database;
        assistant->refreshContext();
        bool reachedConnection = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            QCOMPARE(dialog->findChild<QListWidget *>("settingsCategories")->currentRow(), mcpSettingsCategory);
            auto *mcpTabs = dialog->findChild<QTabWidget *>("mcpSettingsTabs");
            QCOMPARE(mcpTabs->tabText(mcpTabs->currentIndex()), QString("连接授权"));
            const auto *defaultScope = mcpTabs->currentWidget()->findChild<QComboBox *>("mcpDefaultDatabaseScope");
            QVERIFY(defaultScope);
            QCOMPARE(defaultScope->currentText(), QString("仅连接默认数据库"));
            const auto *target = mcpTabs->currentWidget()->findChild<QLabel *>("mcpAuthorizationTarget");
            QVERIFY(target && target->text().endsWith(first.name + " / " + targetDatabase));
            QTRY_VERIFY(dialog->focusWidget() && dialog->focusWidget()->objectName() == "mcpConnectionPermission");
            auto *permission = qobject_cast<QComboBox *>(dialog->focusWidget());
            QVERIFY(permission && permission->accessibleName().startsWith(first.name));
            QVERIFY(permission->parentWidget()->property("authorizationTarget").toBool());
            permission->setCurrentIndex(permission->findData(int(AgentPermission::DataWrite)));
            reachedConnection = true;
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        status->linkActivated("data-write");
        QVERIFY(reachedConnection);
        QCOMPARE(agentPermission(loadAgentPolicy(workspace), first), AgentPermission::DataWrite);
        QCOMPARE(agentPermission(loadAgentPolicy(workspace), second), AgentPermission::ReadOnly);

        pane->profileId = first.id;
        pane->database = targetDatabase;
        send->click();
        QCOMPARE(status->textFormat(), Qt::RichText);
        bool reachedScope = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([&] { dialog->reject(); });
            const auto focusedScope = [dialog] {
                auto *button = qobject_cast<QPushButton *>(dialog->focusWidget());
                return button && button->text() == "数据库范围" ? button : nullptr;
            };
            QTRY_VERIFY(focusedScope());
            QTimer::singleShot(0, &window, [&] {
                auto *editor = dialog->findChild<QDialog *>("mcpDatabaseScopes");
                QVERIFY(editor);
                const auto closeEditor = qScopeGuard([&] { editor->reject(); });
                QCOMPARE(editor->findChild<QLineEdit *>()->text(), targetDatabase);
                reachedScope = true;
            });
            focusedScope()->click();
        });
        status->linkActivated("full-access");
        QVERIFY(reachedScope);
        QVERIFY(agentDatabaseScopes(loadAgentPolicy(workspace), first).isEmpty());

        question->setPlainText(QString(10001, QLatin1Char('x')));
        send->click();
        QCOMPARE(status->textFormat(), Qt::PlainText);
        QVERIFY(!status->text().contains("<a"));
    }

    void settingsReusePagesAndRefreshChangedAuthorization() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto workspace = localStorePath(directory.path());
        QVector<ConnectionProfile> profiles;
        for (int i = 0; i < 58; ++i) {
            ConnectionProfile profile;
            profile.id = QString::number(i);
            profile.name = QString("测试连接 %1").arg(i);
            profile.driver = DatabaseKind::PostgreSQL;
            profile.host = "127.0.0.1";
            profile.database = "postgres";
            profiles.append(profile);
        }
        ProfileStore(workspace).save(profiles);
        QJsonObject policy;
        setAgentPermission(policy, profiles.back(), AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);
        QWidget parent;
        ApplicationSettingsEditor editor(&parent, workspace, {});
        QPointer<QDialog> window;
        QPointer<QComboBox> lastPermission;
        const auto open = [&](int category, const QString &connection, const QString &database,
                              const std::function<void(QDialog *)> &check) {
            QElapsedTimer elapsed;
            QTimer::singleShot(0, &parent, [&] {
                auto *dialog = parent.findChild<QDialog *>("applicationSettings");
                QVERIFY(dialog && dialog->isVisible());
                const auto reject = qScopeGuard([&] { dialog->reject(); });
                if (window) QCOMPARE(dialog, window.data());
                else window = dialog;
                qInfo("Preferences page %d opened in %.2f ms", category, elapsed.nsecsElapsed() / 1000000.0);
                check(dialog);
            });
            elapsed.start();
            QVERIFY(!editor.open(sql::compiler::Dialect::PostgreSQL, {}, category, profiles, connection, database));
            QVERIFY(window && window->isHidden());
        };
        const auto editorPage = [&](bool edited) {
            open(1, {}, {}, [&](QDialog *dialog) {
                QVERIFY(!dialog->findChild<QWidget *>("mcpPreferences"));
                QVERIFY(!dialog->findChild<QWidget *>("aiModelPreferences"));
                auto *font = dialog->findChild<QSpinBox *>("settingsEditorFontSize");
                QVERIFY(font);
                QCOMPARE(font->value(), ApplicationSettings{}.editorFontSize);
                if (edited) font->setValue(18);
            });
        };
        editorPage(true);
        editorPage(false);

        const auto capturePermission = [&](QDialog *dialog, const QString &name) -> QComboBox * {
            for (auto *permission : dialog->findChildren<QComboBox *>("mcpConnectionPermission"))
                if (permission->accessibleName() == name + " · MCP 权限")
                    return permission;
            return nullptr;
        };
        open(mcpSettingsCategory, profiles.back().id, "warehouse", [&](QDialog *dialog) {
            lastPermission = capturePermission(dialog, profiles.back().name);
            QVERIFY(lastPermission);
            QCOMPARE(lastPermission->currentData().toInt(), int(AgentPermission::ReadOnly));
        });
        open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
            QCOMPARE(capturePermission(dialog, profiles.back().name), lastPermission.data());
            auto *permission = capturePermission(dialog, profiles.front().name);
            QVERIFY(permission && permission->parentWidget()->property("authorizationTarget").toBool());
            QVERIFY(!lastPermission->parentWidget()->property("authorizationTarget").toBool());
            QCOMPARE(dialog->findChild<QLabel *>("mcpAuthorizationTarget")->text(),
                     QString("本次请求的目标：%1 / reporting").arg(profiles.front().name));
            permission->setCurrentIndex(permission->findData(int(AgentPermission::FullAccess)));
        });
        open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
            auto *permission = capturePermission(dialog, profiles.front().name);
            QVERIFY(permission);
            QCOMPARE(permission->currentData().toInt(), int(AgentPermission::Inherit));
        });
        setAgentPermission(policy, profiles.front(), AgentPermission::DataWrite);
        saveAgentPolicy(workspace, policy);
        open(mcpSettingsCategory, profiles.front().id, "reporting", [&](QDialog *dialog) {
            auto *permission = capturePermission(dialog, profiles.front().name);
            QVERIFY(permission);
            QCOMPARE(permission->currentData().toInt(), int(AgentPermission::DataWrite));
        });
    }

    void aiProfileListCreatesAnOllamaPreset() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto workspace = localStorePath(dir.path());
        saveAiProfiles(workspace, {});
        QTcpServer discovery;
        QVERIFY(discovery.listen(QHostAddress::LocalHost));
        QByteArray discoveryRequest;
        connect(&discovery, &QTcpServer::newConnection, this, [&] {
            auto *socket = discovery.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                discoveryRequest += socket->readAll();
                if (!discoveryRequest.contains("\r\n\r\n")) return;
                const QByteArray body = R"({"data":[{"id":"fixture-local","context_window":65536}]})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const auto loopback = QString("http://127.0.0.1:%1/v1/chat/completions").arg(discovery.serverPort());
        MainWindow window(dir.path(), nullptr, nullptr, false);
        window.show();
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            const auto reject = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            dialog->findChild<QListWidget *>("settingsCategories")->setCurrentRow(aiSettingsCategory);
            auto *list = dialog->findChild<QTreeWidget *>("aiProfileList");
            QVERIFY(!list->isVisible());
            dialog->findChild<QPushButton *>("aiAddProfile")->click();
            auto *preset = dialog->findChild<QComboBox *>("aiProviderPreset");
            QVERIFY(preset && preset->isVisible());
            const auto choose = [preset](const QString &provider) {
                const auto index = preset->findText(provider);
                if (index < 0)
                    return false;
                preset->setCurrentIndex(index);
                return QMetaObject::invokeMethod(preset, "activated", Qt::DirectConnection, Q_ARG(int, index));
            };
            auto *endpoint = dialog->findChild<QLineEdit *>("aiEndpoint");
            QVERIFY(choose("Gemini"));
            QCOMPARE(endpoint->text(), QString("https://generativelanguage.googleapis.com/v1beta/openai/chat/completions"));
            dialog->findChild<QLineEdit *>("aiApiKey")->setText("fixture-secret");
            QVERIFY(choose("Claude Code"));
            QVERIFY(!endpoint->isVisible());
            QVERIFY(choose("自定义接口"));
            QVERIFY(endpoint->isVisible());
            QVERIFY(dialog->findChild<QComboBox *>("aiAuthentication")->currentData().toBool());
            QVERIFY(dialog->findChild<QLineEdit *>("aiApiKey")->text().isEmpty());
            QVERIFY(choose("Ollama（本机）"));
            QVERIFY(!preset->itemIcon(preset->currentIndex()).isNull());
            QCOMPARE(endpoint->text(), QString("http://127.0.0.1:11434/v1/chat/completions"));
            endpoint->setText(loopback);
            auto *editor = dialog->findChild<QDialog *>("aiProfileEditor");
            auto *headers = editor->findChild<QPlainTextEdit *>();
            QVERIFY(headers);
            headers->setPlainText("X-Scope-Fixture: local-only");
            auto *model = dialog->findChild<QComboBox *>("aiModel");
            QTRY_COMPARE(model->currentText(), QString("fixture-local"));
            QVERIFY(discoveryRequest.contains("GET /v1/models"));
            QVERIFY(discoveryRequest.toLower().contains("x-scope-fixture: local-only"));
            QVERIFY(!discoveryRequest.contains("fixture-secret"));
            dialog->findChild<QLineEdit *>("aiProfileName")->setText("本机 Ollama");
            if (const auto path = qEnvironmentVariable("QUESAIL_AI_PREFERENCES_CAPTURE"); !path.isEmpty()) {
                QCoreApplication::processEvents();
                QVERIFY(editor->grab().save(QDir(path).filePath("ai-profile-editor.png")));
                auto *editorTabs = editor->findChild<QTabWidget *>("aiModelEditorTabs");
                editorTabs->setCurrentIndex(1);
                QCoreApplication::processEvents();
                QVERIFY(editor->grab().save(QDir(path).filePath("ai-request-settings.png")));
                QVERIFY(headers->mapTo(editorTabs->currentWidget(), QPoint()).y() < 120);
                editorTabs->setCurrentIndex(2);
                QCoreApplication::processEvents();
                QVERIFY(editor->grab().save(QDir(path).filePath("ai-token-budget.png")));
                editorTabs->setCurrentIndex(0);
            }
            dialog->findChild<QPushButton *>("aiFinishProfile")->click();
            QVERIFY(list->isVisible());
            QCOMPARE(list->topLevelItemCount(), 1);
            QCOMPARE(list->topLevelItem(0)->text(3), QString("当前"));
            dialog->findChild<QPushButton *>("aiAddProfile")->click();
            QVERIFY(choose("OpenAI 兼容接口"));
            QVERIFY(choose("DeepSeek"));
            const auto deepSeekIcon = preset->itemIcon(preset->currentIndex()).pixmap(22, 22).toImage();
            endpoint->setText("http://127.0.0.1:1/custom/v1");
            model->setEditText("deepseek-chat");
            dialog->findChild<QLineEdit *>("aiProfileName")->setText("DeepSeek fixture");
            dialog->findChild<QPushButton *>("aiFinishProfile")->click();
            QCOMPARE(list->topLevelItemCount(), 2);
            QCOMPARE(list->topLevelItem(1)->icon(0).pixmap(22, 22).toImage(), deepSeekIcon);
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        window.findChild<QAction *>("applicationSettingsAction")->trigger();
        const auto config = loadAiProfiles(workspace);
        QCOMPARE(config.entries.size(), 2);
        QCOMPARE(config.entries.front().endpoint, loopback);
        QCOMPARE(config.entries.front().contextTokens, 0);
        QCOMPARE(aiContextBudget(config.entries.front()), 65536);
        QVERIFY(!config.entries.front().sendApiKey);
        QCOMPARE(config.entries.at(1).providerPreset, QString("deepseek"));
        QCOMPARE(loadAiProfileSecrets(workspace, config.entries.front()).headers.value("X-Scope-Fixture"),
                 QByteArray("local-only"));
        QCOMPARE(config.current, config.entries.front().id);
    }

    void aiRedisUsesLogicalDatabasesAndNativeTasks() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile redis;
        redis.id = "redis-selection";
        redis.name = "Redis fixture";
        redis.driver = DatabaseKind::Redis;
        redis.database = "0";
        const auto make = [&](const QString &id, const QString &database, const QString &) {
            AiQueryContext context;
            context.profileId = id;
            context.profileName = redis.name;
            context.driver = redis.driver;
            context.identity = redis.id;
            context.database = database.isEmpty() ? redis.database : database;
            return context;
        };
        QHash<QString, AiProfileSecrets> secrets;
        AiAssistant assistant(directory.path(), [&](bool) { return make(redis.id, "0", {}); },
            [&] { return QVector<ConnectionProfile>{redis}; },
            [](const auto &, const auto &, auto) { return false; }, [](const auto &) { return false; },
            [](const auto &) { return std::optional<ConnectionProfile>{}; }, secrets, [] {}, [] {}, nullptr);
        assistant.setContextSources(make, [](const auto &) {
            return QVector<CatalogNode>{{"redisDatabase", "db0", "0"}, {"redisDatabase", "db12", "12"}};
        });
        assistant.show();
        auto *database = assistant.findChild<QComboBox *>("aiContextDatabase");
        QVERIFY(database && database->isEnabled());
        QCOMPARE(database->currentText(), QString("db0"));
        database->showPopup();
        auto *search = database->findChild<QLineEdit *>("contextPickerSearch");
        QVERIFY(search && search->isVisible());
        search->setText("db12");
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(database->currentData().toString(), QString("12"));
        QCOMPARE(database->currentText(), QString("db12"));

        auto *operation = assistant.findChild<QComboBox *>("aiMode");
        QVERIFY(operation);
        operation->setCurrentIndex(operation->findData("agent"));
        operation->showPopup();
        auto *options = operation->findChild<QListWidget *>("aiOperationOptions");
        QVERIFY(options && options->isVisible());
        QCOMPARE(options->findItems("查找键和读取值", Qt::MatchExactly).size(), 1);
        QVERIFY(options->findItems("直接执行 SQL", Qt::MatchExactly).isEmpty());
        QTest::keyClick(options, Qt::Key_Escape);
        QVERIFY(assistant.findChild<QComboBox *>("aiContextSchema")->isHidden());
        redis.redis.mode = RedisMode::Cluster;
        assistant.refreshContext();
        QVERIFY(database->isHidden());
        redis.driver = DatabaseKind::Valkey;
        redis.serverVersion = "9.0.1";
        assistant.refreshContext();
        QVERIFY(database->isVisible());
    }

    void mcpServiceSurvivesClosingPreferences() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::LocalStore store(quesail::localStorePath(dir.path()));
        AgentMcpRuntime runtime(dir.path());
        runtime.toggleHttp(0);
        QTRY_VERIFY_WITH_TIMEOUT(runtime.port() > 0, 5000);
        const int port = runtime.port();
        {
            std::function<bool()> save;
            std::unique_ptr<QWidget> page(createAgentMcpSettings(runtime, {}, save));
            page->findChild<QComboBox *>("mcpTransport")->setCurrentIndex(1);
            const auto preview = page->findChild<QPlainTextEdit *>("mcpConfigPreview")->toPlainText();
            QVERIFY(preview.contains(QString::number(port)));
            QVERIFY(!preview.contains(QString::fromLatin1(quesail::agentHttpToken(quesail::localStorePath(dir.path())))));
        }
        QCOMPARE(runtime.port(), port);
        runtime.toggleHttp(port);
        QTRY_VERIFY(!runtime.active());
    }

    void packageEditorsKeepSeparateIdentityAndRestorableDrafts() {
        using namespace quesail;
        for(auto kind:{DatabaseKind::Oracle,DatabaseKind::Dameng,DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::OpenGauss,DatabaseKind::Kingbase}) {
            ConnectionProfile p;p.id="owned-package-ui";p.driver=kind;p.database="app";
            CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.schema="APP";n.database="app";
            SourcePane draft(p,n,false);draft.resize(1100,700);draft.show();
            QCOMPARE(draft.name->text(),QString("API"));QVERIFY(draft.name->isReadOnly());
            QVERIFY(draft.editor->toPlainText().contains("PACKAGE BODY"));QVERIFY(draft.save->isEnabled());
            QVERIFY(draft.run->isHidden());QVERIFY(draft.debug->isHidden());
            QVERIFY(draft.findChild<QTabWidget*>("sourceSections")->count()==1);
            const auto source=draft.editor->toPlainText()+"\n-- owned body draft";
            draft.editor->setPlainText(source);
            SourcePane restored(p,n,false);restored.restoreState(draft.sessionState());
            QCOMPARE(restored.desiredNode().kind,QString("packageBody"));QCOMPARE(restored.desiredNode().object,QString("API"));
            QCOMPARE(restored.editor->toPlainText(),source);QVERIFY(restored.name->isReadOnly());QVERIFY(restored.dirty());
            SourceDefinition d;d.node=n;d.exists=true;d.sql=source;
            draft.acceptDefinition(d);QVERIFY(!draft.dirty());QVERIFY(!draft.save->isEnabled());
            draft.editor->appendPlainText("-- changed body");QVERIFY(draft.save->isEnabled());
            p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);readonly.editor->appendPlainText("-- local notes");QVERIFY(!readonly.save->isEnabled());
        }
    }
    void quotedPackageNamesKeepBoundarySpacesAcrossDrafts() {
        using namespace quesail;
        ConnectionProfile p;p.id="owned-quoted-package-ui";p.driver=DatabaseKind::Oracle;p.database="app";
        for(const auto& kind:{QString("packageSpec"),QString("packageBody")}) {
            CatalogNode n;n.kind=kind;n.object=n.name=" 包名 ";n.schema="APP";n.database="app";
            SourceDefinition d;d.node=n;d.exists=true;d.sql=packageTemplate(p,n);
            SourcePane pane(p,n,true);pane.acceptDefinition(d);
            QCOMPARE(pane.desiredNode().object,n.object);
            pane.editor->appendPlainText("-- owned local change");
            SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
            QCOMPARE(restored.desiredNode().object,n.object);
            QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());
            QVERIFY(!preparePackageSql(restored.editor->toPlainText(),p,restored.desiredNode(),true).isEmpty());
            if(kind=="packageBody") {
                pane.recoverPackageDraft(d,true);
                QCOMPARE(pane.desiredNode().object,n.object);
                QVERIFY(!preparePackageSql(pane.editor->toPlainText(),p,pane.desiredNode(),false).isEmpty());
                restored.restoreState(pane.sessionState());
                QCOMPARE(restored.desiredNode().object,n.object);
                QVERIFY(restored.name->isReadOnly());
            }
        }
    }
    void packageObjectListsExposeCreationAndDefinitions() {
        using namespace quesail;
        for(auto kind:{DatabaseKind::Oracle,DatabaseKind::Dameng,DatabaseKind::Firebird,DatabaseKind::OpenGauss}) {
            ConnectionProfile p;p.id="owned-package-list";p.driver=kind;
            CatalogNode f;f.kind="packages";f.schema="APP";f.name="包";
            CatalogNode n=f;n.kind="package";n.name=n.object="API";
            ObjectsPane pane;pane.setContext(p,f);pane.setNodes({n},true);pane.show();
            auto* create=pane.findChild<QToolButton*>("newBrowserObject");QVERIFY(create);QVERIFY(create->isEnabled());QCOMPARE(create->text(),QString("新建包"));
            auto* grid=pane.findChild<QTableView*>();QVERIFY(grid);grid->selectRow(0);
            auto* remove=pane.findChild<QToolButton*>("deleteBrowserObject");QVERIFY(remove);QVERIFY(remove->isEnabled());
            QVERIFY(!pane.definitionOnly());p.readOnly=true;pane.setContext(p,f);QVERIFY(!create->isEnabled());QVERIFY(!remove->isEnabled());
        }
    }
    void wrappedPackageDraftsDisableSqlTransformations() {
        using namespace quesail;
        QTemporaryDir own;QVERIFY(own.isValid());
        ConnectionProfile p;p.id="owned-wrapped-ui";p.driver=DatabaseKind::Oracle;
        p.name="Owned wrapped source";ProfileStore(localStorePath(own.path())).save({p});
        for(const auto* kind:{"packageSpec","packageBody"}) {
            CatalogNode n;n.kind=kind;n.name=n.object="OWNED_API";n.schema="OWNED";
            SourceDefinition d;d.node=n;d.exists=true;
            d.sql="CREATE OR REPLACE PACKAGE "+QString(n.kind=="packageBody"?"BODY ":"")+"OWNED.OWNED_API wrapped\na000000\n369\nabcd\nb\n10 10\nYWJjZA==\n";
            d.creationContext["wrapped"]=true;
            SourcePane pane(p,n,true);pane.acceptDefinition(d);
            QVERIFY(!pane.sqlToolsAvailable());
            for(const auto* control:{"formatSource","convertSource","toggleSqlOutline"}) {
                auto* button=pane.findChild<QToolButton*>(control);QVERIFY(button);QVERIFY(button->isHidden());
            }
            QVERIFY(pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());QVERIFY(pane.copy->isEnabled());
            pane.openSqlTool(EditorSqlTool::Convert);QVERIFY(pane.message->text().contains("WRAPPED"));
            QCOMPARE(pane.editor->toPlainText(),d.sql);
            pane.editor->appendPlainText("-- retained local note");
            auto state=pane.sessionState();state["outlineOpen"]=true;
            SourcePane restored(p,n,true);restored.restoreState(state);
            QVERIFY(!restored.sqlToolsAvailable());QVERIFY(!restored.sessionState()["outlineOpen"].toBool());
            QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
            {
                QMainWindow holder;QTabWidget tabs;
                auto* saved=new SourcePane(p,n,true);saved->restoreState(state);tabs.addTab(saved,"Owned WRAPPED draft");
                WorkspaceSessionStore(own.path()).save(holder,tabs,true);
            }
            {
                MainWindow window(withSqliteFixture(own.path()));
                auto* saved=window.findChild<SourcePane*>();QVERIFY(saved);QVERIFY(!saved->sqlToolsAvailable());
                const auto original=saved->editor->toPlainText();bool found=false;
                for(auto* action:window.findChildren<QAction*>())if(action->text()=="格式化 SQL"){found=true;action->trigger();}
                QVERIFY(found);QVERIFY(!saved->editor->property("sqlFormatting").toBool());
                QTest::qWait(150);QCOMPARE(saved->editor->toPlainText(),original);
            }
            d.creationContext.remove("wrapped");d.sql=packageTemplate(p,n);
            pane.acceptDefinition(d);QVERIFY(pane.sqlToolsAvailable());
            QVERIFY(!pane.findChild<QToolButton*>("formatSource")->isHidden());
        }
    }
    void packageEditorCompileAndPropertiesRespectDraftState() {
        using namespace quesail;
        for(auto driver:{DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,
                         DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::GaussDb,
                         DatabaseKind::OpenGauss,DatabaseKind::Kingbase,DatabaseKind::HighGo,
                         DatabaseKind::Vastbase,DatabaseKind::GBase8c,DatabaseKind::OpenTenBase,DatabaseKind::Db2,DatabaseKind::PolarDbPostgres,DatabaseKind::GoldenDb,DatabaseKind::Inceptor,DatabaseKind::ArgoDb,DatabaseKind::YashanDb,DatabaseKind::SunDb,
                         DatabaseKind::GBase8s,DatabaseKind::UxDb,DatabaseKind::XuguDb,DatabaseKind::Oscar,DatabaseKind::IvorySql,DatabaseKind::MogDb}) {
            ConnectionProfile p;p.driver=driver;p.database="app";
            CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.database="app";n.schema="APP";
            SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
            SourcePane pane(p,n,true);pane.acceptDefinition(d);
            QVERIFY(pane.properties->isEnabled());QVERIFY(pane.run->isHidden());QVERIFY(pane.debug->isHidden());
            QCOMPARE(pane.compile->isHidden(),!supportsPackageCompile(driver));
            QCOMPARE(pane.compile->isEnabled(),supportsPackageCompile(driver));
            QSignalSpy properties(&pane,&SourcePane::propertiesRequested);pane.properties->click();QCOMPARE(properties.size(),1);
            if(supportsPackageCompile(driver)){QSignalSpy compile(&pane,&SourcePane::compileRequested);pane.compile->click();QCOMPARE(compile.size(),1);}
            pane.editor->appendPlainText("-- local implementation change");
            QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
            pane.acceptDefinition(d);pane.setBusy(true);QVERIFY(!pane.compile->isEnabled());QVERIFY(!pane.properties->isEnabled());
            p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);
            QVERIFY(!readonly.compile->isEnabled());QVERIFY(readonly.properties->isEnabled());
        }
    }
    void packageSplitRestoresBothDraftsAndCanDetach() {
        using namespace quesail;
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        ConnectionProfile profile;
        profile.id = "owned-package-split";
        profile.name = "Owned package split";
        profile.driver = DatabaseKind::Oracle;
        ProfileStore(localStorePath(workspace.path())).save({profile});
        CatalogNode node;
        node.kind = "packageSpec";
        node.name = node.object = "OWNED_API";
        node.schema = "OWNED";
        QString headDraft, bodyDraft;
        {
            QMainWindow holder;
            QTabWidget tabs;
            auto *head = new SourcePane(profile, node, true);
            node.kind = "packageBody";
            auto *body = new SourcePane(profile, node, true);
            auto *split = new PackageSplitPane(head, body);
            for (auto *editor : {head, body}) {
                SourceDefinition definition;
                definition.node = editor->node;
                definition.exists = true;
                definition.sql = packageTemplate(profile, editor->node);
                editor->acceptDefinition(definition);
                editor->editor->appendPlainText("-- draft for " + editor->node.kind);
            }
            headDraft = head->editor->toPlainText();
            bodyDraft = body->editor->toPlainText();
            split->selectEditor(body);
            tabs.addTab(split, split->tabTitle());
            WorkspaceSessionStore(workspace.path()).save(holder, tabs, true);
        }
        MainWindow window(withSqliteFixture(workspace.path()));
        window.resize(1250, 800);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        QVERIFY(tabs);
        auto *split = dynamic_cast<PackageSplitPane *>(tabs->currentWidget());
        QVERIFY(split);
        QCOMPARE(split->activeEditor(), split->body);
        auto *divider = split->findChild<QSplitter *>("packageEditorSplitter");
        QVERIFY(divider);
        QCOMPARE(divider->orientation(), Qt::Horizontal);
        QCOMPARE(divider->widget(0), split->spec);
        QCOMPARE(divider->widget(1), split->body);
        QVERIFY(split->spec->editor->isVisible());
        QVERIFY(split->body->editor->isVisible());
        QVERIFY(divider->sizes().value(0) > 0);
        QVERIFY(divider->sizes().value(1) > 0);
        QCOMPARE(split->spec->editor->toPlainText(), headDraft);
        QCOMPARE(split->body->editor->toPlainText(), bodyDraft);
        QVERIFY(split->spec->save->isEnabled());
        QVERIFY(split->body->save->isEnabled());
        auto *head = split->spec;
        auto *body = split->body;
        split->detachButton->click();
        QCOMPARE(tabs->currentWidget(), body);
        QVERIFY(tabs->indexOf(head) >= 0);
        QVERIFY(tabs->indexOf(body) >= 0);
        QCOMPARE(head->editor->toPlainText(), headDraft);
        QCOMPARE(body->editor->toPlainText(), bodyDraft);
    }
    void ownedPackageRecoveryUi() {
        using namespace quesail;
        const auto port=qEnvironmentVariableIntValue("QUESAIL_PACKAGE_TEST_PORT");
        const auto driver=databaseKindFromKey(qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND"));
        if(port<=0 || port>65535 || qEnvironmentVariable("QUESAIL_PACKAGE_TEST_OWNED")!="1" ||
           (driver!=DatabaseKind::MariaDB && driver!=DatabaseKind::OpenGauss && driver!=DatabaseKind::Db2))
            QSKIP("Use scripts/test-package-objects.py mariadb opengauss db2 --ui for owned fixtures");
        ConnectionProfile p;p.id="owned-package-ui";p.name="Owned package UI";p.driver=driver;
        p.host="127.0.0.1";p.port=port;p.user=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_USER");
        p.password=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_PASSWORD");p.database=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_DATABASE");
        p.jdbcDriverJar=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_JAR");
        p.jdbcDriverClass=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_CLASS");p.jdbcConnectionUrl=qEnvironmentVariable("QUESAIL_PACKAGE_TEST_URL");
        p.tls=false;p.advanced.connectTimeout=3;p.advanced.readTimeout=10;
        CatalogNode n;n.kind="packageSpec";n.object=n.name="NDG_UI_"+QUuid::createUuid().toString(QUuid::Id128).left(10);n.database=p.database;n.schema=driver==DatabaseKind::MariaDB?p.database:driver==DatabaseKind::Db2?p.user.toUpper():QString("public");
        const auto name=quoteIdentifier(n.schema,p.driver)+"."+quoteIdentifier(n.object,p.driver);
        const auto head="CREATE PACKAGE "+name+" AS FUNCTION score(p INT) RETURN INT; END;";
        const auto body="CREATE PACKAGE BODY "+name+" AS FUNCTION score(p INT) RETURN INT AS BEGIN RETURN p+1; END; END;";
        const auto created=applySourceChanges(p,{},n,head,false,cancellation());QVERIFY2(created.applied,qPrintable(created.error));
        auto b=n;b.kind="packageBody";
        const auto implemented=applySourceChanges(p,{},b,body,false,cancellation());QVERIFY2(implemented.applied,qPrintable(implemented.error));
        QTemporaryDir own;QVERIFY(own.isValid());auto stored=p;stored.password.clear();
        ProfileStore(localStorePath(own.path())).save({stored});
        int errors=0;
        QTimer modal;
        connect(&modal,&QTimer::timeout,&modal,[&]{
            if(auto* input=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());input && input->textEchoMode()==QLineEdit::Password){input->setTextValue(p.password);input->accept();}
            else if(auto* error=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())){++errors;error->accept();}
        });modal.start(15);
        {
            MainWindow window(withSqliteFixture(own.path()));window.resize(1300,800);window.show();
            auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* nav=window.findChild<NavigationPane*>("navigationPane");
            auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* service=window.findChild<QueryService*>();QVERIFY(tree && nav && tabs && service);
            QTreeWidgetItem* root=nullptr;
            for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==p.id)root=tree->topLevelItem(i);
            QVERIFY(root);root->setData(0,Qt::UserRole+3,true);root->setExpanded(true);
            auto add=[&](const CatalogNode& node){auto* item=new QTreeWidgetItem(root,{node.kind});item->setData(0,Qt::UserRole,p.id);item->setData(0,Qt::UserRole+2,QVariant::fromValue(node));return item;};
            auto* headerItem=add(n);auto* bodyItem=add(b);
            auto open=[&](QTreeWidgetItem* item){QMenu menu;nav->populateContextMenu(&menu,item);for(auto* action:menu.actions())if(action->text()=="设计 / 编辑定义"){QVERIFY(action->isEnabled());action->trigger();return;}QFAIL("Missing package source action");};
            {
                QMenu menu;
                nav->populateContextMenu(&menu, headerItem);
                auto *action = menu.findChild<QAction *>("contextEditPackageSplit");
                QVERIFY(action && action->isEnabled());
                action->trigger();
            }
            const auto splitTab = [&] { return dynamic_cast<PackageSplitPane *>(tabs->currentWidget()); };
            QTRY_VERIFY_WITH_TIMEOUT(splitTab() && splitTab()->spec->loaded && splitTab()->body->loaded && !service->busy(), 15000);
            auto *originalHead = splitTab()->spec;
            auto *originalBody = splitTab()->body;
            splitTab()->detachButton->click();
            open(bodyItem);
            QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<SourcePane*>(tabs->currentWidget()) && qobject_cast<SourcePane*>(tabs->currentWidget())->loaded && !service->busy(),15000);
            auto* bodyPane=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(bodyPane);QCOMPARE(bodyPane->node.kind,QString("packageBody"));
            QCOMPARE(bodyPane, originalBody);
            bodyPane->editor->appendPlainText("-- retained UI implementation change");const auto local=bodyPane->editor->toPlainText();
            open(headerItem);
            QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<SourcePane*>(tabs->currentWidget()) && qobject_cast<SourcePane*>(tabs->currentWidget())->loaded && !service->busy(),15000);
            auto* headerPane=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(headerPane && headerPane!=bodyPane);
            QCOMPARE(headerPane, originalHead);
            headerPane->editor->appendPlainText("-- revised UI specification");
            auto *join = headerPane->findChild<QToolButton *>("splitPackageSource");
            QVERIFY(join && join->isEnabled());
            join->click();
            QVERIFY(splitTab());
            QCOMPARE(splitTab()->spec, headerPane);
            QCOMPARE(splitTab()->body, bodyPane);
            QVERIFY(bodyPane->editor->document()->isUndoAvailable());
            QCOMPARE(bodyPane->editor->toPlainText(), local);
            open(bodyItem);
            QCOMPARE(splitTab()->activeEditor(), bodyPane);
            headerPane->save->click();
            QTRY_VERIFY_WITH_TIMEOUT(!headerPane->saving && !service->busy() && !bodyPane->baseline.exists,15000);
            QCOMPARE(errors,0);QCOMPARE(bodyPane->editor->toPlainText(),local);QVERIFY(bodyPane->save->isEnabled());QVERIFY(bodyPane->name->isReadOnly());
            QCOMPARE(window.findChildren<SourcePane*>().size(),2);
            const auto capture=qEnvironmentVariable("QUESAIL_PACKAGE_UI_SCREENSHOT");
            if(!capture.isEmpty()){QVERIFY(window.grab().save(capture));}
            const auto invalid="CREATE PACKAGE BODY "+name+" AS FUNCTION score(p INT) RETURN INT AS BEGIN RETURN +; END; END;";
            bodyPane->editor->setPlainText(invalid);bodyPane->save->click();
            QTRY_VERIFY_WITH_TIMEOUT(!bodyPane->saving && !service->busy(),15000);
            auto* failure=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(failure);QTRY_VERIFY(failure->isVisible());
            QVERIFY(bodyPane->message->text().contains(driver==DatabaseKind::Db2?"SQL":"syntax",Qt::CaseInsensitive));failure->close();
            QVERIFY(!bodyPane->needsReload);QVERIFY(!bodyPane->baseline.exists);
            bodyPane->editor->setPlainText(local);QVERIFY(bodyPane->save->isEnabled());bodyPane->save->click();
            QTRY_VERIFY_WITH_TIMEOUT(!bodyPane->saving && bodyPane->baseline.exists && !service->busy(),15000);
            QCOMPARE(errors,0);
            auto db=connectDatabase(p);const auto called=db->execute("SELECT "+name+"."+quoteIdentifier(driver==DatabaseKind::Db2?"SCORE":"score",driver)+"(7)"+(driver==DatabaseKind::Db2?" FROM dual":""),{},cancellation());
            QVERIFY2(called.error.isEmpty(),qPrintable(called.error));QCOMPARE(called.rows.value(0).value(0).toInt(),8);
            window.close();QVERIFY(!window.isVisible());
        }
        modal.stop();
        for(const auto& profile:ProfileStore(localStorePath(own.path())).load())QVERIFY(profile.password.isEmpty());
        QFile storage(localStorePath(own.path()));QVERIFY(storage.open(QIODevice::ReadOnly));QVERIFY(!storage.readAll().contains(p.password.toUtf8()));
        auto db=connectDatabase(p);const auto before=readPackageDefinition(*db,p,n,cancellation());
        const auto removed=applySourceChanges(p,before,n,{},true,cancellation());QVERIFY2(removed.applied,qPrintable(removed.error));
    }
    void packageEditorOutlineNavigatesCatalogDefinitions() {
        using namespace quesail;
        for(const auto kind:{DatabaseKind::Oracle,DatabaseKind::MariaDB,DatabaseKind::Firebird,DatabaseKind::OpenGauss,DatabaseKind::YashanDb,DatabaseKind::XuguDb,DatabaseKind::GBase8s,DatabaseKind::GBase8c,DatabaseKind::OpenTenBase,DatabaseKind::Db2,DatabaseKind::PolarDbPostgres,DatabaseKind::GoldenDb,DatabaseKind::Inceptor,DatabaseKind::ArgoDb,DatabaseKind::UxDb,DatabaseKind::Oscar}){
            ConnectionProfile p;p.driver=kind;p.database="app";
            CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.database="app";n.schema="APP";
            SourcePane pane(p,n,true);pane.resize(1100,700);pane.show();
            SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
            if(kind==DatabaseKind::OpenTenBase)d.sql="CREATE NONEDITIONABLE PACKAGE BODY \"APP\".\"API\" AS $quesail$ PROCEDURE run(p INT) AS BEGIN NULL; END; $quesail$;";
            if(kind==DatabaseKind::MariaDB){d.sql.replace("CREATE PACKAGE","CREATE DEFINER=\"fixture\"@\"localhost\" PACKAGE");d.sqlMode="ORACLE";}
            pane.acceptDefinition(d);
            auto* outline=pane.findChild<QTreeWidget*>("sqlOutlineTree");QVERIFY(outline);
            QTRY_VERIFY2_WITH_TIMEOUT(outline->isEnabled() && outline->topLevelItemCount()==1,qPrintable(databaseKindKey(kind)+": "+pane.findChild<QLabel*>("sqlOutlineStatus")->text()+" / roots="+QString::number(outline->topLevelItemCount())),4500);
            QStringList labels;QTreeWidgetItemIterator it(outline);while(*it){labels<<(*it)->text(0);++it;}
            QVERIFY2(std::any_of(labels.cbegin(),labels.cend(),[](const auto& label){return label.contains("run",Qt::CaseInsensitive);}),qPrintable(databaseKindKey(kind)+": "+labels.join(" / ")));
        }
    }
    void packageBodyRecoveryRetainsLocalEditsAndCreationContext() {
        using namespace quesail;
        ConnectionProfile p;p.id="owned-package-recovery";p.driver=DatabaseKind::MariaDB;p.database="app";
        CatalogNode n;n.kind="packageBody";n.object=n.name="API";n.schema="app";n.database="app";
        SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE PACKAGE BODY `app`.`API` AS PROCEDURE run AS BEGIN NULL; END; END";d.sqlMode="ORACLE";
        d.creationContext={{"charset","utf8mb4"},{"collation","utf8mb4_bin"}};
        SourcePane pane(p,n,true);pane.acceptDefinition(d);pane.editor->appendPlainText("-- retained local change");
        const auto local=pane.editor->toPlainText();
        pane.recoverPackageDraft(d,true);
        QVERIFY(pane.reload->isEnabled());
        QCOMPARE(pane.editor->toPlainText(),local);QVERIFY(!pane.baseline.exists);QVERIFY(pane.dirty());QVERIFY(pane.save->isEnabled());QVERIFY(pane.name->isReadOnly());
        QVERIFY(pane.baseline.creationContext["packageRecovery"].toBool());QCOMPARE(pane.baseline.sqlMode,QString("ORACLE"));
        SourcePane restored(p,n,false);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.editor->toPlainText(),local);QVERIFY(restored.baseline.creationContext["packageRecovery"].toBool());QVERIFY(!restored.baseline.exists);
        SourcePane newlyOpened(p,n,false);newlyOpened.recoverPackageDraft(d,false);QCOMPARE(newlyOpened.editor->toPlainText(),d.sql);QVERIFY(newlyOpened.save->isEnabled());
    }
    void uncertainPackageCreationCanReloadWithoutLosingRetryDraft() {
        using namespace quesail;
        ConnectionProfile p;p.id="owned-package-uncertain";p.driver=DatabaseKind::Oracle;p.database="owned";
        CatalogNode n;n.kind="packageSpec";n.object=n.name="API";n.schema="APP";n.database="owned";
        SourcePane pane(p,n,false);
        pane.name->setText("RENAMED_API");
        const auto local=pane.editor->toPlainText();
        QVERIFY(!pane.reload->isEnabled());
        pane.markPackageCreationUncertain();
        QVERIFY(pane.reload->isEnabled());QVERIFY(pane.save->isEnabled());
        QCOMPARE(pane.baseline.node.object,QString("RENAMED_API"));
        QCOMPARE(pane.editor->toPlainText(),local);QVERIFY(!pane.baseline.exists);
        SourcePane restored(p,n,false);restored.restoreState(pane.sessionState());
        QVERIFY(restored.reload->isEnabled());QVERIFY(restored.save->isEnabled());
        QCOMPARE(restored.editor->toPlainText(),local);
        SourceDefinition loaded;loaded.node=pane.baseline.node;loaded.sql=local;loaded.exists=true;
        restored.acceptDefinition(loaded);
        QVERIFY(restored.reload->isEnabled());QVERIFY(!restored.save->isEnabled());
        QVERIFY(!restored.baseline.creationContext.contains("packageCreateOutcomeUncertain"));
    }
    void sqliteFunctionBrowserOffersReadOnlyProperties() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::SQLite;p.id="owned-function-browser";
        CatalogNode folder;folder.kind="functions";folder.database="owned.sqlite";
        CatalogNode n=folder;n.kind="builtin";n.name="abs(1)";n.object="abs";n.key="1:1:s:utf8";
        n.tableProperties["argumentCount"]=1;
        ObjectsPane pane;pane.setContext(p,folder);pane.setNodes({n},true);
        auto* list=pane.findChild<QTableView*>("objectList");
        list->setCurrentIndex(list->model()->index(0,0));
        auto* properties=pane.findChild<QToolButton*>("designBrowserObject");
        QVERIFY(properties->isEnabled());QCOMPARE(properties->text(),QString("属性"));
        QVERIFY(pane.findChild<QToolButton*>("openBrowserObject")->isEnabled());
        QVERIFY(!pane.findChild<QToolButton*>("newBrowserObject")->isEnabled());
        QVERIFY(!pane.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
        QSignalSpy action(&pane,&ObjectsPane::actionRequested);properties->click();
        QCOMPARE(action.size(),1);QCOMPARE(action[0][1].value<CatalogNode>().key,n.key);
    }
    void existingRoutineEditorPreservesQuotedNameAndIdentity() {
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.id="owned-quoted-routine";
        CatalogNode n;n.kind="function";n.object=n.name=" OWNED FUNCTION ";n.schema="OWNED";n.key="exact-overload";
        SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE FUNCTION \"OWNED\".\" OWNED FUNCTION \" RETURN INTEGER AS BEGIN RETURN 1; END;";
        SourcePane pane(p,n,true);pane.acceptDefinition(d);QCOMPARE(pane.desiredNode().object,n.object);QCOMPARE(pane.desiredNode().key,n.key);
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());QCOMPARE(restored.desiredNode().object,n.object);QCOMPARE(restored.desiredNode().key,n.key);
    }
    void packageMemberEditorRestoresOwnerAndCompilesWholeBody() {
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.id="owned-package-editor";
        CatalogNode n;n.kind="function";n.name=n.object="OWNED_FUNCTION";n.schema="OWNED";n.key="2";n.tableProperties["packageName"]="OWNED_PACKAGE";
        SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE PACKAGE BODY OWNED.OWNED_PACKAGE AS FUNCTION OWNED_FUNCTION RETURN INTEGER IS BEGIN RETURN 1; END; END;";
        d.creationContext={{"specHash","spec"},{"bodyHash","body"}};
        SourcePane pane(p,n,true);pane.acceptDefinition(d);QVERIFY(pane.debug->isHidden());QVERIFY(pane.run->isVisibleTo(&pane));QVERIFY(pane.compile->isEnabled());QVERIFY(pane.message->text().contains("完整包体"));
        const auto state=pane.sessionState();SourcePane restored(p,n,true);restored.restoreState(state);
        QCOMPARE(restored.desiredNode().tableProperties.value("packageName").toString(),QString("OWNED_PACKAGE"));
        QCOMPARE(catalogObjectChangeSql(p,restored.desiredNode(),CatalogObjectChange::Compile),QString("ALTER PACKAGE \"OWNED\".\"OWNED_PACKAGE\" COMPILE BODY REUSE SETTINGS"));
        QCOMPARE(restored.baseline.creationContext,d.creationContext);
    }
    void routineEditorPropertiesAndCompileRespectDraftAndConnectionState() {
        using namespace quesail;
        for(auto k:{DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,
                    DatabaseKind::PostgreSQL,DatabaseKind::TimescaleDb,DatabaseKind::H2,DatabaseKind::Firebird}) {
            ConnectionProfile p;p.driver=k;p.id="owned-routine-controls";
            CatalogNode n;n.kind="function";n.schema="OWNED";n.name=n.object="OWNED_FUNCTION";
            SourceDefinition d;d.node=n;d.exists=true;d.sql=sourceTemplate(p,n);
            SourcePane pane(p,n,true);pane.acceptDefinition(d);
            QCOMPARE(pane.baseline.creationContext,d.creationContext);
            QVERIFY(pane.properties->isEnabled());
            QCOMPARE(pane.compile->isHidden(),!supportsObjectCompile(k,"function"));
            QCOMPARE(pane.compile->isEnabled(),supportsObjectCompile(k,"function"));
            QSignalSpy properties(&pane,&SourcePane::propertiesRequested);
            pane.properties->click();QCOMPARE(properties.size(),1);
            pane.editor->insertPlainText("\n-- unsaved");
            QVERIFY(pane.dirty());QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
            pane.acceptDefinition(d);pane.setBusy(true);
            QVERIFY(!pane.properties->isEnabled());QVERIFY(!pane.compile->isEnabled());
            pane.setBusy(false);
            QCOMPARE(pane.baseline.creationContext,d.creationContext);
            if(supportsObjectCompile(k,"function")) {
                QSignalSpy compile(&pane,&SourcePane::compileRequested);
                pane.compile->click();QCOMPARE(compile.size(),1);
            }
            p.readOnly=true;SourcePane readonly(p,n,true);readonly.acceptDefinition(d);
            QVERIFY(!readonly.compile->isEnabled());QVERIFY(readonly.properties->isEnabled());
        }
    }
    void routineDraftRestoresParametersAndVendorIdentity() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::BigQuery;p.id="owned-routine-draft";p.database="project";
        CatalogNode n;n.kind="function";n.object=n.name="owned_table_function";n.database="project";n.schema="dataset";
        n.tableProperties["routineType"]="TABLE FUNCTION";
        SourceDefinition d;d.node=n;d.exists=true;d.sql="CREATE TABLE FUNCTION `project.dataset.owned_table_function`(p INT64) AS (SELECT p)";
        auto arg=n;arg.kind="parameter";arg.name="p";arg.detail="IN INT64";d.parameters<<arg;
        SourcePane pane(p,n,true);pane.acceptDefinition(d);const auto state=pane.sessionState();
        SourcePane restored(p,n,true);restored.restoreState(state);
        QCOMPARE(restored.baseline.node.tableProperties,n.tableProperties);QCOMPARE(restored.baseline.parameters.size(),1);
        QCOMPARE(restored.parameters->rowCount(),1);QVERIFY(restored.run->isEnabled());
        QCOMPARE(sourceDropSql(p,restored.baseline.node),QString("DROP TABLE FUNCTION `project.dataset.owned_table_function`"));
        QVERIFY(sourceCallSql(p,restored.baseline).contains("NULL"));
        auto oldState=state;oldState.remove("parameters");restored.restoreState(oldState);
        QVERIFY(!restored.run->isEnabled());QVERIFY(!restored.debug->isEnabled());
        QCOMPARE(restored.editor->toPlainText(),d.sql);
    }
    void irisMemberEditorRestoresBodyDraftAndHidesSqlOnlyTools() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::Iris;p.id="owned-iris-source";p.database="USER";
        CatalogNode n;n.kind="function";n.schema="SQLUser";n.database="USER";n.name=n.object="OwnedFunction";n.key="User.funcOwnedFunction||OwnedFunction";
        SourceDefinition d;d.node=n;d.exists=true;d.sql="\tQUIT pvalue\n";
        d.creationContext={{"sourceFormat","iris-body"},{"language","objectscript"},{"className","User.funcOwnedFunction"},{"memberName","OwnedFunction"}};
        auto arg=n;arg.kind="parameter";arg.name="pvalue";arg.detail="IN INTEGER";d.parameters<<arg;
        SourcePane pane(p,n,true);pane.acceptDefinition(d);QVERIFY(!pane.dirty());
        QVERIFY(pane.compile->isEnabled());
        QCOMPARE(!pane.debug->isHidden(),debugCapabilities(p.driver).backend==DebugBackend::InterSystems);
        QVERIFY(pane.findChild<QToolButton*>("formatSource")->isHidden());QVERIFY(pane.findChild<QToolButton*>("convertSource")->isHidden());
        pane.editor->setPlainText("\tQUIT pvalue+7\n");QVERIFY(pane.dirty());QVERIFY(!pane.compile->isEnabled());
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.editor->toPlainText(),QString("\tQUIT pvalue+7\n"));QVERIFY(restored.dirty());
        QCOMPARE(restored.baseline.creationContext,d.creationContext);QVERIFY(restored.findChild<QToolButton*>("formatSource")->isHidden());
        d.creationContext["readOnlyDefinition"]=true;pane.acceptDefinition(d);
        QVERIFY(pane.editor->isReadOnly());QVERIFY(!pane.compile->isEnabled());QVERIFY(pane.properties->isEnabled());
        d.creationContext.remove("readOnlyDefinition");d.creationContext["sourceFormat"]="iris-query";d.creationContext["language"]="SQL";d.sql="SELECT :pvalue";
        pane.acceptDefinition(d);QVERIFY(!pane.findChild<QToolButton*>("formatSource")->isHidden());QVERIFY(pane.compile->isEnabled());
        QVERIFY(pane.debug->isHidden());
    }

    void sequenceParameterFormPreviewsExactSqlAndWaitsForExecution() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::PostgreSQL;p.database="owned";p.name="Owned PostgreSQL";
        CatalogNode n;n.kind="sequence";n.database="owned";n.schema="public";n.object=n.name="owned_sequence";
        SequenceDialog dialog(p,n,false);dialog.show();
        auto* start=dialog.findChild<QLineEdit*>("sequenceParameter_start");QVERIFY(start);
        auto* max=dialog.findChild<QLineEdit*>("sequenceParameter_max");QVERIFY(max);
        auto* execute=dialog.findChild<QPushButton*>("executeSequenceParameters");QVERIFY(execute);
        auto* preview=dialog.findChild<SqlReadOnlyView*>("sequenceParameterSql");QVERIFY(preview);QVERIFY(preview->isReadOnly());
        QSignalSpy requested(&dialog,&SequenceDialog::executeRequested),cancelled(&dialog,&SequenceDialog::cancelRequested);
        start->setText("9007199254740993");max->setText("999999999999999999");
        QVERIFY(execute->isEnabled());QCOMPARE(requested.count(),0);
        QVERIFY(preview->toPlainText().contains("START WITH 9007199254740993"));
        QCOMPARE(preview->toPlainText(),dialog.previewSql());
        const auto sql=dialog.previewSql();
        dialog.findChild<QPushButton*>("sequenceParameterCopy")->click();QCOMPARE(QApplication::clipboard()->text(),sql);
        connect(&dialog,&SequenceDialog::executeRequested,&dialog,[&]{dialog.setBusy(true);});
        execute->click();QCOMPARE(requested.count(),1);QVERIFY(!execute->isEnabled());QVERIFY(!start->isEnabled());
        dialog.reject();QCOMPARE(cancelled.count(),1);QVERIFY(dialog.isVisible());
        SourceDesignResult stopped;stopped.cancelled=true;stopped.partial=true;dialog.showResult(stopped);
        QVERIFY(!execute->isEnabled());QCOMPARE(dialog.previewSql(),sql);QVERIFY(dialog.findChild<QPushButton*>("sequenceParameterReload")->isEnabled());
    }
    void sequenceParameterFormEditsOnlyChangedValuesAndHonorsReadonly() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.name="Owned Oracle";
        CatalogNode n;n.kind="sequence";n.schema="APP";n.object=n.name="OWNED_SEQUENCE";
        SourceDefinition d;d.exists=true;d.node=n;d.sql="CREATE SEQUENCE APP.OWNED_SEQUENCE START WITH 1;";
        d.creationContext={{"parameters",QJsonObject{{"increment","1"},{"min","1"},{"max","9999999999999999999999999999"},{"cache","20"},{"cycle","false"},{"order","false"}}},{"alterSupported",true}};
        SequenceDialog dialog(p,n,true);dialog.acceptDefinition(d);dialog.show();
        auto* execute=dialog.findChild<QPushButton*>("executeSequenceParameters");QVERIFY(!execute->isEnabled());
        QVERIFY(!dialog.findChild<QLineEdit*>("sequenceParameter_start"));QVERIFY(dialog.findChild<QLineEdit*>("sequenceParameterName")->isReadOnly());
        auto* inc=dialog.findChild<QLineEdit*>("sequenceParameter_increment");QVERIFY(inc);inc->setText("7");
        QVERIFY(execute->isEnabled());QVERIFY(dialog.previewSql().contains("INCREMENT BY 7"));
        QVERIFY(!dialog.previewSql().contains("START"));QVERIFY(!dialog.previewSql().contains("MINVALUE"));QVERIFY(!dialog.previewSql().contains("CACHE"));
        inc->setText("0");QVERIFY(!execute->isEnabled());QVERIFY(dialog.previewSql().isEmpty());
        p.readOnly=true;SequenceDialog readonly(p,n,true);readonly.acceptDefinition(d);
        QCOMPARE(readonly.previewSql(),d.sql);QVERIFY(!readonly.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
        p.readOnly=false;p.driver=DatabaseKind::DuckDb;SequenceDialog noAlter(p,n,true);noAlter.acceptDefinition(d);
        QCOMPARE(noAlter.previewSql(),d.sql);QVERIFY(!noAlter.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
        const auto path=qEnvironmentVariable("QUESAIL_SEQUENCE_FORM_SCREENSHOT");
        if(!path.isEmpty()){inc->setText("7");QApplication::processEvents();QVERIFY(dialog.grab().save(path));}
    }
    void sequenceParameterFormAdaptsTypedSequenceFields() {
        using namespace quesail;
        ConnectionProfile p;p.driver=DatabaseKind::PolarDbX;p.database="owned";
        CatalogNode n;n.kind="sequence";n.database="owned";n.name=n.object="owned_sequence";
        SequenceDialog dialog(p,n,false);dialog.show();
        auto* type=dialog.findChild<QComboBox*>("sequenceParameter_sequenceType");QVERIFY(type);
        type->setCurrentIndex(type->findData("GROUP"));
        QTRY_VERIFY(dialog.findChild<QLineEdit*>("sequenceParameter_unit_count"));
        QVERIFY(!dialog.findChild<QLineEdit*>("sequenceParameter_increment"));
        dialog.findChild<QLineEdit*>("sequenceParameter_unit_count")->setText("3");
        dialog.findChild<QLineEdit*>("sequenceParameter_unit_index")->setText("1");
        QVERIFY(dialog.previewSql().contains("UNIT COUNT 3 INDEX 1"));
        type=dialog.findChild<QComboBox*>("sequenceParameter_sequenceType");type->setCurrentIndex(type->findData("TIME"));
        QTRY_VERIFY(!dialog.findChild<QLineEdit*>("sequenceParameter_unit_count"));
        QVERIFY(dialog.previewSql().startsWith("CREATE TIME SEQUENCE"));
        QVERIFY(dialog.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
        SourceDefinition d;d.exists=true;d.node=n;d.sql="CREATE TIME SEQUENCE owned_sequence;";
        d.creationContext={{"parameters",QJsonObject{{"sequenceType","TIME"}}},{"alterSupported",false}};
        dialog.acceptDefinition(d);QCOMPARE(dialog.previewSql(),d.sql);QVERIFY(!dialog.findChild<QPushButton*>("executeSequenceParameters")->isEnabled());
    }

    void innoDbTablespaceDialogUsesLiveStateAndRequiresConfirmation() {
        using namespace quesail;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_TRANSPORT_PORT");
        const auto engine = qEnvironmentVariable("QUESAIL_TEST_TRANSPORT_KIND");
        if (qEnvironmentVariableIntValue("QUESAIL_TEST_TRANSPORT_OWNED") != 1 || !port ||
            (engine != "mysql" && engine != "mariadb")) QSKIP("需要独立的 InnoDB 表空间测试实例");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "owned-innodb-transport";
        profile.name = "InnoDB transport fixture";
        profile.driver = engine == "mysql" ? DatabaseKind::MySQL : DatabaseKind::MariaDB;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.database = "ndg_target";
        profile.tls = false;
        ProfileStore(localStorePath(directory.path())).save({profile});
        const auto secret = qEnvironmentVariable("QUESAIL_TEST_TRANSPORT_PASSWORD");
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* nav = window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(nav);
        for (const bool discarded : {true, false}) {
            const QString db = discarded ? "ndg_target" : "ndg_source";
            CatalogNode table;
            table.kind = "table";
            table.database = db;
            table.object = table.name = "orders";
            QTreeWidgetItem item;
            item.setData(0, Qt::UserRole, profile.id);
            item.setData(0, Qt::UserRole + 2, QVariant::fromValue(table));
            QMenu context;
            nav->populateContextMenu(&context, &item);
            auto* entry = context.findChild<QAction*>("contextInnoDbTablespaceTransport");
            QVERIFY(entry && entry->isEnabled() && !entry->icon().isNull());

            bool verified = false;
            QTimer timer;
            timer.setInterval(20);
            connect(&timer, &QTimer::timeout, &window, [&] {
                if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                    prompt->setTextValue(secret);
                    prompt->accept();
                    return;
                }
                auto* dialog = window.findChild<QDialog*>("innoDbTablespaceTransportDialog");
                if (!dialog) return;
                timer.stop();
                const auto close = qScopeGuard([&] { dialog->reject(); });
                auto* apply = dialog->findChild<QPushButton*>("executeInnoDbTablespaceTransport");
                auto* stage = dialog->findChild<QCheckBox*>("confirmInnoDbTablespaceStaging");
                auto* confirm = dialog->findChild<QLineEdit*>("confirmInnoDbTablespaceDiscard");
                auto* preview = dialog->findChild<QPlainTextEdit*>("innoDbTablespaceTransportSql");
                QVERIFY(apply && confirm && stage && preview);
                QTRY_VERIFY_WITH_TIMEOUT(!preview->toPlainText().isEmpty(), 5000);
                QVERIFY(!apply->isEnabled());
                const QString name = "`" + db + "`.`orders`";
                QCOMPARE(preview->toPlainText(),
                    "ALTER TABLE " + name + (discarded ? " IMPORT TABLESPACE;" : " DISCARD TABLESPACE;"));
                if (discarded) {
                    QVERIFY(stage->isVisible() && !confirm->isVisible());
                    stage->setChecked(true);
                } else {
                    QVERIFY(confirm->isVisible() && !stage->isVisible());
                    confirm->setText("orders");
                    QVERIFY(!apply->isEnabled());
                    confirm->setText(name);
                }
                QVERIFY(apply->isEnabled());
                verified = true;
            });
            QTimer failsafe;
            failsafe.setSingleShot(true);
            connect(&failsafe, &QTimer::timeout, &window, [] {
                if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
            });
            timer.start();
            failsafe.start(8000);
            entry->trigger();
            QVERIFY(verified);
        }
    }

    void clickHouseDatabaseExportOffersStructureOnlyForUserDatabases() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        quesail::ConnectionProfile profile;
        profile.id = "clickhouse-export-menu";
        profile.name = "ClickHouse export fixture";
        profile.driver = quesail::DatabaseKind::ClickHouse;
        profile.credentialSource = quesail::CredentialSource::Passwordless;
        profile.readOnly = true;
        quesail::ProfileStore(quesail::localStorePath(directory.path())).save({profile});
        MainWindow window(withSqliteFixture(directory.path()));
        auto* nav = window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(nav);
        for (const QString& database : {QString("quesail_owned"), QString("system")}) {
            quesail::CatalogNode node;
            node.kind = "database";
            node.database = node.name = database;
            QTreeWidgetItem item;
            item.setData(0, Qt::UserRole, profile.id);
            item.setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
            QMenu menu;
            nav->populateContextMenu(&menu, &item);
            auto* exportMenu = menu.findChild<QMenu*>("contextDumpDatabaseSql");
            if (database == "system") {
                QVERIFY(!exportMenu);
                continue;
            }
            QVERIFY(exportMenu);
            QCOMPARE(exportMenu->actions().size(), 1);
            QCOMPARE(exportMenu->actions().front()->objectName(), QString("dumpDatabaseSchemaOnly"));
            QVERIFY(exportMenu->actions().front()->isEnabled());
        }
    }

    void tablespaceNavigationFormsPreviewAndConfirm() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile p;
        p.id = "owned-tablespace-ui";
        p.name = "表空间测试连接";
        p.driver = DatabaseKind::PostgreSQL;
        p.host = "127.0.0.1";
        p.port = 1;
        p.database = "owned";
        p.user = "owned";
        p.tls = false;
        p.credentialSource = CredentialSource::Passwordless;
        ProfileStore(localStorePath(directory.path())).save({p});
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* nav = window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(nav);
        const auto setNode = [&](QTreeWidgetItem& item, const CatalogNode& node) {
            item.setData(0, Qt::UserRole, p.id);
            item.setData(0, Qt::UserRole+2, QVariant::fromValue(node));
        };
        CatalogNode folder;
        folder.kind = "tablespaces";
        folder.name = "表空间";
        QTreeWidgetItem item;
        setNode(item, folder);
        QMenu createMenu;
        nav->populateContextMenu(&createMenu, &item);
        auto* create = createMenu.actions().value(0);
        QVERIFY(create);
        QCOMPARE(create->text(), QString("新建表空间"));

        bool createdPreview = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = window.findChild<QDialog*>("tablespaceDialog");
            if (!dialog) return;
            const auto close = qScopeGuard([&] { dialog->reject(); });
            auto* run = dialog->findChild<QPushButton*>("executeNamespaceCreate");
            auto* name = dialog->findChild<QLineEdit*>("tablespaceName");
            auto* path = dialog->findChild<QLineEdit*>("tablespaceLocation");
            auto* sql = dialog->findChild<QPlainTextEdit*>("tablespaceSqlPreview");
            QVERIFY(run && name && path && sql);
            QVERIFY(!run->isEnabled());
            name->setText("owned_space");
            QVERIFY(!run->isEnabled());
            path->setText("/server/owned_space");
            QVERIFY(run->isEnabled());
            QVERIFY(sql->toPlainText().contains("LOCATION E'/server/owned_space'"));
            createdPreview = true;
        });
        create->trigger();
        QVERIFY(createdPreview);

        CatalogNode space;
        space.kind = "tablespace";
        space.object = space.name = "owned_space";
        space.expandable = false;
        setNode(item, space);
        QMenu manageMenu;
        nav->populateContextMenu(&manageMenu, &item);
        QMenu* submenu = nullptr;
        for (auto* menuAction : manageMenu.actions())
            if (menuAction->text() == "管理表空间") submenu = menuAction->menu();
        QVERIFY(submenu);
        auto* drop = submenu->actions().last();
        QCOMPARE(drop->text(), QString("删除表空间"));
        bool dropVerified = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = window.findChild<QDialog*>("tablespaceDialog");
            if (!dialog) return;
            const auto close = qScopeGuard([&] { dialog->reject(); });
            auto* run = dialog->findChild<QPushButton*>("executeNamespaceDrop");
            auto* name = dialog->findChild<QLineEdit*>("confirmNamespaceDrop");
            QVERIFY(run && name);
            QVERIFY(!run->isEnabled());
            name->setText("OWNED_SPACE");
            QVERIFY(!run->isEnabled());
            name->setText("owned_space");
            QVERIFY(run->isEnabled());
            dropVerified = true;
        });
        drop->trigger();
        QVERIFY(dropVerified);

        space.object = "pg_default";
        setNode(item, space);
        QMenu protectedMenu;
        nav->populateContextMenu(&protectedMenu, &item);
        for (auto* action : protectedMenu.actions())
            QVERIFY(action->text() != "管理表空间");
    }

    void mongoDatabaseAndCqlIndexForms() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile mongo;
        mongo.id = "owned-mongo-ui";
        mongo.name = "Owned MongoDB";
        mongo.driver = DatabaseKind::MongoDb;
        mongo.host = "127.0.0.1";
        mongo.port = 1;
        mongo.tls = false;
        mongo.credentialSource = CredentialSource::Passwordless;
        auto cql = mongo;
        cql.id = "owned-cql-ui";
        cql.name = "Owned Cassandra";
        cql.driver = DatabaseKind::Cassandra;
        ProfileStore(localStorePath(directory.path())).save({mongo, cql});
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* nav = window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(nav);
        const auto setNode = [](QTreeWidgetItem& item, const ConnectionProfile& profile, const CatalogNode& node) {
            item.setData(0, Qt::UserRole, profile.id);
            item.setData(0, Qt::UserRole+2, QVariant::fromValue(node));
        };
        QTreeWidgetItem item;
        CatalogNode node;
        node.kind = "connection";
        setNode(item, mongo, node);
        QMenu createMenu;
        nav->populateContextMenu(&createMenu, &item);
        auto* create = createMenu.findChild<QAction*>("contextNewDatabase");
        QVERIFY(create && create->isEnabled());
        bool mongoPreview = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([&] { dialog->reject(); });
            QCOMPARE(dialog->objectName(), QString("namespaceDialog"));
            auto* database = dialog->findChild<QLineEdit*>("namespaceName");
            auto* collection = dialog->findChild<QLineEdit*>("mongoFirstCollection");
            auto* sql = dialog->findChild<QPlainTextEdit*>("namespaceSqlPreview");
            auto* apply = dialog->findChild<QPushButton*>("executeNamespaceCreate");
            QVERIFY(database && collection && sql && apply);
            database->setText("owned_db");
            QVERIFY(!apply->isEnabled());
            collection->setText("owned_items");
            QVERIFY(apply->isEnabled());
            QVERIFY(sql->toPlainText().contains("owned_items"));
            mongoPreview = true;
        });
        create->trigger();
        QVERIFY(mongoPreview);

        node.kind = "index";
        node.schema = "owned_keyspace";
        node.object = "items";
        node.name = node.key = "OwnedIndex";
        setNode(item, cql, node);
        QMenu dropMenu;
        nav->populateContextMenu(&dropMenu, &item);
        auto* drop = dropMenu.findChild<QAction*>("contextDropCqlIndex");
        QVERIFY(drop && drop->isEnabled());
        bool dropPreview = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([&] { dialog->reject(); });
            QCOMPARE(dialog->objectName(), QString("cqlIndexDialog"));
            auto* name = dialog->findChild<QLineEdit*>("confirmNamespaceDrop");
            auto* sql = dialog->findChild<QPlainTextEdit*>("cqlIndexPreview");
            auto* apply = dialog->findChild<QPushButton*>("executeNamespaceDrop");
            QVERIFY(name && sql && apply);
            QVERIFY(!apply->isEnabled());
            name->setText("ownedindex");
            QVERIFY(!apply->isEnabled());
            name->setText("OwnedIndex");
            QVERIFY(apply->isEnabled());
            QVERIFY(sql->toPlainText().contains("DROP INDEX \"owned_keyspace\".\"OwnedIndex\""));
            dropPreview = true;
        });
        drop->trigger();
        QVERIFY(dropPreview);

        node.schema = "system_schema";
        setNode(item, cql, node);
        QMenu systemMenu;
        nav->populateContextMenu(&systemMenu, &item);
        QVERIFY(!systemMenu.findChild<QAction*>("contextDropCqlIndex"));
    }

    void mongoObjectPropertiesKeepOrderedJson() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MongoDb;
        CatalogNode node;
        node.kind = "index";
        node.name = "owned_index";
        ui::ObjectDetailsDialog dialog(profile, node, nullptr);
        dialog.show();
        auto* tabs = dialog.findChild<QTabWidget*>();
        QVERIFY(tabs);
        QCOMPARE(tabs->tabText(1), QString("目录 JSON"));
        tabs->setCurrentIndex(1);
        CatalogObjectDetails details;
        details.sql = R"({"key":{"z":1,"a":-1},"name":"owned_index"})";
        dialog.showDetails(details);
        auto* copy = dialog.findChild<QToolButton*>("copySqlPreview");
        auto* format = dialog.findChild<QToolButton*>("formatSqlPreview");
        QVERIFY(copy && copy->isEnabled());
        QVERIFY(format && !format->isVisible() && !format->isEnabled());
        QCOMPARE(copy->text(), QString("复制 JSON"));
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), details.sql);
    }

    void ownedSequenceParameterMenuLifecycle() {
        using namespace quesail;
        const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if(jar.isEmpty()) QSKIP("Select an official H2 JAR for an owned temporary UI database");
        QTemporaryDir own;QVERIFY(own.isValid());
        ConnectionProfile p;p.id="owned-sequence-form-ui";p.name="Owned sequence form";p.driver=DatabaseKind::H2Legacy;
        p.user="sa";p.tls=false;p.database="owned_sequences";p.credentialSource=CredentialSource::Passwordless;
        p.jdbcDriverJar=jar;p.jdbcDriverClass="org.h2.Driver";p.jdbcConnectionUrl="jdbc:h2:"+own.filePath("database");
        CatalogNode n;n.kind="sequence";n.database=p.database;n.schema="PUBLIC";n.object=n.name="OWNED_SEQUENCE";
        auto seeded=applySequenceChanges(p,{},n,sequenceTemplate(p,n),false,cancellation());QVERIFY2(seeded.applied,qPrintable(seeded.error));
        ProfileStore(localStorePath(own.path())).save({p});
        MainWindow window(withSqliteFixture(own.path()));window.resize(1300,800);window.show();
        auto* nav=window.findChild<NavigationPane*>("navigationPane");auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(nav && tree && tabs);
        QTreeWidgetItem* root=nullptr;
        for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==p.id)root=tree->topLevelItem(i);
        QVERIFY(root);root->setExpanded(true);root->setData(0,Qt::UserRole+3,true);
        auto add=[&](CatalogNode node){auto* item=new QTreeWidgetItem(root,{node.name});item->setData(0,Qt::UserRole,p.id);item->setData(0,Qt::UserRole+2,QVariant::fromValue(node));return item;};
        auto* item=add(n);
        QMenu sourceMenu;nav->populateContextMenu(&sourceMenu,item);
        QAction* edit=nullptr;
        for(auto* a:sourceMenu.actions())if(a->text()=="编辑定义")edit=a;
        QVERIFY(edit);edit->trigger();
        auto* source=qobject_cast<SourcePane*>(tabs->currentWidget());QVERIFY(source);QTRY_VERIFY_WITH_TIMEOUT(source->loaded,10000);
        const QString draft="ALTER SEQUENCE PUBLIC.OWNED_SEQUENCE INCREMENT BY 3;";
        source->editor->setPlainText(draft);QVERIFY(source->dirty());
        bool submitted=false;QString displayed;
        QElapsedTimer elapsed;elapsed.start();
        QTimer act;
        connect(&act,&QTimer::timeout,&act,[&]{
            if(auto* dialog=qobject_cast<SequenceDialog*>(QApplication::activeModalWidget())) {
                if(elapsed.elapsed()>15000){dialog->reject();return;}
                if(submitted)return;
                auto* inc=dialog->findChild<QLineEdit*>("sequenceParameter_increment");
                if(!inc || !inc->isEnabled())return;
                inc->setText("7");displayed=dialog->previewSql();
                auto* run=dialog->findChild<QPushButton*>("executeSequenceParameters");
                if(!run->isEnabled())return;
                submitted=true;run->click();
            }
        });act.start(10);
        QMenu formMenu;nav->populateContextMenu(&formMenu,item);QAction* visual=nullptr;
        for(auto* a:formMenu.actions())if(a->objectName()=="contextEditSequence")visual=a;
        QVERIFY(visual);visual->trigger();act.stop();
        QVERIFY(submitted);QVERIFY(displayed.contains("INCREMENT BY 7"));QVERIFY(!displayed.contains("START"));
        QCOMPARE(source->editor->toPlainText(),draft);QVERIFY(source->dirty());QVERIFY(source->needsReload);QVERIFY(!source->save->isEnabled());
        {
            auto db=connectDatabase(p);const auto after=readSequenceDefinition(*db,p,n,cancellation());
            QCOMPARE(after.creationContext["parameters"].toObject()["increment"].toString(),QString("7"));
            auto next=db->execute("SELECT NEXT VALUE FOR PUBLIC.OWNED_SEQUENCE",{},cancellation());QVERIFY(next.error.isEmpty());
            QCOMPARE(next.rows.front().front().toString(),QString("1"));
        }
    }
    void sequenceEditorPreservesAlterDraftAndCreateDefinition() {
        using namespace quesail;
        ConnectionProfile profile;profile.driver=DatabaseKind::PostgreSQL;profile.id="owned-sequence-ui";
        CatalogNode n;n.kind="sequence";n.schema="public";n.object=n.name="owned_sequence";
        SourceDefinition definition;definition.node=n;definition.exists=true;
        definition.sql="CREATE SEQUENCE public.owned_sequence START WITH 1 INCREMENT BY 1;";
        definition.creationContext={{"editSql","ALTER SEQUENCE public.owned_sequence INCREMENT BY 1;"}};
        SourcePane pane(profile,n,true);pane.acceptDefinition(definition);
        QCOMPARE(pane.editor->toPlainText(),sequenceEditSql(definition));QVERIFY(!pane.dirty());QVERIFY(!pane.save->isEnabled());
        QVERIFY(!pane.editor->toPlainText().contains("START WITH"));
        pane.editor->setPlainText("ALTER SEQUENCE public.owned_sequence INCREMENT BY 3;");
        QVERIFY(pane.dirty());QVERIFY(pane.save->isEnabled());
        SourcePane restored(profile,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
        QCOMPARE(restored.baseline.sql,definition.sql);
        profile.readOnly=true;SourcePane readonly(profile,n,true);readonly.acceptDefinition(definition);
        readonly.editor->setPlainText("ALTER SEQUENCE public.owned_sequence INCREMENT BY 3;");QVERIFY(!readonly.save->isEnabled());
        profile.readOnly=false;profile.driver=DatabaseKind::DuckDb;SourcePane immutable(profile,n,true);immutable.acceptDefinition(definition);
        QVERIFY(immutable.editor->isReadOnly());QVERIFY(!immutable.save->isEnabled());
        profile.driver=DatabaseKind::SQLServer;profile.version=DatabaseVersion::SQLServer2008;
        SourcePane unavailable(profile,n,false);unavailable.restoreState(pane.sessionState());
        QCOMPARE(unavailable.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(unavailable.editor->isReadOnly());QVERIFY(!unavailable.save->isEnabled());
        profile.driver=DatabaseKind::PolarDbX;profile.version=DatabaseVersion::Auto;
        definition.creationContext["alterSupported"]=false;
        SourcePane timed(profile,n,true);timed.acceptDefinition(definition);
        QVERIFY(timed.editor->isReadOnly());QVERIFY(!timed.save->isEnabled());
        SourcePane timedRestored(profile,n,true);timedRestored.restoreState(timed.sessionState());
        QVERIFY(timedRestored.editor->isReadOnly());QVERIFY(!timedRestored.save->isEnabled());
    }
    void sequenceObjectListSupportsCreateDeleteAndReadOnlyEngines() {
        using namespace quesail;
        CatalogNode folder;folder.kind="sequences";folder.schema="main";folder.name="序列";
        CatalogNode n=folder;n.kind="sequence";n.name=n.object="owned_sequence";n.expandable=false;
        ConnectionProfile profile;profile.id="owned-sequences";profile.driver=DatabaseKind::DuckDb;
        ObjectsPane pane;pane.setContext(profile,folder);pane.setNodes({n},true);pane.show();
        auto* create=pane.findChild<QToolButton*>("newBrowserObject");QVERIFY(create);QVERIFY(create->isEnabled());QCOMPARE(create->text(),"新建序列");
        auto* grid=pane.findChild<QTableView*>();QVERIFY(grid);grid->selectRow(0);
        auto* remove=pane.findChild<QToolButton*>("deleteBrowserObject");QVERIFY(remove);QVERIFY(remove->isEnabled());
        QVERIFY(pane.definitionOnly());
        profile.readOnly=true;pane.setContext(profile,folder);QVERIFY(!create->isEnabled());QVERIFY(!remove->isEnabled());
    }
    void redisNavigationOpensIndependentLogicalDatabases() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_LOGICAL_DB_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 多库实例");

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "redis-logical-databases";
        profile.name = "Redis 测试连接";
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "8";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        {
            auto seed = profile;
            seed.database = "0";
            auto zero = connectDatabase(seed);
            QVERIFY(zero->execute("SET nav:zero one", {}, cancellation()).error.isEmpty());
            auto eight = connectDatabase(profile);
            QVERIFY(eight->execute("SET nav:eight '{\"ready\":true}'", {}, cancellation()).error.isEmpty());
            QVERIFY(eight->execute("SET nav:second second", {}, cancellation()).error.isEmpty());
            QVERIFY(eight->execute("SET nav:third third", {}, cancellation()).error.isEmpty());
        }
        ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        QVERIFY(navigation && tree && tabs);
        auto *root = navigation->connectionItem(profile.id);
        QVERIFY(root);
        navigation->openConnection(root);
        QTRY_COMPARE(root->childCount(), 21);
        QCOMPARE(root->child(20)->text(0), QString("用户与权限"));
        QCOMPARE(root->child(0)->text(0), QString("db0"));
        QCOMPARE(root->child(2)->text(0), QString("db2"));
        QCOMPARE(root->child(10)->text(0), QString("db10"));
        QCOMPARE(root->child(19)->text(0), QString("db19"));
        QCOMPARE(root->child(0)->data(0, Qt::AccessibleDescriptionRole).toString(), QString("1"));
        QVERIFY(root->child(1)->data(0, Qt::AccessibleDescriptionRole).toString().isEmpty());

        auto *zero = root->child(0);
        tree->itemDoubleClicked(zero, 0);
        auto *zeroBrowser = dynamic_cast<RedisBrowserPane *>(tabs->currentWidget());
        QVERIFY(zeroBrowser);
        QCOMPARE(zeroBrowser->database, QString("0"));
        QVERIFY(zero->isExpanded());
        QCOMPARE(zero->childCount(), 1);
        QCOMPARE(zero->child(0)->text(0), QString("查询"));

        auto *eight = root->child(8);
        tree->itemDoubleClicked(eight, 0);
        auto *eightBrowser = dynamic_cast<RedisBrowserPane *>(tabs->currentWidget());
        QVERIFY(eightBrowser && eightBrowser != zeroBrowser);
        QCOMPARE(eightBrowser->database, QString("8"));
        auto *zeroKeys = zeroBrowser->findChild<QTreeWidget *>("redisKeyResults");
        auto *eightKeys = eightBrowser->findChild<QTreeWidget *>("redisKeyResults");
        QVERIFY(zeroKeys && eightKeys);
        QTRY_COMPARE(zeroKeys->findItems("nav:zero", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        QTRY_COMPARE(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        QVERIFY(zeroKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
        QCOMPARE(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).first()->text(1), QString("STRING"));

        auto *json = eightBrowser->findChild<QToolButton *>("redisFormatJson");
        QVERIFY(json);
        eightKeys->setCurrentItem(eightKeys->findItems("nav:eight", Qt::MatchExactly | Qt::MatchRecursive).first());
        QTRY_VERIFY(json->isVisible());
        json->click();
        if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_NAVIGATION_SCREENSHOT"))
            QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_REDIS_NAVIGATION_SCREENSHOT")));
        tree->itemDoubleClicked(eight->child(0), 0);
        auto *query = dynamic_cast<RedisConsolePane *>(tabs->currentWidget());
        QVERIFY(query);
        QCOMPARE(query->database, QString("8"));
        QCOMPARE(tabs->tabText(tabs->currentIndex()), QString("db8 · 命令行"));
        QVERIFY(!query->findChild<SqlEditor *>());
        auto *standalone = query->findChild<QLineEdit *>("redisInlineInput");
        auto *standaloneOutput = query->findChild<QPlainTextEdit *>("redisInlineConsole");
        auto *standaloneRun = query->findChild<QAbstractButton *>("redisInlineRun");
        QVERIFY(standalone && standaloneOutput && standaloneRun);
        standalone->setText("PING");
        standaloneRun->click();
        QTRY_VERIFY(standaloneOutput->toPlainText().contains("PONG"));
        if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_CONSOLE_SCREENSHOT"))
            QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_REDIS_CONSOLE_SCREENSHOT")));
        QTest::keyClick(standalone, Qt::Key_Up);
        QCOMPARE(standalone->text(), QString("PING"));
        standalone->setText("GET nav:eight");
        QCOMPARE(query->sessionState()["commandDraft"].toString(), QString("GET nav:eight"));
        standalone->setText("AUTH private");
        QVERIFY(query->sessionState()["commandDraft"].toString().isEmpty());
        tabs->setCurrentWidget(eightBrowser);
        auto *detail = eightBrowser->findChild<QTableView *>("redisKeyDetails");
        QVERIFY(detail);
        QSignalSpy resets(detail->model(), &QAbstractItemModel::modelReset);
        const auto keyItem = [eightKeys](const QString &name) {
            return eightKeys->findItems(name, Qt::MatchExactly | Qt::MatchRecursive).value(0);
        };
        QVERIFY(keyItem("nav:second") && keyItem("nav:third"));
        eightKeys->setCurrentItem(keyItem("nav:second"));
        eightKeys->setCurrentItem(keyItem("nav:third"));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(detail->model()->index(0, 0).data().toString(), QString("{\"ready\":true}"));
        QTRY_COMPARE(detail->model()->index(0, 0).data().toString(), QString("third"));
        QCOMPARE(resets.size(), 1);

        auto *work = eightBrowser->findChild<QTabWidget *>("redisWorkspaceTools");
        QVERIFY(work);
        QCOMPARE(work->count(), 4);
        work->setCurrentIndex(1);
        auto *input = work->findChild<QLineEdit *>("redisInlineInput");
        auto *output = work->findChild<QPlainTextEdit *>("redisInlineConsole");
        auto *prompt = work->findChild<QLabel *>("redisInlinePrompt");
        auto *hint = work->findChild<QLabel *>("redisInlineHint");
        auto *popup = work->findChild<QListWidget *>("redisInlineSuggestions");
        QVERIFY(input);
        QVERIFY(output);
        QVERIFY(prompt);
        QVERIFY(hint);
        QVERIFY(popup);
        window.activateWindow();
        input->setFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasFocus(), 3000);
        auto *completion = input->findChild<SqlCompletionController *>();
        QVERIFY(completion);
        QSignalSpy ready(completion, &SqlCompletionController::ready);
        QTest::keyClicks(input, "GET nav:e");
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 4000);
        const auto offered = qvariant_cast<EditorCompletionResult>(ready.last().first());
        QCOMPARE(offered.status, QString("GET key"));
        QCOMPARE(offered.items.size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible(), 4000);
        QTRY_COMPARE(hint->text(), QString("GET key"));
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(input->text().trimmed(), QString("GET \"nav:eight\""));
        auto *run = work->findChild<QAbstractButton *>("redisInlineRun");
        QVERIFY(run);
        run->click();
        QTRY_VERIFY(output->toPlainText().contains("{\"ready\":true}"));
        input->setFocus();
        QTest::keyClicks(input, "SELE");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentItem()->text(), QString("SELECT"));
        QTest::keyClick(input, Qt::Key_Return);
        QCOMPARE(input->text().trimmed(), QString("SELECT"));
        QTest::keyClicks(input, "0");
        run->click();
        QTRY_VERIFY(output->toPlainText().contains("固定在当前逻辑库 db8"));
        QCOMPARE(prompt->text(), QString("db8>"));
        QCOMPARE(eightBrowser->database, QString("8"));
        for (const auto &command : {QStringLiteral("FLUSHDB"), QStringLiteral("fLuShAlL aSyNc")}) {
            input->setText(command);
            bool prompted = false;
            bool defaultedToCancel = false;
            QString message;
            QTimer::singleShot(0, &window, [&] {
                auto *dialog = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget());
                if (!dialog) return;
                prompted = true;
                message = dialog->text();
                auto *cancel = dialog->button(QMessageBox::Cancel);
                defaultedToCancel = cancel->isDefault();
                cancel->click();
            });
            run->click();
            QVERIFY(prompted);
            QVERIFY(defaultedToCancel);
            QVERIFY(message.contains(command.section(' ', 0, 0).toUpper()));
            QVERIFY(message.contains(command == "FLUSHDB" ? "db8" : "所有逻辑库"));
            QVERIFY(output->toPlainText().contains("已取消清库"));
        }
        input->setText("EXISTS nav:eight");
        run->click();
        QTRY_VERIFY(output->toPlainText().trimmed().endsWith("\n1"));

        work->setCurrentIndex(2);
        auto *pubConnect = work->findChild<QAbstractButton *>("redisPubConnect");
        auto *pubStatus = work->findChild<QLabel *>("redisPubStatus");
        auto *pubChannel = work->findChild<QLineEdit *>("redisPubChannel");
        auto *subscribe = work->findChild<QAbstractButton *>("redisSubscribe");
        auto *publishChannel = work->findChild<QLineEdit *>("redisPublishChannel");
        auto *publishMessage = work->findChild<QLineEdit *>("redisPublishMessage");
        auto *publish = work->findChild<QAbstractButton *>("redisPublish");
        auto *messages = work->findChild<QTableView *>("redisMessageResults");
        QVERIFY(pubConnect && pubStatus && pubChannel && subscribe && publishChannel && publishMessage && publish && messages);
        pubConnect->click();
        QTRY_COMPARE(pubStatus->text(), QString("已连接"));
        pubChannel->setText("nav:workspace-test");
        subscribe->click();
        QTRY_COMPARE(pubStatus->text(), QString("已订阅"));
        publishChannel->setText(pubChannel->text());
        publishMessage->setText("owned-message");
        publish->click();
        QTRY_COMPARE(messages->model()->index(0, 3).data().toString(), QString("owned-message"));
        pubConnect->click();
        QCOMPARE(pubStatus->text(), QString("未连接"));

        work->setCurrentIndex(3);
        auto *slow = work->findChild<QAbstractButton *>("redisLoadSlowLog");
        auto *slowRows = work->findChild<QTableView *>("redisSlowLogResults");
        QVERIFY(slow && slowRows);
        slow->click();
        QTRY_COMPARE(slowRows->model()->columnCount(), 6);
        QVERIFY(slowRows->model()->rowCount() > 0);
    }

    void redisValueFormatsUseOriginalBytes() {
        using namespace quesail::ui;
        const auto data = QByteArray::fromHex("0080ff");
        const auto hex = formatRedisValue(data, RedisDecoding::None, RedisValueFormat::Hex);
        QVERIFY(hex.error.isEmpty());
        QVERIFY(hex.text.contains("00 80 ff"));
        const auto base64 = formatRedisValue(data, RedisDecoding::None, RedisValueFormat::Base64);
        QCOMPARE(base64.text, QString("AID/"));
        const auto packed = formatRedisValue(QByteArray::fromHex("81a17801"), RedisDecoding::MessagePack,
                                             RedisValueFormat::Json);
        QVERIFY(packed.error.isEmpty());
        QVERIFY(packed.text.contains("\"x\": 1"));
        const auto javaJson = formatRedisValue(
            QByteArray::fromHex("efbbbf") + "{\"number\":9223372036854775807L,\"label\":\"8L\",\"items\":[-2L]}",
            RedisDecoding::None, RedisValueFormat::Json);
        QVERIFY2(javaJson.error.isEmpty(), qPrintable(javaJson.error));
        QVERIFY(javaJson.text.contains("\"number\": 9223372036854775807"));
        QVERIFY(javaJson.text.contains("\"label\": \"8L\""));
        QVERIFY(javaJson.text.contains("-2"));
        const auto nestedJson = formatRedisValue("\"{\\\"value\\\":1}\"", RedisDecoding::None, RedisValueFormat::Json);
        QVERIFY(nestedJson.text.contains("\"value\": 1"));
        QVERIFY(!formatRedisValue("{\"value\":trueL}", RedisDecoding::None, RedisValueFormat::Json).error.isEmpty());
        if (redisCompressionAvailable()) {
            const auto compressed = QByteArray::fromHex("789cab564a54b232ac0500082a0209");
            QCOMPARE(formatRedisValue(compressed, RedisDecoding::Zlib, RedisValueFormat::Utf8).text,
                     QString("{\"a\":1}"));
        }
        QCOMPARE(formatRedisValue("a:1:{i:0;s:1:\"x\";}", RedisDecoding::PhpSerialize, RedisValueFormat::Utf8).text,
                 QString("[\"x\"]"));
        QCOMPARE(formatRedisValue(QByteArray::fromHex("80044b012e"), RedisDecoding::Pickle, RedisValueFormat::Utf8).text,
                 QString("1"));
        QCOMPARE(formatRedisValue(QByteArray::fromHex("aced000574000161"), RedisDecoding::JavaSerialized, RedisValueFormat::Utf8).text,
                 QString("\"a\""));
        QVERIFY(!formatRedisValue("<!DOCTYPE x><x/>", RedisDecoding::None, RedisValueFormat::Xml).error.isEmpty());
        QVERIFY(!formatRedisValue("not gzip", RedisDecoding::Gzip, RedisValueFormat::Utf8).error.isEmpty());
    }

    void redisP0BrowserScansAndPreviewsOwnedKeys() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P0_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P0 测试实例");
        ConnectionProfile profile;
        profile.id = "redis-p0-ui";
        profile.name = "Redis 测试连接";
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "5";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto database = connectDatabase(profile);
        const auto seed = database->execute("SET view:p0:json '{\"ready\":true}'", {}, cancellation());
        QVERIFY2(seed.error.isEmpty(), qPrintable(seed.error));
        QueryService service;
        RedisBrowserPane pane(profile, service, [profile] { return std::optional{profile}; }, [](QVector<QByteArray>) {}, nullptr);
        pane.resize(1050, 620);
        pane.show();

        auto *pattern = pane.findChild<QLineEdit *>("redisKeyPattern");
        auto *tree = pane.findChild<QTreeWidget *>("redisKeyResults");
        auto *results = pane.findChild<QTableView *>("redisKeyDetails");
        auto *json = pane.findChild<QToolButton *>("redisFormatJson");
        auto *toggle = pane.findChild<QCheckBox *>("redisPrefixTree");
        QVERIFY(pattern && tree && results && json && toggle);

        pattern->setText("view:p0:*");
        pane.startScan();
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 1, 6000);
        auto *item = tree->topLevelItem(0);
        QCOMPARE(item->text(0), QString("view:p0:json"));
        tree->setCurrentItem(item);
        QTRY_COMPARE_WITH_TIMEOUT(results->model()->rowCount(), 1, 6000);
        QCOMPARE(results->model()->index(0, 0).data().toString(), QString("{\"ready\":true}"));
        QVERIFY(json->isVisible());
        toggle->setChecked(true);
        QCOMPARE(tree->topLevelItem(0)->text(0), QString("view:"));
        QCOMPARE(tree->topLevelItem(0)->child(0)->text(0), QString("p0:"));
        QCOMPARE(pane.sessionState()["pattern"].toString(), QString("view:p0:*"));

        QVERIFY(database->execute("SET view:other:keep 1", {}, cancellation()).error.isEmpty());
        pattern->setText("view:*");
        pane.startScan();
        QTRY_COMPARE(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        auto *root = tree->topLevelItem(0);
        root->setExpanded(true);
        auto *prefix = tree->findItems("p0:", Qt::MatchExactly | Qt::MatchRecursive).value(0);
        QVERIFY(prefix && !prefix->icon(3).isNull() && !prefix->icon(4).isNull());
        QVERIFY(database->execute("DEL view:p0:json", {}, cancellation()).error.isEmpty());
        QVERIFY(database->execute("SET view:p0:fresh 1", {}, cancellation()).error.isEmpty());
        const auto hit = [&](int column) {
            const auto rootIndex = tree->model()->index(0, 0);
            const auto prefixIndex = tree->model()->index(root->indexOfChild(prefix), column, rootIndex);
            return tree->visualRect(prefixIndex).center();
        };
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit(4));
        QTRY_COMPARE(tree->findItems("fresh", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        QCOMPARE(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        QVERIFY(tree->findItems("json", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
        root = tree->topLevelItem(0);
        prefix = tree->findItems("p0:", Qt::MatchExactly | Qt::MatchRecursive).value(0);
        QVERIFY(root && prefix && root->isExpanded());
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, hit(3));
        QTRY_COMPARE(pattern->text(), QString("view:p0:*"));
        QTRY_COMPARE(tree->findItems("fresh", Qt::MatchExactly | Qt::MatchRecursive).size(), 1);
        QVERIFY(tree->findItems("other:", Qt::MatchExactly | Qt::MatchRecursive).isEmpty());
        if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_P0_SCREENSHOT"))
            QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_REDIS_P0_SCREENSHOT")));
        pane.disconnect();
    }

    void redisP23ToolsOwnedDiagnosticsAndBackup() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P123_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis P1–P3 实例");
        ConnectionProfile profile;
        profile.id = "redis-p123-tools-ui";
        profile.name = "测试工具";
        profile.driver = DatabaseKind::Redis;
        profile.tls = false;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "7";
        auto db = connectDatabase(profile);
        QVERIFY(db->execute("SET ui:p123:backup fixture-value PX 90000", {}, cancellation()).error.isEmpty());

        QueryService service;
        QWidget parent;
        parent.show();
        openRedisTools(&parent, service, profile.id, profile.name, profile.database, false,
                       {"ui:p123:backup"}, [profile] { return std::optional{profile}; });
        auto *dialog = parent.findChild<QDialog *>("redisTools");
        QVERIFY(dialog);
        auto *tabs = dialog->findChild<QTabWidget *>("redisToolsTabs");
        auto *results = dialog->findChild<QTableView *>("redisToolsResults");
        QVERIFY(tabs && results);
        auto findButton = [dialog](const QString &name) {
            auto *button = dialog->findChild<QAbstractButton *>(name);
            Q_ASSERT(button);
            return button;
        };
        findButton("redisMetrics")->click();
        QTRY_VERIFY(results->model()->rowCount() > 5);

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto path = directory.filePath("backup.json");
        tabs->setCurrentIndex(1);
        QTimer answer;
        bool previewed = false;
        int fileDialogs = 0;
        QPointer<QWidget> lastModal;
        QElapsedTimer modalAge;
        connect(&answer, &QTimer::timeout, this, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (modal != lastModal) {
                lastModal = modal;
                modalAge.start();
                if (qobject_cast<QFileDialog *>(modal)) ++fileDialogs;
            }
            if (modal && modalAge.elapsed() > 4000) {
                modal->close();
            } else if (auto *file = qobject_cast<QFileDialog *>(modal)) {
                const QFileInfo selected(path);
                if (file->directory() != selected.dir()) file->setDirectory(selected.absolutePath());
                file->selectFile(selected.fileName());
                QMetaObject::invokeMethod(file, "accept");
            } else if (modal && modal->windowTitle() == "预览 Redis 导入") {
                previewed = true;
                auto *buttons = modal->findChild<QDialogButtonBox *>();
                buttons->button(QDialogButtonBox::Apply)->click();
            }
        });
        answer.start(20);
        findButton("redisExportJson")->click();
        QCOMPARE(fileDialogs, 1);
        QTRY_VERIFY(QFile::exists(path));
        QVERIFY(db->execute("DEL ui:p123:backup", {}, cancellation()).error.isEmpty());
        findButton("redisImportJson")->click();
        QTRY_VERIFY(previewed);
        QTRY_COMPARE(results->model()->index(0, 1).data().toString(), QString("已应用"));
        const auto restored = db->redisPreview("ui:p123:backup", {}, cancellation());
        QCOMPARE(restored.rows.first().first().toString(), QString("fixture-value"));
        QVERIFY(restored.redisTtlMs && *restored.redisTtlMs > 0);

        const auto rdb = qEnvironmentVariable("QUESAIL_TEST_REDIS_RDB_PATH");
        if (!rdb.isEmpty()) {
            QVERIFY(db->execute("DEL rdb:fixture", {}, cancellation()).error.isEmpty());
            path = rdb;
            previewed = false;
            findButton("redisRestoreRdb")->click();
            QTRY_VERIFY_WITH_TIMEOUT(previewed, 10000);
            QTRY_COMPARE(results->model()->index(0, 1).data().toString(), QString("已应用"));
            QCOMPARE(db->redisPreview("rdb:fixture", {}, cancellation()).rows.first().first().toString(),
                     QString("verification"));
        }

        answer.stop();
        dialog->close();
    }

    void redisRowDeleteTargetsClickedKeyAndPrefix() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_REDIS_P0_PORT");
        if (!port || !availableDrivers().contains(DatabaseKind::Redis)) QSKIP("需要临时 Redis 删除测试实例");
        ConnectionProfile profile;
        profile.id = "owned-redis-row-delete";
        profile.name = "Redis 删除测试";
        profile.driver = DatabaseKind::Redis;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = "5";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        for (const auto &key : QStringList{"delete:group:a", "delete:group:b", "delete:keep:x"})
            QVERIFY(db->execute("SET " + key + " owned", {}, token).error.isEmpty());

        QueryService service;
        RedisBrowserPane pane(profile, service, [profile] { return std::optional{profile}; }, [](QVector<QByteArray>) {}, nullptr);
        pane.resize(1050, 620);
        pane.show();
        auto *tree = pane.findChild<QTreeWidget *>("redisKeyResults");
        auto *pattern = pane.findChild<QLineEdit *>("redisKeyPattern");
        auto *treeMode = pane.findChild<QCheckBox *>("redisPrefixTree");
        auto *status = pane.findChild<QLabel *>("redisBrowserStatus");
        QVERIFY(tree && pattern && treeMode && status);
        pattern->setText("delete:*");
        pane.startScan();
        QTRY_COMPARE(tree->topLevelItemCount(), 3);
        const auto item = [&](const QString &label) {
            return tree->findItems(label, Qt::MatchExactly | Qt::MatchRecursive).value(0);
        };
        const auto exists = [&](const QString &key) {
            return db->execute("EXISTS " + key, {}, token).rows.value(0).value(1).toInt();
        };

        QTimer answer;
        QString scope;
        bool accept = false;
        qsizetype confirmations = 0;
        connect(&answer, &QTimer::timeout, &pane, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->windowTitle() != "确认删除 Redis 键") return;
            ++confirmations;
            for (auto *label : dialog->findChildren<QLabel *>())
                if (label->text().startsWith("删除范围为")) scope = label->text();
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            buttons->button(accept ? QDialogButtonBox::Apply : QDialogButtonBox::Cancel)->click();
        });
        answer.start(15);
        const auto clickAction = [&](const QModelIndex &index) {
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualRect(index).center());
        };
        auto *first = item("delete:group:a");
        auto *survivor = item("delete:keep:x");
        QVERIFY(first && survivor && !first->icon(5).isNull());
        tree->setCurrentItem(survivor);
        auto *details = pane.findChild<QTableView *>("redisKeyDetails");
        QVERIFY(details);
        QTRY_COMPARE(details->model()->index(0, 0).data().toString(), QString("owned"));
        clickAction(tree->model()->index(tree->indexOfTopLevelItem(first), 5));
        QTRY_COMPARE(confirmations, 1);
        QVERIFY(scope.contains("键 delete:group:a"));
        QCOMPARE(exists("delete:group:a"), 1);
        QCOMPARE(tree->currentItem(), survivor);

        accept = true;
        clickAction(tree->model()->index(tree->indexOfTopLevelItem(first), 5));
        QTRY_COMPARE(confirmations, 2);
        QTRY_VERIFY(status->text().contains("已删除 1 个 Redis 键"));
        QVERIFY(!item("delete:group:a") && item("delete:group:b") && item("delete:keep:x"));
        QCOMPARE(exists("delete:group:a"), 0);
        QCOMPARE(exists("delete:keep:x"), 1);

        treeMode->setChecked(true);
        auto *root = item("delete:");
        auto *folder = item("group:");
        QVERIFY(root && folder && !folder->icon(5).isNull());
        root->setExpanded(true);
        folder->setExpanded(true);
        const auto rootIndex = tree->model()->index(tree->indexOfTopLevelItem(root), 0);
        const auto folderRow = root->indexOfChild(folder);
        const auto folderIndex = tree->model()->index(folderRow, 0, rootIndex);
        const auto searchAction = tree->model()->index(folderRow, 3, rootIndex);
        const auto refreshAction = tree->model()->index(folderRow, 4, rootIndex);
        const auto deleteAction = tree->model()->index(folderRow, 5, rootIndex);
        const auto hasGlyph = [&](const QModelIndex &index) {
            const auto region = tree->visualRect(index).adjusted(2, 2, -2, -2);
            const auto image = tree->viewport()->grab(region).toImage();
            if (image.isNull()) return false;
            const auto background = image.pixel(0, 0);
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const auto pixel = image.pixel(x, y);
                    if (qAbs(qRed(pixel) - qRed(background)) > 48 ||
                        qAbs(qGreen(pixel) - qGreen(background)) > 48 ||
                        qAbs(qBlue(pixel) - qBlue(background)) > 48) return true;
                }
            }
            return false;
        };
        const QPoint blank(8, tree->viewport()->height() - 5);
        QTest::mouseMove(tree->viewport(), blank);
        QTRY_VERIFY(hasGlyph(searchAction) && !hasGlyph(refreshAction) && !hasGlyph(deleteAction));
        QTest::mouseMove(tree->viewport(), tree->visualRect(folderIndex).center());
        QTRY_VERIFY(hasGlyph(refreshAction) && hasGlyph(deleteAction));
        QTest::mouseMove(tree->viewport(), blank);
        QTRY_VERIFY(!hasGlyph(refreshAction) && !hasGlyph(deleteAction));
        QTest::mouseMove(tree->viewport(), tree->visualRect(folderIndex).center());
        if (!qEnvironmentVariableIsEmpty("QUESAIL_REDIS_ROW_DELETE_SCREENSHOT"))
            QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_REDIS_ROW_DELETE_SCREENSHOT")));
        clickAction(deleteAction);
        QTRY_COMPARE(confirmations, 3);
        QVERIFY(scope.contains("前缀 delete:group: 下已加载的 1 个键"));
        QTRY_VERIFY(!item("group:") && item("keep:"));
        QCOMPARE(exists("delete:group:b"), 0);
        QCOMPARE(exists("delete:keep:x"), 1);
        answer.stop();

        auto readOnly = profile;
        readOnly.id += "-readonly";
        readOnly.readOnly = true;
        RedisBrowserPane readOnlyPane(readOnly, service, [readOnly] { return std::optional{readOnly}; },
                                       [](QVector<QByteArray>) {}, nullptr);
        auto *readOnlyTree = readOnlyPane.findChild<QTreeWidget *>("redisKeyResults");
        QVERIFY(readOnlyTree && readOnlyTree->isColumnHidden(5));
    }

    void sshConnectionUsesDedicatedSettings() {
        using namespace quesail;
        QueryService service;
        ConnectionDialog dialog({}, false, {}, service, nullptr, true);
        dialog.show();
        auto* search = dialog.findChild<QLineEdit*>("connectionTypeSearch");
        QVERIFY(search);
        search->setText("SSH");
        auto* card = dialog.findChild<QToolButton*>("choose_ssh");
        QVERIFY(card && card->isVisible());
        QVERIFY(!card->icon().isNull());
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const auto retina = card->icon().pixmap(QSize(52, 52), 2.0);
        QCOMPARE(retina.size(), QSize(104, 104));
        QCOMPARE(retina.devicePixelRatio(), 2.0);
#endif
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_CARD_SCREENSHOT"))
            QVERIFY(card->grab().save(qEnvironmentVariable("QUESAIL_SSH_CARD_SCREENSHOT")));
        card->click();
        auto* next = dialog.findChild<QPushButton*>("connectionNext");
        QVERIFY(next && next->isEnabled());
        next->click();
        auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabText(0), QString("SSH"));
        QVERIFY(dialog.findChild<QLineEdit*>("connectionName")->isVisible());
        auto* host = dialog.findChild<QLineEdit*>("connection_sshHost");
        auto* user = dialog.findChild<QLineEdit*>("connection_sshUser");
        auto* port = dialog.findChild<QSpinBox*>("connection_sshPort");
        QVERIFY(host && user && port);
        host->setText("owned.example");
        user->setText("fixture");
        QCOMPARE(port->value(), 22);
        QVERIFY(!dialog.findChild<QWidget*>("connection_useSsh")->isVisible());
        QVERIFY(!dialog.findChild<QLineEdit*>("connectionPassword")->isVisible());
        const auto profile = dialog.profile();
        QCOMPARE(profile.driver, DatabaseKind::Ssh);
        QCOMPARE(profile.host, QString("owned.example"));
        QCOMPARE(profile.ssh.host, profile.host);
        QCOMPARE(profile.ssh.user, QString("fixture"));
        QCOMPARE(profile.port, 22);
        QVERIFY(profile.ssh.enabled);
        auto* auth = dialog.findChild<QComboBox*>("connection_sshAuthentication");
        auth->setCurrentIndex(int(SshAuthentication::Agent));
        QVERIFY(!dialog.findChild<QLineEdit*>("connection_sshPassword")->isVisible());
        const auto actions = nodeActions("connection", false, DatabaseKind::Ssh);
        QVERIFY(actions.contains(NodeAction::Connect));
        QVERIFY(!actions.contains(NodeAction::NewQuery));
        QVERIFY(!actions.contains(NodeAction::SearchDatabase));
        const SshSessionOptions defaults{73, 12, 45, true};
        dialog.setSshDefaults(defaults);
        auto *keepAlive = dialog.findChild<QSpinBox*>("connection_sshKeepAlive");
        auto *overrides = dialog.findChild<QCheckBox*>("connection_sshOverrideDefaults");
        auto *startup = dialog.findChild<QPlainTextEdit*>("connection_sshStartupCommand");
        auto *runStartup = dialog.findChild<QCheckBox*>("connection_sshRunStartupCommand");
        QVERIFY(keepAlive && overrides && startup && runStartup);
        QCOMPARE(keepAlive->value(), 73);
        QVERIFY(!keepAlive->isEnabled());
        QVERIFY(!dialog.profile().ssh.sessionOptions.has_value());
        overrides->setChecked(true);
        QVERIFY(keepAlive->isEnabled());
        keepAlive->setValue(0);
        startup->setPlainText("cd /var/log");
        runStartup->setChecked(true);
        const auto saved = dialog.profile();
        QVERIFY(saved.ssh.sessionOptions.has_value());
        QCOMPARE(saved.ssh.sessionOptions->keepAliveSeconds, 0);
        QCOMPARE(saved.ssh.sessionOptions->connectTimeout, 12);
        QCOMPARE(saved.ssh.startupCommand, QString("cd /var/log"));
        QVERIFY(saved.ssh.runStartupCommand);
        ConnectionProfile restored;
        restored.driver = DatabaseKind::Ssh;
        readConnectionOptions(restored, connectionOptionsJson(saved));
        QVERIFY(restored.ssh == saved.ssh);
        overrides->setChecked(false);
        QCOMPARE(keepAlive->value(), 73);
        QVERIFY(!dialog.profile().ssh.sessionOptions.has_value());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto preferences = loadApplicationSettings(dir.filePath("settings.json"));
        preferences.sshDefaults = defaults;
        preferences.sshCursorStyle = SshCursorStyle::Underline;
        preferences.sshCursorBlink = false;
        saveApplicationSettings(dir.filePath("settings.json"), preferences);
        const auto loaded = loadApplicationSettings(dir.filePath("settings.json"));
        QVERIFY(loaded.sshDefaults == defaults);
        QCOMPARE(loaded.sshCursorStyle, SshCursorStyle::Underline);
        QVERIFY(!loaded.sshCursorBlink);
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_FORM_SCREENSHOT"))
            QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_SSH_FORM_SCREENSHOT")));
    }

    void sshTerminalComposesChineseWithoutEditingScrollback() {
        SshTerminal terminal(nullptr);
        terminal.resize(660, 360);
        terminal.show();
        QByteArray input;
        terminal.setSender([&](QByteArray bytes) { input += bytes; });
        QVERIFY(terminal.isReadOnly());
        QVERIFY(terminal.testAttribute(Qt::WA_InputMethodEnabled));
        QVERIFY(terminal.inputMethodQuery(Qt::ImEnabled).toBool());
        terminal.output("fixture$ ");
        const auto before = terminal.toPlainText();
        const auto cursor = terminal.inputMethodQuery(Qt::ImCursorRectangle).toRect();
        QInputMethodEvent compose("zhongwen", {{QInputMethodEvent::Cursor, 8, 1, {}}});
        QCoreApplication::sendEvent(&terminal, &compose);
        QVERIFY(input.isEmpty());
        QCOMPARE(terminal.toPlainText(), before);
        QVERIFY(terminal.inputMethodQuery(Qt::ImCursorRectangle).toRect().x() > cursor.x());
        const auto chinese = QStringLiteral("中文输入");
        QInputMethodEvent commit;
        commit.setCommitString(chinese);
        QCoreApplication::sendEvent(&terminal, &commit);
        QCOMPARE(input, chinese.toUtf8());
        QCOMPARE(terminal.toPlainText(), before);
        terminal.output(input);
        QVERIFY(terminal.toPlainText().endsWith(chinese));
        terminal.setSender({});
        QVERIFY(!terminal.inputMethodQuery(Qt::ImEnabled).toBool());
    }

    void sshTerminalRendersAnsiAndHandlesBackspace() {
        SshTerminal terminal(nullptr);
        terminal.resize(630, 360);
        terminal.show();
        terminal.activateWindow();
        terminal.setFocus();
        QByteArray input;
        terminal.setSender([&](QByteArray bytes) { input += bytes; });
        auto* cursorBlink = terminal.findChild<QTimer*>("sshCursorBlink");
        QVERIFY(cursorBlink);
        if (QApplication::cursorFlashTime() > 0) {
            QSignalSpy tick(cursorBlink, &QTimer::timeout);
            QTRY_VERIFY_WITH_TIMEOUT(!tick.isEmpty(), 2500);
        }
        terminal.setCursorAppearance(SshCursorStyle::Block, false);
        QVERIFY(!cursorBlink->isActive());
        terminal.output("\x1b[");
        terminal.output("1;32mGreen\x1b[0m plain\r\n");
        const auto green = terminal.document()->find("Green");
        QCOMPARE(green.charFormat().foreground().color(), QColor("#277a47"));
        QCOMPARE(green.charFormat().fontWeight(), int(QFont::Bold));
        QVERIFY(!terminal.document()->find("plain").charFormat().hasProperty(QTextFormat::ForegroundBrush));
        terminal.output("draftX\bY\x1b[K");
        QCOMPARE(terminal.toPlainText(), QString("Green plain\ndraftY"));
        QTest::keyClick(&terminal, Qt::Key_Backspace);
        QCOMPARE(input, QByteArray(1, '\x7f'));
        terminal.output("\r\x1b[2Knew");
        QVERIFY(terminal.toPlainText().endsWith("\nnew"));
    }

    void sshTerminalReportsOnlyValidDirectoryHints() {
        SshTerminal terminal(nullptr);
        QList<QPair<QString, QString>> observed;
        terminal.directoryReported = [&](const QString &host, const QString &path) { observed.append({host, path}); };
        terminal.output("\x1b]7;file://example.test/spaced%20");
        terminal.output("dir/%E4%B8%AD%E6%96%87\x1b\\");
        QCOMPARE(observed.size(), 1);
        QCOMPARE(observed.first().first, QString("example.test"));
        QCOMPARE(observed.first().second, QString("/spaced dir/中文"));
        terminal.output("\x1b]7;https://example.test/ignored\a\x1b]7;file:///bad%00name\a");
        terminal.output("\x1b]7;file:///ignored?query\a\x1b]7;file://user@example.test/ignored\a");
        terminal.output(QByteArray("\x1b]7;file:///") + QByteArray(9000, 'x') + "\a");
        QCOMPARE(observed.size(), 1);
        terminal.output("\x1b]7;file:///tmp\a");
        QCOMPARE(observed.size(), 2);
        QCOMPARE(observed.last().second, QString("/tmp"));
        QByteArray input;
        terminal.setSender([&](QByteArray text) { input += text; });
        QVERIFY(!terminal.insertCommand("echo one\necho two", false));
        QVERIFY(input.isEmpty());
        QVERIFY(terminal.insertCommand("printf 你好", false));
        QCOMPARE(input, QString("printf 你好").toUtf8());
    }

    void sshP1RestoresTwoHostsWithoutAutomaticLogin() {
        using namespace quesail;
        if (!sshAvailable()) QSKIP("此构建未包含 SSH");
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        ConnectionProfile first, second;
        first.id = "ssh-p1-alpha";
        first.name = "首个主机";
        first.driver = DatabaseKind::Ssh;
        first.ssh.enabled = true;
        first.ssh.host = "127.0.0.1";
        first.ssh.port = 1;
        first.ssh.user = "p1";
        first.ssh.runStartupCommand = true;
        first.ssh.startupCommand = "printf should-not-run";
        first.ssh.password = "local-fixture-only";
        first.credentialStorePath = localStorePath(workspace.path());
        second = first;
        second.id = "ssh-p1-beta";
        second.name = "第二个主机";
        second.ssh.host = "127.0.0.2";
        ProfileStore(first.credentialStorePath).save({first, second});
        {
            QMainWindow original;
            QTabWidget tabs;
            auto *pane = new SshPane(first, 1, {}, [] {}, {}, false, nullptr, false);
            tabs.addTab(pane, pane->tabTitle(first.name));
            auto *child = new SshPane(second, 1, {}, [] {}, {}, true, nullptr, false);
            pane->addSplit(child, Qt::Vertical);
            child->findChild<QTabWidget *>("sshWorkspaceTabs")->setCurrentIndex(1);
            child->findChild<QCheckBox *>("sftpFollowTerminal")->setChecked(true);
            WorkspaceSessionStore store(workspace.path());
            store.save(original, tabs, true);
            const auto state = store.load();
            QVERIFY(state && state->tabs);
            const auto serialized = QJsonDocument(*state->tabs).toJson();
            QVERIFY(!serialized.contains("local-fixture-only"));
            QVERIFY(!serialized.contains("should-not-run"));
        }
        MainWindow restored(withSqliteFixture(workspace.path()));
        auto *tabs = restored.findChild<QTabWidget *>("queryTabs");
        auto *pane = dynamic_cast<SshPane *>(tabs->currentWidget());
        QVERIFY(pane);
        QCOMPARE(pane->sessions().size(), 2);
        auto *splitter = pane->findChild<QSplitter *>("sshSessionSplitter");
        QCOMPARE(splitter->orientation(), Qt::Vertical);
        auto *child = pane->sessions().last();
        QCOMPARE(child->profileId, second.id);
        QCOMPARE(child->findChild<QTabWidget *>("sshWorkspaceTabs")->currentIndex(), 1);
        QVERIFY(child->findChild<QCheckBox *>("sftpFollowTerminal")->isChecked());
        QVERIFY(!child->active() && !pane->active());
        QVERIFY(pane->findChild<QLabel *>("sshStatus")->text().contains("布局已恢复"));
        QString commandTarget, feedback;
        int savedSnippets = -1;
        QTimer::singleShot(0, &restored, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([&] { dialog->accept(); });
            auto *input = dialog->findChild<QLineEdit *>("sshCommandInput");
            QVERIFY(input);
            commandTarget = dialog->findChild<QLabel *>("sshCommandTarget")->text();
            auto *save = dialog->findChild<QToolButton *>("sshSaveCommand");
            QVERIFY(save && save->isEnabled());
            input->setText("ls -lah");
            save->click();
            feedback = dialog->findChild<QLabel *>("sshCommandFeedback")->text();
            savedSnippets = dialog->findChild<QListWidget *>("sshCommandSnippets")->count();
        });
        splitter->widget(0)->findChild<QToolButton *>("sshCommands")->click();
        QVERIFY2(commandTarget.contains(first.ssh.host), qPrintable(commandTarget));
        QVERIFY2(feedback.isEmpty(), qPrintable(feedback));
        QCOMPARE(savedSnippets, 1);
        const auto stored = LocalStore(first.credentialStorePath).document("ssh-commands/" + first.id);
        QVERIFY(stored && stored->contains("ls -lah"));
    }

    void sshWorkspaceOpensFromSavedConnection() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_STANDALONE_SSH_PORT");
        if (!port || !sshAvailable()) QSKIP("需要临时 OpenSSH 服务器");
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        ConnectionProfile profile;
        profile.id = "ssh-owned";
        profile.name = "开发服务器";
        profile.driver = DatabaseKind::Ssh;
        profile.host = profile.ssh.host = "127.0.0.1";
        profile.port = profile.ssh.port = port;
        profile.user = profile.ssh.user = "quesail";
        profile.ssh.enabled = true;
        profile.ssh.hostKey = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_HOST_KEY");
        const auto key = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PRIVATE_KEY");
        if (!key.isEmpty()) {
            profile.ssh.authentication = SshAuthentication::PublicKey;
            profile.ssh.keyFile = key;
        }
        ProfileStore(localStorePath(workspace.path())).save({profile});

        MainWindow window(withSqliteFixture(workspace.path()));
        window.resize(1250, 780);
        window.show();
        auto* navigation = window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(navigation);
        auto* saved = navigation->connectionItem(profile.id);
        QVERIFY(saved);
        auto handleCredential = [&] {
            QTimer::singleShot(0, &window, [&] {
                auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                dialog->setTextValue(key.isEmpty() ? qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PASSWORD") :
                    qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_KEY_PASSPHRASE"));
                dialog->accept();
            });
        };
        handleCredential();
        navigation->openConnection(saved);
        auto* workspaceTabs = window.findChild<QTabWidget*>("queryTabs");
        auto* pane = dynamic_cast<SshPane*>(workspaceTabs->currentWidget());
        QVERIFY(pane);
        auto* tabs = pane->findChild<QTabWidget*>("sshWorkspaceTabs");
        auto* terminal = pane->findChild<QPlainTextEdit*>("sshTerminal");
        QVERIFY(tabs && terminal);
        QTRY_VERIFY_WITH_TIMEOUT(navigation->connectionOpen(profile.id), 6000);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->toPlainText().contains("$"), 6000);
        QTest::keyClicks(terminal, "printf '\\033[32mquesail-%s\\033[0m\\n' 'ssh-readx");
        QTest::keyClick(terminal, Qt::Key_Backspace);
        QTest::keyClicks(terminal, "y'");
        QTest::keyClick(terminal, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->toPlainText().contains("quesail-ssh-ready"), 6000);
        QCOMPARE(terminal->document()->find("quesail-ssh-ready").charFormat().foreground().color(),
                 QColor("#277a47"));
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_TERMINAL_SCREENSHOT"))
            QVERIFY(pane->grab().save(qEnvironmentVariable("QUESAIL_SSH_TERMINAL_SCREENSHOT")));

        auto* bar = workspaceTabs->tabBar();
        auto invokeMenu = [&](SshPane* target, const QString &actionName) {
            QStringList actions;
            QTimer::singleShot(0, &window, [&] {
                auto* menu = bar->findChild<QMenu*>("sshWorkspaceTabMenu");
                if (!menu) return;
                for (auto* action : menu->actions()) actions << action->objectName();
                auto* choice = menu->findChild<QAction*>(actionName);
                menu->close();
                if (!choice || !choice->isEnabled()) return;
                if (actionName == "sshDuplicateSession") handleCredential();
                choice->trigger();
            });
            const auto position = bar->tabRect(workspaceTabs->indexOf(target)).center();
            QContextMenuEvent event(QContextMenuEvent::Mouse, position, bar->mapToGlobal(position));
            QCoreApplication::sendEvent(bar, &event);
            return actions;
        };
        const auto choices = invokeMenu(pane, "sshDuplicateSession");
        QVERIFY(choices.contains("sshDuplicateSession"));
        QVERIFY(choices.contains("sshDisconnectSession"));
        QVERIFY(choices.contains("sshCloseSessionTab"));
        auto* duplicate = dynamic_cast<SshPane*>(workspaceTabs->currentWidget());
        QVERIFY(duplicate && duplicate != pane);
        QCOMPARE(duplicate->profileId, pane->profileId);
        QTRY_VERIFY_WITH_TIMEOUT(duplicate->connected(), 6000);
        QVERIFY(pane->connected());
        invokeMenu(duplicate, "sshDisconnectSession");
        QVERIFY(!duplicate->connected());
        QVERIFY(navigation->connectionOpen(profile.id));
        QPointer<SshPane> closed(duplicate);
        invokeMenu(duplicate, "sshCloseSessionTab");
        QTRY_VERIFY(closed.isNull());

        workspaceTabs->setCurrentWidget(pane);
        tabs->setCurrentIndex(1);
        auto* folders = pane->findChild<QTreeWidget*>("sftpDirectoryTree");
        auto* files = pane->findChild<QTreeWidget*>("sftpFiles");
        auto* path = pane->findChild<QLineEdit*>("sftpPath");
        QVERIFY(folders && files && path);
        QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/home/quesail"), 6000);
        QVERIFY(files->topLevelItemCount() > 0);
        auto samples = folders->findItems("samples", Qt::MatchExactly | Qt::MatchRecursive);
        if (!samples.isEmpty()) {
            folders->setCurrentItem(samples.first());
            QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/home/quesail/samples"), 6000);
            QVERIFY(!files->findItems("example.txt", Qt::MatchExactly).isEmpty());
        } else {
            folders->setCurrentItem(folders->topLevelItem(0));
            QTRY_COMPARE_WITH_TIMEOUT(path->text(), QString("/"), 6000);
        }
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SSH_FILES_SCREENSHOT")) {
            QTemporaryDir local;
            QVERIFY(local.isValid());
            QFile example(local.filePath("local-notes.txt"));
            QVERIFY(example.open(QIODevice::WriteOnly));
            QCOMPARE(example.write("notes\n"), qint64(6));
            example.close();
            auto *localPath = pane->findChild<QLineEdit*>("sftpLocalPath");
            localPath->setText(local.path());
            QTest::keyClick(localPath, Qt::Key_Return);
            QTest::qWait(100);
            QVERIFY(pane->grab().save(qEnvironmentVariable("QUESAIL_SSH_FILES_SCREENSHOT")));
        }
        auto* disconnect = pane->findChild<QToolButton*>("sshDisconnect");
        QVERIFY(disconnect && disconnect->isEnabled());
        disconnect->click();
        QVERIFY(!navigation->connectionOpen(profile.id));
        QVERIFY(path->text().isEmpty());
        QCOMPARE(folders->topLevelItemCount(), 0);
    }

    void sshTerminalAlternateScreenAndSearch() {
        SshTerminal terminal(nullptr);
        terminal.resize(800, 450);
        terminal.show();
        terminal.output("Error 123\r\nerror abc\r\n");
        terminal.setSearch("error [0-9]+", true, false);
        QCOMPARE(terminal.findNext(), 1);
        QCOMPARE(terminal.textCursor().selectedText(), QString("Error 123"));
        terminal.setSearch({}, false, false);
        terminal.output("\x1b[?1049h\x1b[2J\x1b[2;5H\x1b[38;2;11;22;33m");
        terminal.output(QStringLiteral("终端 e\u0301").toUtf8());
        QVERIFY(!terminal.toPlainText().contains("Error 123"));
        QCOMPARE(terminal.document()->find("终端").charFormat().foreground().color(), QColor(11,22,33));
        terminal.output("\x1b[?1049l");
        QVERIFY(terminal.toPlainText().contains("Error 123"));
        QVERIFY(!terminal.toPlainText().contains("终端"));
        QByteArray input;
        terminal.setSender([&](QByteArray bytes) { input += bytes; });
        terminal.output("\x1b[?1000h\x1b[?1006h");
        QTest::mouseClick(terminal.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(12,10));
        QVERIFY(input.contains("\x1b[<0;"));
    }

    void sshConfigImportPreviewsAndKeepsJumpReferences() {
        using namespace quesail;
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        QFile config(workspace.filePath("config"));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("Host edge\n  HostName edge.invalid\n  Port 2222\n  User ops\n"
                     "Host inside\n  HostName inside.invalid\n  User dev\n  ProxyJump edge\n"
                     "Host command-only\n  ProxyCommand echo unused\n"
                     "Host *\n  User fallback\n");
        config.close();
        MainWindow window(withSqliteFixture(workspace.path()));
        window.show();
        auto *action = window.findChild<QAction*>("importOpenSshConfig");
        QVERIFY(action);
        bool reviewed = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &window, [&] {
            if (auto *picker = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                picker->selectFile(config.fileName());
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            } else if (auto *preview = window.findChild<QDialog*>("openSshImportPreview")) {
                const auto *list = preview->findChild<QListWidget*>();
                reviewed = list && list->count() == 3;
                preview->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            }
        });
        timer.start(25);
        action->trigger();
        QVERIFY(reviewed);
        const auto saved = ProfileStore(localStorePath(workspace.path())).load();
        const auto edge = std::find_if(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "edge"; });
        const auto inside = std::find_if(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "inside"; });
        QVERIFY(edge != saved.cend() && inside != saved.cend());
        QCOMPARE(edge->ssh.port, 2222);
        QCOMPARE(edge->ssh.user, QString("ops"));
        QCOMPARE(inside->ssh.jumpIds, QStringList{edge->id});
        QVERIFY(std::none_of(saved.cbegin(), saved.cend(), [](const auto &p) { return p.name == "command-only"; }));
    }

    void sshP0RoutedWorkspace() {
        using namespace quesail;
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_STANDALONE_SSH_PORT");
        const auto secondKey = qEnvironmentVariable("QUESAIL_TEST_SSH_SECOND_KEY");
        const auto targetKey = qEnvironmentVariable("QUESAIL_TEST_SSH_TARGET_KEY");
        if (!port || secondKey.isEmpty() || targetKey.isEmpty() || !sshAvailable())
            QSKIP("需要隔离的两级 OpenSSH 跳板环境");
        QTemporaryDir workspace, upload, download;
        QVERIFY(workspace.isValid() && upload.isValid() && download.isValid());
        ConnectionProfile first;
        first.id = "ssh-p0-first";
        first.name = "边缘跳板";
        first.driver = DatabaseKind::Ssh;
        first.host = first.ssh.host = "127.0.0.1";
        first.port = first.ssh.port = port;
        first.user = first.ssh.user = "quesail";
        first.ssh.enabled = true;
        first.ssh.hostKey = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_HOST_KEY");
        first.ssh.authentication = SshAuthentication::PublicKey;
        first.ssh.keyFile = qEnvironmentVariable("QUESAIL_TEST_STANDALONE_SSH_PRIVATE_KEY");
        auto second = first;
        second.id = "ssh-p0-second";
        second.name = "内网跳板";
        second.host = second.ssh.host = "second";
        second.port = second.ssh.port = 2222;
        second.ssh.hostKey = secondKey;
        auto target = second;
        target.id = "ssh-p0-target";
        target.name = "隔离区服务器";
        target.groupId = "prod-env";
        target.host = target.ssh.host = "target";
        target.ssh.hostKey = targetKey;
        target.ssh.jumpIds = QStringList{first.id, second.id};
        ProfileStore(localStorePath(workspace.path())).saveWorkspace({{first, second, target}, {{"prod-env", "生产环境"}}});
        MainWindow window(withSqliteFixture(workspace.path()));
        window.resize(1420, 880);
        window.show();
        auto *pickerAction = window.findChild<QAction*>("quickSshConnection");
        QVERIFY(pickerAction);
        auto choose = [&](const QString &host) {
            QTimer::singleShot(0, &window, [&, host] {
                auto *picker = window.findChild<QDialog*>("sshHostPicker");
                if (!picker) return;
                auto *search = picker->findChild<QLineEdit*>("sshHostSearch");
                search->setText(host);
                QTest::keyClick(search, Qt::Key_Return);
            });
        };
        choose("target 生产");
        pickerAction->trigger();
        auto *workspaces = window.findChild<QTabWidget*>("queryTabs");
        auto *pane = dynamic_cast<SshPane*>(workspaces->currentWidget());
        QVERIFY(pane);
        QTRY_VERIFY_WITH_TIMEOUT(pane->connected(), 10000);
        QVERIFY(workspaces->tabText(workspaces->currentIndex()).contains("生产"));
        auto *route = pane->findChild<QLabel*>("sshRoute");
        QVERIFY(route->text().contains("quesail@second") && route->text().contains("quesail@target"));
        auto *term = pane->findChild<QPlainTextEdit*>("sshTerminal");
        auto send = [](QPlainTextEdit *terminal, const char *command) {
            QTest::keyClicks(terminal, command);
            QTest::keyClick(terminal, Qt::Key_Return);
        };
        QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("$"), 6000);
        send(term, "vim -Nu NONE -i NONE -n samples/example.txt");
        QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("fixture-file"), 6000);
        QTest::keyClick(term, Qt::Key_Escape);
        send(term, ":q!");
        QTRY_VERIFY_WITH_TIMEOUT(!term->toPlainText().contains("fixture-file"), 6000);
        send(term, "htop");
        QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("Tasks:"), 6000);
        QTest::keyClick(term, Qt::Key_F10);
        QTRY_VERIFY_WITH_TIMEOUT(!term->toPlainText().contains("Tasks:"), 6000);
        send(term, "tmux new-session 'echo quesail-split; read x'");
        QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("[0]"), 6000);
        QTest::keyClick(term, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(term->toPlainText().contains("exited"), 6000);
        auto *split = pane->findChild<QToolButton*>("sshSplit");
        QVERIFY(split);
        QTimer::singleShot(0, &window, [&] {
            auto *menu = pane->findChild<QMenu*>();
            if (!menu || menu->actions().isEmpty()) return;
            choose("边缘跳板");
            auto *action = menu->actions().first();
            menu->close();
            action->trigger();
        });
        split->click();
        QCOMPARE(pane->sessions().size(), 2);
        auto *secondPane = pane->sessions().last();
        QTRY_VERIFY_WITH_TIMEOUT(secondPane->connected(), 10000);
        secondPane->closeSplit();
        QCOMPARE(pane->sessions().size(), 1);
        QVERIFY(pane->connected());

        auto *tabs = pane->findChild<QTabWidget*>("sshWorkspaceTabs");
        tabs->setCurrentIndex(1);
        auto *remotePath = pane->findChild<QLineEdit*>("sftpPath");
        auto *localPath = pane->findChild<QLineEdit*>("sftpLocalPath");
        auto *files = pane->findChild<QTreeWidget*>("sftpFiles");
        QVERIFY(remotePath && localPath && files);
        QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail"), 6000);
        pane->findChild<QCheckBox *>("sftpFollowTerminal")->setChecked(true);
        auto *emulator = static_cast<SshTerminal *>(term);
        emulator->output("\x1b]7;file://unrelated.test/tmp\a");
        QCOMPARE(remotePath->text(), QString("/home/quesail"));
        tabs->setCurrentIndex(0);
        emulator->output("\x1b]7;file:///home/quesail/samples\a");
        QCOMPARE(remotePath->text(), QString("/home/quesail"));
        tabs->setCurrentIndex(1);
        QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail/samples"), 6000);
        emulator->output("\x1b]7;file:///home/quesail\a");
        QTRY_COMPARE_WITH_TIMEOUT(remotePath->text(), QString("/home/quesail"), 6000);
        const auto filename = QUuid::createUuid().toString(QUuid::Id128) + ".txt";
        QFile source(upload.filePath(filename));
        QVERIFY(source.open(QIODevice::WriteOnly));
        QCOMPARE(source.write("ssh-p0-dual-pane\n"), qint64(17));
        source.close();
        auto confirm = [&] {
            QTimer::singleShot(0, &window, [&] {
                if (auto *dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                    dialog->button(QMessageBox::Ok)->click();
            });
        };
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(source.fileName())});
        QDragEnterEvent enter(QPoint(5,5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(files->viewport(), &enter);
        QVERIFY(enter.isAccepted());
        confirm();
        QDropEvent drop(QPointF(files->viewport()->width()/2, files->viewport()->height()-4), Qt::CopyAction,
                        &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(files->viewport(), &drop);
        QTRY_VERIFY_WITH_TIMEOUT(!files->findItems(filename, Qt::MatchExactly).isEmpty(), 10000);
        localPath->setText(download.path());
        QTest::keyClick(localPath, Qt::Key_Return);
        files->setCurrentItem(files->findItems(filename, Qt::MatchExactly).first());
        confirm();
        pane->findChild<QToolButton*>("sftpDownload")->click();
        QFile downloaded(download.filePath(filename));
        QTRY_VERIFY_WITH_TIMEOUT(downloaded.exists(), 10000);
        QVERIFY(downloaded.open(QIODevice::ReadOnly));
        QCOMPARE(downloaded.readAll(), QByteArray("ssh-p0-dual-pane\n"));
    }

    void packagedDatabaseArtwork() {
        using K = quesail::DatabaseKind;
        QCOMPARE(QDir(":/database-icons").entryList({"*.png"}, QDir::Files).size(),117);
        QVERIFY(QFile::exists(":/database-icons/LICENSE"));
        QVERIFY(QFile::exists(":/database-icons/NOTICE"));
        const auto verify = [](K kind,const QString &resource) {
            const auto expected = QIcon(resource).pixmap(48,48).toImage();
            QVERIFY(!expected.isNull());
            QCOMPARE(quesail::ui::databaseIcon(kind).pixmap(48,48).toImage(),expected);
        };
        verify(K::MySQL,":/database-icons/mysql.png");
        verify(K::Ssh,":/database-icons/ssh.png");
        verify(K::GBase8c,":/database-icons/gbase.png");
        verify(K::NebulaGraph,":/database-icons/nebula.png");
        verify(K::DynamoDb,":/database-icons/dynamodb.png");
        verify(K::Mqtt,":/database-icons/mqtt.png");
        verify(K::YugabyteDb,":/database-icons/yugabytedb.png");
        for (const auto kind : {K::Valkey,K::OpenSearch,K::Nats,K::Couchbase,K::Firestore,K::DocumentDb,
                                K::CosmosDb,K::RavenDb,K::ScyllaDb,K::TimescaleDb,K::RisingWave,K::Materialize,
                                K::Artemis,K::Sqs,K::ServiceBus,K::PubSub})
            verify(kind, ":/database-icons/" + quesail::databaseKindKey(kind) + ".png");
        const auto opaqueArea = [](const QIcon& icon) {
            const auto image = icon.pixmap(16, 16).toImage();
            int area = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    area += qAlpha(image.pixel(x, y));
            return area;
        };
        QVERIFY(opaqueArea(quesail::ui::connectionListIcon(K::MySQL)) >
                opaqueArea(quesail::ui::databaseIcon(K::MySQL)));
    }

    void querySnippetsSaveGroupOpenArchiveAndRestoreWithoutConnecting() {
        using namespace quesail;
        QTemporaryDir directory;
        const auto path = localStorePath(directory.path());
        ConnectionProfile profile; profile.id="snippet-ui";profile.name="片段测试";
        profile.driver=DatabaseKind::MySQL; profile.host="127.0.0.1";profile.port=9;profile.database="demo";
        ProfileStore(path).save({profile});
        ApplicationSettings settings;
        settings.autoMetadata = false;
        settings.formatting.keywordCase = sql::compiler::KeywordCase::Lower;
        saveApplicationSettings(path, settings);
        MetadataSnapshot snapshot;
        snapshot.profileId = profile.id;
        snapshot.identity = metadataIdentity(profile);
        snapshot.database = profile.database;
        snapshot.driver = profile.driver;
        snapshot.key = metadataKey(profile, profile.database, {});
        snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        for (const auto &[name, kind] : {std::pair{"available_accounts", "table"},
                                        std::pair{"available_users", "view"}}) {
            MetadataObject object;
            object.key = object.name = QString::fromLatin1(name);
            object.kind = QString::fromLatin1(kind);
            object.database = profile.database;
            snapshot.objects.append(object);
        }
        { MetadataStore cache(path); cache.replace(snapshot); }
        updateQuerySnippets(path,[](auto &l){
            l.groups={{"g3","snippet-ui","demo","g2","活跃用户"},{"g1","snippet-ui","demo",{},"业务分析"},{"g2","snippet-ui","demo","g1","用户"}};
            l.snippets << QuerySnippet{"filter","snippet-ui","demo","g3","active_filter","仅保留活跃用户","WHERE active = {{active}}",false};
            l.snippets << QuerySnippet{"archived","snippet-ui","demo",{},"old_filter",{},"WHERE active=0",true};
        });
        QJsonObject tab{{"kind","query"},{"profileId",profile.id},{"database","demo"},{"sql","SELECT * FROM users;"},{"title","片段查询"}};
        LocalStore(path).putDocument("workspace-session",QJsonDocument(QJsonObject{{"version",3},{"queries",QJsonArray{tab}},{"active",0}}).toJson());
        MainWindow window(withSqliteFixture(directory.path()));window.show();window.activateWindow();
        auto *controller=window.findChild<QuerySnippetController*>();
        auto *navigation=window.findChild<NavigationPane*>("navigationPane");
        auto *service=window.findChild<QueryService*>();
        auto *tabs=window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(controller && navigation && service && tabs);
        auto *pane=qobject_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        QCOMPARE(pane->profileId,profile.id);QCOMPARE(pane->database,QString("demo"));
        // Inject owned catalog fixtures; no MySQL server or user's connection is contacted.
        auto *connection=navigation->connectionItem(profile.id);QVERIFY(connection);
        CatalogNode db;db.kind="database";db.name=db.database="demo";
        auto *database=new QTreeWidgetItem(connection,{db.name});
        database->setData(0,Qt::UserRole,profile.id);database->setData(0,Qt::UserRole+2,QVariant::fromValue(db));
        database->setData(0,Qt::UserRole+3,true);connection->setData(0,Qt::UserRole+3,true);
        auto *tables = new QTreeWidgetItem(database, {"表"});
        auto *views = new QTreeWidgetItem(database, {"视图"});
        navigation->setSnippetLibrary(loadQuerySnippets(path));
        auto find=[&](const QString &kind,const QString &key=QString{}){
            return navigation->findCatalogItem(profile.id,[&](const auto &n){return n.kind==kind && (key.isEmpty() || n.key==key);});
        };
        auto *folder=find("querySnippets");QVERIFY(folder);QCOMPARE(folder->text(0),QString("查询库"));
        QCOMPARE(database->child(0), tables);
        QCOMPARE(database->child(1), views);
        QCOMPARE(database->child(database->childCount() - 1), folder);
        QVERIFY(find("snippetGroup","g3"));QVERIFY(find("querySnippet","filter"));
        QVERIFY(!find("querySnippet","archived"));
        QVERIFY(!find("querySnippet","filter")->data(0,Qt::UserRole+2).value<CatalogNode>().expandable);
        const auto before=tabs->count();
        emit navigation->snippetRequested("filter");
        QCOMPARE(tabs->count(),before+1);
        pane=qobject_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        QCOMPARE(pane->editor->toPlainText(),QString("WHERE active = {{active}}"));
        const QString selectedSql = "JOIN teams t ON t.id = u.team_id";
        pane->editor->setPlainText("SELECT * FROM users u\n" + selectedSql);
        auto cursor = pane->editor->textCursor();
        cursor.movePosition(QTextCursor::End);
        cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
        pane->editor->setTextCursor(cursor);
        emit pane->editor->saveSnippetRequested();
        auto *snippet = qobject_cast<QuerySnippetPane *>(tabs->currentWidget());
        QVERIFY(snippet);
        QVERIFY(!QApplication::activeModalWidget());
        QCOMPARE(snippet->draft().sql, selectedSql);
        QCOMPARE(pane->editor->selectedSqlOrAll(), selectedSql);
        auto *name = snippet->findChild<QLineEdit *>("snippetName");
        auto *groups = snippet->findChild<QComboBox *>("snippetGroup");
        auto *save = snippet->findChild<QPushButton *>("saveSnippetPane");
        auto *feedback = snippet->findChild<QLabel *>("snippetSaveError");
        QVERIFY(name && groups && save && feedback);
        groups->showPopup();
        auto *groupTree = groups->findChild<QTreeView *>("contextPickerTree");
        auto *groupSearch = groups->findChild<QLineEdit *>("contextPickerSearch");
        QVERIFY(groupTree && groupTree->isVisible() && groupSearch);
        auto *model = groupTree->model();
        QCOMPARE(model->rowCount(), 2);
        const auto root = model->index(1, 0);
        const auto child = model->index(0, 0, root);
        const auto leaf = model->index(0, 0, child);
        QCOMPARE(root.data().toString(), QString("业务分析"));
        QCOMPARE(child.data().toString(), QString("用户"));
        QCOMPARE(leaf.data().toString(), QString("活跃用户"));
        groupTree->setCurrentIndex(leaf);
        groupTree->scrollTo(leaf, QAbstractItemView::EnsureVisible);
        const auto picker = groupTree->viewport()->grab();
        const auto indentPoint = QPoint(3, groupTree->visualRect(leaf).center().y());
        const auto pixel = indentPoint * picker.devicePixelRatio();
        QCOMPARE(picker.toImage().pixelColor(pixel), QColor(Qt::white));
        const auto pickerPreview = qEnvironmentVariable("QUESAIL_DIALOG_PREVIEW_DIR");
        if (!pickerPreview.isEmpty())
            QVERIFY(groupTree->window()->grab().save(QDir(pickerPreview).filePath("group-picker.png")));
        groupTree->collapse(root);
        QVERIFY(!groupTree->isExpanded(root));
        groupSearch->setText("活跃");
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(groupTree->currentIndex().data().toString(), QString("活跃用户"));
        QVERIFY(groupTree->isExpanded(groupTree->currentIndex().parent()));
        QTest::keyClick(groupSearch, Qt::Key_Return);
        QCOMPARE(groups->currentData().toString(), QString("g3"));
        QVERIFY(!groupTree->isVisible());
        name->setText("active_filter");
        save->click();
        QVERIFY(feedback->text().contains("唯一"));
        QCOMPARE(tabs->currentWidget(), snippet);
        name->setText("team_join");
        auto *newGroup = snippet->findChild<QToolButton *>("newSnippetPaneGroup");
        QVERIFY(newGroup && !newGroup->icon().isNull());
        bool choseParent = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *input = dialog->findChild<QLineEdit *>("newSnippetGroupName");
            auto *parents = dialog->findChild<QComboBox *>("newSnippetGroupParent");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!input || !parents || !buttons) {
                dialog->reject();
                return;
            }
            choseParent = parents->findData("g2") >= 0 && parents->findData("g3") < 0;
            parents->setCurrentIndex(parents->findData("g2"));
            input->setText("团队查询");
            buttons->button(QDialogButtonBox::Ok)->click();
            if (dialog->isVisible()) dialog->reject();
        });
        newGroup->click();
        QVERIFY(choseParent);
        const auto teamGroup = groups->currentData().toString();
        QCOMPARE(groups->currentText(), QString("业务分析 / 用户 / 团队查询"));
        QVERIFY(find("snippetGroup", teamGroup));
        QCOMPARE(snippet->draft().sql, selectedSql);
        save->click();
        QVERIFY(!snippet->dirty());
        QCOMPARE(tabs->tabText(tabs->indexOf(snippet)), QString("team_join · 查询片段"));
        tabs->setCurrentWidget(pane);
        auto library=loadQuerySnippets(path);QCOMPARE(library.snippets.size(),3);
        const auto created=std::find_if(library.snippets.cbegin(),library.snippets.cend(),[](const auto &s){return s.name=="team_join";});
        QVERIFY(created!=library.snippets.cend());QCOMPARE(created->groupId,teamGroup);
        QCOMPARE(created->sql, selectedSql);
        CatalogNode createdNode;
        createdNode.kind = "querySnippet";
        createdNode.database = "demo";
        createdNode.key = created->id;
        QMenu editMenu;
        controller->populate(editMenu, NodeAction::EditSnippet, profile.id, createdNode);
        const int tabCount = tabs->count();
        editMenu.actions().front()->trigger();
        QCOMPARE(tabs->count(), tabCount);
        QCOMPARE(tabs->currentWidget(), snippet);
        QVERIFY(name->isReadOnly());
        QVERIFY(!QApplication::activeModalWidget());
        tabs->setCurrentWidget(pane);
        pane->editor->setFocus();pane->editor->setPlainText("{{snippet: active");pane->editor->moveCursor(QTextCursor::End);
        auto *completion=pane->editor->findChild<SqlCompletionController*>();QSignalSpy ready(completion,&SqlCompletionController::ready);
        completion->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        auto result=qvariant_cast<EditorCompletionResult>(ready.last().at(0));
        QCOMPARE(result.items.size(),1);QCOMPARE(result.items[0].label,QString("active_filter"));
        CatalogNode node;node.kind="querySnippet";node.key="filter";node.name="active_filter";node.database="demo";
        QMenu archiveMenu;controller->populate(archiveMenu,NodeAction::ArchiveSnippet,profile.id,node);archiveMenu.actions().first()->trigger();
        QVERIFY(!find("querySnippet","filter"));
        ready.clear();completion->request(SqlCompletionController::Activation::Manual);QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(qvariant_cast<EditorCompletionResult>(ready.last().at(0)).items.isEmpty());
        QVERIFY(controller->expand(profile.id,"demo","{{snippet: active_filter}}").contains("WHERE active"));
        QTimer::singleShot(30,&window,[&]{
            auto *dialog=window.findChild<QDialog*>("archivedSnippetsDialog");if(!dialog)return;
            auto *list=dialog->findChild<QListWidget*>();
            for(int i=0;i<list->count();++i)if(list->item(i)->data(Qt::UserRole).toString()=="filter")list->setCurrentRow(i);
            dialog->findChild<QToolButton*>("restoreSnippet")->click();dialog->accept();
        });
        QMenu restoreMenu;controller->populate(restoreMenu,NodeAction::ArchivedSnippets,profile.id,node);restoreMenu.actions().first()->trigger();
        QVERIFY(find("querySnippet","filter"));
        QCOMPARE(service->sessionCount(),0);
        connection->setExpanded(true);database->setExpanded(true);find("querySnippets")->setExpanded(true);
        for(const auto &id:{"g1","g2","g3"})find("snippetGroup",id)->setExpanded(true);
        pane->editor->setPlainText("SELECT u.id, u.name\nFROM users u\n{{snippet: team_join}}\n{{snippet: active_filter}};");
        if(const auto screenshot=qEnvironmentVariable("QUESAIL_SNIPPET_SCREENSHOT");!screenshot.isEmpty())window.grab().save(screenshot);

        const auto group = find("snippetGroup", "g3")->data(0, Qt::UserRole + 2).value<CatalogNode>();
        QMenu createMenu;
        controller->populate(createMenu, NodeAction::NewSnippet, profile.id, group);
        createMenu.actions().front()->trigger();
        auto *draft = qobject_cast<QuerySnippetPane *>(tabs->currentWidget());
        QVERIFY(draft && draft != snippet);
        QVERIFY(!QApplication::activeModalWidget());
        QCOMPARE(draft->draft().groupId, QString("g3"));
        QVERIFY(draft->draft().sql.isEmpty());
        draft->findChild<QLineEdit *>("snippetName")->setText("unfinished_filter");
        auto *draftEditor = draft->findChild<SqlEditor *>("snippetSql");
        QVERIFY(draftEditor);
        window.activateWindow();
        draftEditor->setFocus();
        QTRY_VERIFY(draftEditor->hasFocus());
        auto *draftCompletion = draftEditor->findChild<SqlCompletionController *>();
        QVERIFY(draftCompletion);
        QSignalSpy draftReady(draftCompletion, &SqlCompletionController::ready);
        draftEditor->setPlainText("select * FROM ");
        draftEditor->moveCursor(QTextCursor::End);
        QTest::keyClicks(draftEditor, "ava");
        QTRY_VERIFY(!draftReady.isEmpty());
        QStringList draftCandidates;
        for (const auto &item : qvariant_cast<EditorCompletionResult>(draftReady.last().at(0)).items)
            draftCandidates << item.label;
        QCOMPARE(draftCandidates, QStringList({"available_accounts", "available_users"}));
        QTRY_VERIFY(draftEditor->findChild<QTreeView *>("sqlCompletionPopup")->isVisible());
        QTest::keyClick(draftEditor, Qt::Key_Tab);
        QCOMPARE(draftEditor->toPlainText(), QString("select * FROM available_accounts"));
        draftReady.clear();
        draftEditor->setPlainText("{{snippet: active");
        draftEditor->moveCursor(QTextCursor::End);
        draftEditor->showCompletion();
        QTRY_VERIFY(!draftReady.isEmpty());
        const auto references = qvariant_cast<EditorCompletionResult>(draftReady.last().at(0)).items;
        QCOMPARE(references.size(), 1);
        QCOMPARE(references.front().label, QString("active_filter"));
        QTest::keyClick(draftEditor, Qt::Key_Escape);

        const QString unformatted = "select id from available_accounts where id=1;";
        const auto querySql = pane->editor->toPlainText();
        draftEditor->setPlainText(unformatted);
        auto *format = draft->findChild<QToolButton *>("formatSnippetSql");
        QVERIFY(format && !format->icon().isNull());
        format->click();
        QTRY_VERIFY(draftEditor->toPlainText().contains('\n'));
        QVERIFY(draftEditor->toPlainText().startsWith("select "));
        QCOMPARE(pane->editor->toPlainText(), querySql);
        draftEditor->undo();
        QCOMPARE(draftEditor->toPlainText(), unformatted);
        auto *convert = draft->findChild<QToolButton *>("convertSnippetSql");
        QVERIFY(convert);
        bool openedConverter = false;
        QTimer::singleShot(30, &window, [&] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                auto *source = dialog->findChild<SqlEditor *>("conversionSource");
                openedConverter = source && source->toPlainText() == unformatted;
                dialog->reject();
            }
        });
        convert->click();
        QVERIFY(openedConverter);
        QCOMPARE(service->sessionCount(), 0);
        auto *outline = draft->findChild<QToolButton *>("toggleSnippetOutline");
        auto *outlineTree = draft->findChild<QTreeWidget *>("sqlOutlineTree");
        QVERIFY(outline && outlineTree && outline->isChecked() && !outline->icon().isNull());
        draftEditor->setPlainText("-- 示例 CTE\nWITH active AS (SELECT 1 AS id)\nSELECT id FROM active;");
        QTRY_VERIFY_WITH_TIMEOUT(outlineTree->isEnabled() && outlineTree->topLevelItemCount() == 1, 4500);
        outlineTree->expandAll();
        QTreeWidgetItemIterator outlineNode(outlineTree);
        while (*outlineNode && !(*outlineNode)->text(0).contains("active", Qt::CaseInsensitive)) ++outlineNode;
        QVERIFY(*outlineNode);
        QMetaObject::invokeMethod(outlineTree, "itemActivated", Qt::DirectConnection,
                                  Q_ARG(QTreeWidgetItem *, *outlineNode), Q_ARG(int, 0));
        QVERIFY(draftEditor->textCursor().selectedText().contains("active"));
        QVERIFY(draft->dirty());
        if (const auto screenshot = qEnvironmentVariable("QUESAIL_SNIPPET_PANE_SCREENSHOT"); !screenshot.isEmpty())
            QVERIFY(window.grab().save(screenshot));
        outline->click();
        QVERIFY(!outlineTree->isVisible());
        draftEditor->setPlainText("WHERE active = 1");
        QVERIFY(window.close());
        MainWindow restored(withSqliteFixture(directory.path()));
        auto *restoredTabs = restored.findChild<QTabWidget *>("queryTabs");
        auto *restoredDraft = qobject_cast<QuerySnippetPane *>(restoredTabs->currentWidget());
        QVERIFY(restoredDraft && restoredDraft->dirty());
        QCOMPARE(restoredDraft->draft().name, QString("unfinished_filter"));
        QCOMPARE(restoredDraft->draft().sql, QString("WHERE active = 1"));
        QCOMPARE(restoredDraft->draft().groupId, QString("g3"));
        QVERIFY(!restoredDraft->findChild<QToolButton *>("toggleSnippetOutline")->isChecked());
    }

    void connectionFormLayoutPreservesFieldsAndMasksPasswords() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.name = "本地开发库";
        profile.driver = DatabaseKind::MySQL;
        profile.host = "127.0.0.1";
        profile.port = 3306;
        profile.user = "dev";
        profile.database = "workbench_dev";
        profile.advanced.connectTimeout = 10;
        profile.advanced.readTimeout = 30;
        profile.tls = true;
        profile.ssl.tlsVersions = "TLSv1.3,TLSv1.2";
        profile.notes = "本地开发数据。";
        QueryService service;
        ConnectionDialog dialog(profile, false, {}, service);
        dialog.show();
        auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
        auto* host = dialog.findChild<QLineEdit*>("connectionHost");
        auto* port = dialog.findChild<QSpinBox*>("connectionPort");
        auto* password = dialog.findChild<QLineEdit*>("connectionPassword");
        QVERIFY(tabs && host && port && password);
        QCOMPARE(host->parentWidget(), port->parentWidget());
        QCOMPARE(host->accessibleName(), QString("主机"));
        QCOMPARE(port->accessibleName(), QString("端口"));
        for (int i = 0; i < tabs->count(); ++i) {
            QVERIFY(!tabs->tabIcon(i).isNull());
            QVERIFY(qobject_cast<QScrollArea*>(tabs->widget(i)));
        }

        const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
        const auto capture = [&](const char* file) {
            QCoreApplication::processEvents();
            return preview.isEmpty() || dialog.grab().save(QDir(preview).filePath(file));
        };
        QVERIFY(capture("connection-general.png"));
        auto* badge = dialog.findChild<QLabel*>("connectionBadge");
        QVERIFY(badge);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QVERIFY(!badge->pixmap().isNull());
#else
        QVERIFY(!badge->pixmap(Qt::ReturnByValue).isNull());
#endif
        auto* passwordless = dialog.findChild<QCheckBox*>("connectionPasswordless");
        auto* rememberPassword = dialog.findChild<QCheckBox*>("saveConnectionPassword");
        QVERIFY(passwordless && rememberPassword);
        QVERIFY(passwordless->geometry().bottom() < rememberPassword->geometry().top());
        const auto* saveButton = dialog.findChild<QPushButton*>("saveConnection");
        QVERIFY(saveButton && saveButton->isVisible());
        for (const auto* id : {"connectionBack", "manageConnectionDriver", "cancelConnection", "testConnection"}) {
            const auto* button = dialog.findChild<QPushButton*>(id);
            QVERIFY(button && button->isVisible());
            QCOMPARE(saveButton->parentWidget(), button->parentWidget());
            QCOMPARE(saveButton->geometry().top(), button->geometry().top());
            QCOMPARE(saveButton->height(), button->height());
        }

        password->setText("temporary-ui-test-value");
        QCOMPARE(password->echoMode(), QLineEdit::Password);
        QVERIFY(!password->actions().isEmpty());
        password->actions().constFirst()->trigger();
        QCOMPARE(password->echoMode(), QLineEdit::Normal);
        tabs->setCurrentIndex(1);
        QCOMPARE(password->echoMode(), QLineEdit::Password);
        auto* readEnabled = dialog.findChild<QCheckBox*>("connection_readTimeoutEnabled");
        auto* readTimeout = dialog.findChild<QSpinBox*>("connection_readTimeout");
        QVERIFY(readEnabled && readTimeout);
        QCOMPARE(readEnabled->parentWidget(), readTimeout->parentWidget());
        QCOMPARE(readTimeout->value(), 30);
        QVERIFY(capture("connection-advanced.png"));
        QVERIFY(readTimeout->geometry().left() > readEnabled->geometry().right());
        readEnabled->setChecked(false);
        QVERIFY(!readTimeout->isEnabled());
        QCOMPARE(dialog.profile().advanced.readTimeout, 0);
        auto* tlsVersions = dynamic_cast<quesail::ui::Select*>(dialog.findChild<QComboBox*>("connection_tlsVersions"));
        QVERIFY(tlsVersions);
        for (int i = 0; i < tabs->count(); ++i)
            if (tabs->tabText(i) == "SSL")
                tabs->setCurrentIndex(i);
        QVERIFY(tlsVersions->isVisible() && tlsVersions->isEnabled());
        QCOMPARE(tlsVersions->currentData().toString(), profile.ssl.tlsVersions);
        QCOMPARE(dialog.profile().ssl.tlsVersions, profile.ssl.tlsVersions);
        QVERIFY(capture("connection-ssl.png"));
        const auto tls13 = tlsVersions->findData(QString("TLSv1.3"));
        QVERIFY(tls13 >= 0);
        tlsVersions->setCurrentIndex(tls13);
        QCOMPARE(dialog.profile().ssl.tlsVersions, QString("TLSv1.3"));
        tlsVersions->setCurrentIndex(0);
        QVERIFY(dialog.profile().ssl.tlsVersions.isEmpty());
        tabs->setCurrentIndex(tabs->count() - 1);
        auto* notes = dialog.findChild<QPlainTextEdit*>("connectionNotes");
        QVERIFY(notes && notes->isVisible());
        QCOMPARE(notes->toPlainText(), profile.notes);
        QVERIFY(capture("connection-notes.png"));
        QCOMPARE(dialog.profile().database, profile.database);
        QCOMPARE(dialog.profile().host, profile.host);
        QCOMPARE(dialog.profile().password, QString("temporary-ui-test-value"));
        QCOMPARE(service.sessionCount(), 0);
    }

    void driverManagerJavaLaunchSettingsPreviewValidateAndPersist() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto organization = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto restore = qScopeGuard([&] {
            QCoreApplication::setOrganizationName(organization);
            QSettings::setDefaultFormat(format);
        });
        QCoreApplication::setOrganizationName("Quesail-JavaLaunch-UI-Test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        window.findChild<QAction*>("menuDriverStatus")->trigger();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* pane = tabs->currentWidget();
        pane->findChild<QListWidget*>("driverSections")->setCurrentRow(1);
        auto* configure = pane->findChild<QPushButton*>("configureJavaLaunch");
        QVERIFY(configure && configure->isVisible() && configure->isEnabled());
        bool inspected = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = dynamic_cast<JavaLaunchDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto dismiss = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto* initial = dialog->findChild<QSpinBox*>("javaInitialHeap");
            auto* maximum = dialog->findChild<QSpinBox*>("javaMaximumHeap");
            auto* options = dialog->findChild<QPlainTextEdit*>("javaVmOptions");
            auto* preview = dialog->findChild<QPlainTextEdit*>("javaLaunchPreview");
            auto* variables = dialog->findChild<QTableView*>("javaEnvironment");
            auto* pages = dialog->findChild<QTabWidget*>("javaLaunchTabs");
            auto* save = dialog->findChild<QPushButton*>("saveJavaLaunchSettings");
            QVERIFY(initial && maximum && options && preview && variables && pages && save);
            QCOMPARE(initial->value(), 0); QCOMPARE(maximum->value(), 384);
            QVERIFY(preview->isReadOnly()); QVERIFY(preview->toPlainText().contains("-Xmx384m"));
            initial->setValue(256); maximum->setValue(128);
            QVERIFY(!save->isEnabled());
            maximum->setValue(512); initial->setValue(64);
            options->setPlainText("-cp /tmp/replacement"); QVERIFY(!save->isEnabled());
            options->setPlainText("-Duser.timezone=Asia/Shanghai\n-Downed.marker=value with spaces");
            QVERIFY(save->isEnabled());
            QVERIFY(preview->toPlainText().contains("-Xms64m"));
            QVERIFY(preview->toPlainText().contains("-Xmx512m"));
            auto* model = qobject_cast<QStandardItemModel*>(variables->model());
            QVERIFY(model);
            auto* add = dialog->findChild<QPushButton*>("addJavaEnvironment");
            pages->setCurrentIndex(1);
            add->click();
            // Finish the just-opened editor before changing the model in this test.
            QTest::keyClick(variables, Qt::Key_Escape);
            model->setData(model->index(0,0), "QUESAIL_OWNED_UI_VALUE");
            model->setData(model->index(0,1), "configured value");
            add->click(); QTest::keyClick(variables, Qt::Key_Escape);
            model->setData(model->index(1,0), "QUESAIL_OWNED_UI_VALUE");
            QVERIFY(!save->isEnabled());
            model->setData(model->index(1,0), "JDK_JAVA_OPTIONS");
            model->setData(model->index(1,2), Qt::Checked, Qt::CheckStateRole);
            QVERIFY(save->isEnabled());
            QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384); // Explicit save only.
            const auto screenshot = qEnvironmentVariable("QUESAIL_JAVA_LAUNCH_PREVIEW_DIR");
            if (!screenshot.isEmpty()) {
                QApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(screenshot).filePath("java-environment.png")));
                pages->setCurrentIndex(0); QApplication::processEvents();
                QVERIFY(dialog->grab().save(QDir(screenshot).filePath("java-memory.png")));
            }
            save->click();
            QCOMPARE(dialog->result(), int(QDialog::Accepted));
            inspected = true;
        });
        configure->click();
        QVERIFY(inspected);
        const auto saved = javaLaunchSettings();
        QCOMPARE(saved.initialHeapMiB, 64); QCOMPARE(saved.maximumHeapMiB, 512);
        QCOMPARE(saved.environment.value("QUESAIL_OWNED_UI_VALUE"), QString("configured value"));
        QVERIFY(saved.removedEnvironment.contains("JDK_JAVA_OPTIONS"));
        QVERIFY(pane->findChild<QLabel*>("javaLaunchStatus")->text().contains("512"));
        JavaLaunchDialog cancelled;
        cancelled.findChild<QPushButton*>("resetJavaLaunch")->click();
        QCOMPARE(cancelled.settings().maximumHeapMiB, 384);
        cancelled.reject();
        QCOMPARE(javaLaunchSettings().maximumHeapMiB, 512);
        JavaLaunchDialog reset;
        reset.findChild<QPushButton*>("resetJavaLaunch")->click();
        reset.accept();
        QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384);
        QVERIFY(javaLaunchSettings().environment.isEmpty());
        QVERIFY(javaLaunchSettings().removedEnvironment.isEmpty());
    }

    void driverManagerFiltersAndFocusesConnectionDriver() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        QVERIFY(tree && tabs);
        QCOMPARE(tree->mapToGlobal(QPoint{}).y(), tabs->tabBar()->mapToGlobal(QPoint{}).y());
        const auto preview = qEnvironmentVariable("QUESAIL_WORKSPACE_POLISH_PREVIEW_DIR");
        if (!preview.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(window.grab().save(QDir(preview).filePath("workspace-toolbar.png")));
        }
        auto* openDrivers = window.findChild<QAction*>("menuDriverStatus");
        auto* newConnection = window.findChild<QAction*>("menuNewConnection");
        QVERIFY(tabs && openDrivers && newConnection);
        auto* query = tabs->currentWidget();
        const int previousTabs = tabs->count();
        openDrivers->trigger();
        auto* pane = tabs->currentWidget();
        QCOMPARE(pane->objectName(), QString("driverManagerPane"));
        QCOMPARE(tabs->count(), previousTabs + 1);
        QVERIFY(!QApplication::activeModalWidget());
        auto* navigation = pane->findChild<QListWidget*>("driverSections");
        auto* grid = pane->findChild<QTableView*>("driverTable");
        auto* search = pane->findChild<QLineEdit*>("driverSearch");
        auto* family = pane->findChild<QComboBox*>("driverFamily");
        auto* path = pane->findChild<QLineEdit*>("driverStoragePath");
        auto* back = pane->findChild<QPushButton*>("returnToDriverConnection");
        QVERIFY(navigation && grid && search && family && path && back);
        QVERIFY(grid->columnWidth(1) > grid->fontMetrics().horizontalAdvance("RocketMQ Remoting"));
        navigation->setCurrentRow(1);
        auto* runtime = pane->findChild<QComboBox *>("javaRuntimeSource");
        auto* javaPath = pane->findChild<QLineEdit *>("javaRuntimePath");
        auto* saveRuntime = pane->findChild<QPushButton *>("saveJavaRuntime");
        QVERIFY(runtime && runtime->isVisible() && javaPath && saveRuntime && saveRuntime->isVisible());
        QCOMPARE(runtime->count(), 3);
        if (runtime->isEnabled()) {
            runtime->setCurrentText("自定义路径");
            QVERIFY(javaPath->isVisible());
            runtime->setCurrentText("系统 Java");
            QVERIFY(!javaPath->isVisible());
        }
        navigation->setCurrentRow(0);
        family->setCurrentText("嵌入式数据库");
        search->setText("SQLite");
        QCOMPARE(grid->model()->rowCount(), 1);
        search->setText("Oracle");
        QCOMPARE(grid->model()->rowCount(), 0);
        tabs->setCurrentWidget(query);
        openDrivers->trigger();
        QCOMPARE(tabs->currentWidget(), pane);
        QCOMPARE(tabs->count(), previousTabs + 1);
        QCOMPARE(search->text(), QString("Oracle"));

        bool suspended = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* h2 = dialog->findChild<QToolButton*>("choose_h2");
            auto* next = dialog->findChild<QPushButton*>("connectionNext");
            if (!h2 || !next) { dialog->reject(); return; }
            h2->click();
            next->click();
            auto* name = dialog->findChild<QLineEdit*>("connectionName");
            auto* manage = dialog->findChild<QPushButton*>("manageConnectionDriver");
            if (!name || !manage) { dialog->reject(); return; }
            name->setText("Unsaved H2 connection draft");
            suspended = true;
            manage->click();
        });
        newConnection->trigger();
        QVERIFY(suspended);
        QCOMPARE(tabs->currentWidget(), pane);
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(back->isVisible());
        QVERIFY(!back->icon().isNull());
        QCOMPARE(navigation->currentRow(), 1);
        QCOMPARE(grid->model()->index(grid->currentIndex().row(), 0).data(Qt::UserRole).toInt(),
                 int(DatabaseKind::H2));
        for (int row = 0; row < grid->model()->rowCount(); ++row)
            QCOMPARE(grid->model()->index(row, 1).data().toString(), QString("JDBC"));

        QString resumedFromMain;
        QTimer::singleShot(20, &window, [&] {
            if (auto* resumed = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                auto* name = resumed->findChild<QLineEdit*>("connectionName");
                auto* manage = resumed->findChild<QPushButton*>("manageConnectionDriver");
                if (!name || !manage) {
                    resumed->reject();
                    return;
                }
                resumedFromMain = name->text();
                manage->click();
            }
        });
        newConnection->trigger();
        QTRY_COMPARE(resumedFromMain, QString("Unsaved H2 connection draft"));
        QCOMPARE(tabs->currentWidget(), pane);
        QVERIFY(back->isVisible());

        QString restoredName, restoredJar;
        const auto captureDraft = [&] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                if (auto* name = dialog->findChild<QLineEdit*>("connectionName")) restoredName = name->text();
                if (auto* jar = dialog->findChild<QLineEdit*>("connection_jdbcDriverJar")) restoredJar = jar->text();
                dialog->reject();
            }
        };
        if (jdbcBridgeSupported()) {
            auto* chooseJar = pane->findChild<QPushButton*>("chooseConnectionDriverJar");
            QVERIFY(chooseJar && chooseJar->isVisible());
            QFile jar(directory.filePath("fixture.jar"));
            QVERIFY(jar.open(QIODevice::WriteOnly));
            jar.close();
            QTimer::singleShot(0, &window, [&] {
                if (auto* picker = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                    picker->selectFile(jar.fileName());
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                }
            });
            chooseJar->click();
            QTimer::singleShot(20, &window, captureDraft);
            QTRY_COMPARE(restoredJar, jar.fileName());
        } else {
            QTimer::singleShot(20, &window, captureDraft);
            back->click();
        }
        QTRY_COMPARE(restoredName, QString("Unsaved H2 connection draft"));
        QVERIFY(!back->isVisible());
        navigation->setCurrentRow(2);
        QVERIFY(path->isVisible());
        QCOMPARE(QDir::fromNativeSeparators(path->text()), driverPackagesDirectory());
        auto* total = pane->findChild<QLabel*>("driverStorageTotal");
        const auto values = pane->findChildren<QLabel*>("driverStorageValue");
        QVERIFY(total && total->isVisible());
        QCOMPARE(values.size(), 4);
        QTRY_VERIFY(total->text() != QString("计算中…"));
        for (auto* value : values) QVERIFY(!value->text().isEmpty() && value->isVisible());
        if (!preview.isEmpty())
            QVERIFY(window.grab().save(QDir(preview).filePath("driver-storage.png")));
        QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
        QVERIFY(window.close());

        MainWindow restored(withSqliteFixture(directory.path()));
        auto* restoredTabs = restored.findChild<QTabWidget*>("queryTabs");
        QCOMPARE(restoredTabs->currentWidget()->objectName(), QString("driverManagerPane"));
        QCOMPARE(restoredTabs->currentWidget()->findChild<QListWidget*>("driverSections")->currentRow(), 2);
        emit restoredTabs->tabCloseRequested(restoredTabs->currentIndex());
        QTRY_COMPARE(restoredTabs->count(), previousTabs);
    }

    void serverAccountsWorkspaceScopeAndRestore() {
        quesail::ConnectionProfile profile;
        profile.id = "owned-account-workspace";
        profile.name = "Owned fixture";
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        int connections = 0;
        ServerAccountsPane pane(profile, "owned", [&]() -> std::optional<quesail::ConnectionProfile> {
            ++connections;
            return {};
        });
        pane.restoreState({{"filter","owned"}, {"type",2}});
        QCOMPARE(connections,0);
        const auto state = pane.sessionState();
        QCOMPARE(state["kind"].toString(),QString("serverAccounts"));
        QCOMPARE(state["database"].toString(),QString("owned"));
        QCOMPARE(state["filter"].toString(),QString("owned"));
        QCOMPARE(state["type"].toInt(),2);
        auto *refresh = pane.findChild<QToolButton *>("serverAccountsRefresh");
        QVERIFY(refresh);
        refresh->click();
        QCOMPARE(connections,1);
        profile.driver = quesail::DatabaseKind::SQLite;
        ServerAccountsPane file(profile, "temporary.db", [&]() -> std::optional<quesail::ConnectionProfile> {
            ++connections;
            return {};
        });
        file.refresh();
        QCOMPARE(connections,1);
        QVERIFY(!file.findChild<QToolButton *>("serverAccountsRefresh"));
        profile.driver=quesail::DatabaseKind::SQLServer;
        ServerAccountsPane sqlServer(profile,"owned",[&]() -> std::optional<quesail::ConnectionProfile> {
            ++connections;
            return {};
        });
        sqlServer.restoreState({{"realm",1}});
        QCOMPARE(sqlServer.sessionState()["realm"].toInt(),1);
        QCOMPARE(connections,1);
    }
    void serverAccountsDisplaysRoleMembership() {
        const auto port=qEnvironmentVariableIntValue("QUESAIL_OWNED_ACCOUNTS_UI_PORT");
        if (!port) QSKIP("Set an isolated PostgreSQL UI fixture port");
        quesail::ConnectionProfile profile;
        profile.id="owned-account-ui";
        profile.name="测试工作区";
        profile.driver=quesail::DatabaseKind::PostgreSQL;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.user="postgres";
        profile.database="postgres";
        profile.tls=false;
        profile.credentialSource=quesail::CredentialSource::Passwordless;
        ServerAccountsPane pane(profile,"postgres",[profile] { return std::optional(profile); });
        pane.resize(1100,680);
        pane.show();
        pane.restoreState({{"filter","quesail_demo"}});
        pane.refresh();
        auto *tree=pane.findChild<QTreeView *>("serverAccountsList");
        auto *details=pane.findChild<QPlainTextEdit *>("serverAccountPermissions");
        QVERIFY(tree && details);
        QTRY_COMPARE(tree->model()->rowCount(),2);
        QTRY_VERIFY(tree->isEnabled());
        for (int i=0;i<tree->model()->rowCount();++i) {
            const auto row=tree->model()->index(i,0);
            if (row.data().toString()=="quesail_demo_reader") {
                tree->setCurrentIndex(row);
                break;
            }
        }
        QTRY_VERIFY(details->toPlainText().contains("quesail_demo_reports"));
        const auto screenshot=qEnvironmentVariable("QUESAIL_OWNED_ACCOUNTS_UI_SCREENSHOT");
        if (!screenshot.isEmpty()) QVERIFY(pane.grab().save(screenshot));
    }
    void mysqlAccountWorkspaceDoesNotAutoConnectAndShowsGrants() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.id = "owned-mysql-account-preview";
        profile.name = "测试工作区";
        profile.driver = DatabaseKind::MySQL;
        profile.host = "localhost";
        profile.user = "root";
        profile.credentialSource = CredentialSource::Passwordless;
        profile.advanced.socketFile = qEnvironmentVariable("QUESAIL_ACCOUNTS_PREVIEW_SOCKET");
        profile.tls = false;
        int connections = 0;
        MySqlAccountsPane pane(profile, [&]() -> std::optional<ConnectionProfile> {
            ++connections;
            if (profile.advanced.socketFile.isEmpty()) return {};
            return profile;
        });
        pane.restoreState({{"filter","demo"}, {"statusFilter", 0}});
        QCOMPARE(connections, 0);
        QCOMPARE(pane.sessionState()["kind"].toString(), QString("mysqlAccounts"));
        auto *list = pane.findChild<QTreeView *>("mysqlAccountList");
        auto *grants = pane.findChild<QPlainTextEdit *>("mysqlAccountGrantStatements");
        auto *grant = pane.findChild<QToolButton *>("mysqlPrivilegeGrant");
        QVERIFY(list && grants && grant);
        QVERIFY(!grant->isEnabled());
        if (profile.advanced.socketFile.isEmpty()) return;

        pane.resize(1180, 760);
        pane.show();
        pane.findChild<QToolButton *>("mysqlAccountsRefresh")->click();
        QTRY_COMPARE(list->model()->rowCount(), 3);
        QTRY_VERIFY(grants->toPlainText().contains("GRANT"));
        auto *scope = pane.findChild<QComboBox *>("mysqlPrivilegeDatabase");
        QVERIFY(scope);
        scope->setCurrentText("preview_sales");
        auto *rights = pane.findChild<QTreeView *>("mysqlPrivilegeChecklist");
        QVERIFY(rights);
        QVERIFY(rights->model()->setData(rights->model()->index(0, 0), Qt::Checked, Qt::CheckStateRole));
        QTRY_VERIFY(grant->isEnabled());
        const auto screenshot = qEnvironmentVariable("QUESAIL_ACCOUNTS_PREVIEW_PATH");
        if (!screenshot.isEmpty()) QVERIFY(pane.grab().save(screenshot));
        QString generated;
        QTimer::singleShot(0, &pane, [&] {
            auto *dialog = pane.findChild<QDialog *>("mysqlAccountChangePreview");
            if (!dialog) return;
            generated = dialog->findChild<QPlainTextEdit *>("mysqlAccountChangeSql")->toPlainText();
            dialog->reject();
        });
        grant->click();
        QVERIFY(generated.startsWith("GRANT SELECT ON "));
        QVERIFY(generated.contains("demo_"));
        QCOMPARE(connections, 2);
    }
    void debugGutterAndExecutionDoNotChangeSql() {
        SqlEditor editor;editor.setPlainText("BEGIN\n v_total := 2;\nEND;");editor.setReadOnly(true);editor.setDebugGutterEnabled(true);editor.resize(600,240);editor.show();
        editor.setDebugBreakpoints({{2,{true,"v_total > 1"}},{3,{false,{}}}});
        editor.setDebugExecutionLine(2);QCOMPARE(editor.toPlainText(),QString("BEGIN\n v_total := 2;\nEND;"));
        bool yellow=false;for(const auto& mark:editor.extraSelections())yellow|=mark.format.background().color()==QColor("#fff0a8");QVERIFY(yellow);
        QSignalSpy toggles(&editor,&SqlEditor::debugBreakpointRequested);auto* gutter=editor.findChild<QWidget*>("sqlLineNumbers");QVERIFY(gutter);QTest::mouseClick(gutter,Qt::LeftButton,Qt::ShiftModifier,QPoint(17,editor.fontMetrics().height()+7));QCOMPARE(toggles.size(),1);QCOMPARE(toggles[0][0].toInt(),2);QVERIFY(toggles[0][1].toBool());
        editor.setDebugExecutionLine(0);for(const auto& mark:editor.extraSelections())QVERIFY(mark.format.background().color()!=QColor("#fff0a8"));
    }
    void assistedDebuggerIsNonblockingAndRestoresOnlyDrafts() {
        quesail::ConnectionProfile profile;profile.driver=quesail::DatabaseKind::MySQL;profile.name="Owned fixture";
        quesail::CatalogNode node;node.kind="procedure";node.object=node.name="demo_debug";node.schema=node.database="owned";
        SourcePane pane(profile,node,true);quesail::SourceDefinition definition;definition.exists=true;definition.node=node;definition.sql="CREATE PROCEDURE demo_debug(IN p_value INT) BEGIN SELECT p_value; END";pane.acceptDefinition(definition);pane.resize(1000,700);pane.show();
        pane.startDebugger(profile);auto* notice=pane.findChild<QDialog*>("debugAssistanceDialog");QVERIFY(notice);QVERIFY(notice->isVisible());QVERIFY(!notice->isModal());auto* suppress=notice->findChild<QCheckBox*>();QVERIFY(suppress);QVERIFY(!suppress->isChecked());QVERIFY(!pane.debugging());
        QApplication::processEvents();auto* continueButton=pane.findChild<QToolButton*>("debugContinue");QVERIFY(continueButton);QVERIFY(continueButton->isHidden());
        auto* testCopy=notice->findChild<QToolButton*>("mysqlTestCopyRequested");
        QVERIFY(testCopy);
        QVERIFY(testCopy->isVisible());
        QSignalSpy copyRequests(&pane, &SourcePane::mysqlTestCopyRequested);
        suppress->setChecked(true);
        testCopy->click();
        QCOMPARE(copyRequests.size(), 1);
        QVERIFY(!pane.debugging());
        auto state=pane.sessionState();QVERIFY(state["debugger"].toObject()["suppressAssistance"].toBool());
        SourcePane restored(profile,node,true);restored.restoreState(state);QVERIFY(!restored.debugging());QCOMPARE(restored.editor->toPlainText(),definition.sql);QVERIFY(!restored.dirty());QCOMPARE(restored.sessionState()["debugger"].toObject()["suppressAssistance"].toBool(),true);
    }
    void debuggerPausedPresentationKeepsDefinition() {
        using namespace quesail;ConnectionProfile profile;profile.driver=DatabaseKind::PostgreSQL;profile.name="Owned test";
        CatalogNode node;node.kind="function";node.object=node.name="calculate_total";node.schema="public";node.key="101";SourcePane pane(profile,node,true);
        SourceDefinition definition;definition.node=node;definition.exists=true;definition.sql="CREATE FUNCTION public.calculate_total(p_value integer) RETURNS integer LANGUAGE plpgsql AS $body$\nDECLARE\n v_total integer;\nBEGIN\n v_total := p_value + 1;\n RETURN v_total;\nEND;\n$body$;";pane.acceptDefinition(definition);
        DebugBreakpoint bp;bp.routine=node.object;bp.schema=node.schema;bp.key=node.key;bp.line=5;pane.debugger->restoreState({{"breakpoints",QJsonArray{debugBreakpointJson(bp)}}});
        DebugSnapshot snapshot;snapshot.state=DebugState::Paused;snapshot.routine=node.object;snapshot.schema="public";snapshot.sourceKey="101";snapshot.line=5;snapshot.source="\nDECLARE\n v_total integer;\nBEGIN\n v_total := p_value + 1;\n RETURN v_total;\nEND;";
        DebugVariable value;value.name="v_total";value.type="integer";value.value="3";value.changed=true;snapshot.variables<<value;value.name="p_value";value.value="2";value.changed=false;value.parameter=true;snapshot.variables<<value;snapshot.frames.push_back({0,5,node.object,"public","101","p_value=2"});snapshot.frames.push_back({1,7,"run_report","public","102",{}});
        auto* controller=pane.debugger->findChild<DebugController*>();QVERIFY(controller);controller->snapshotReady(snapshot);auto* sections=pane.findChild<QTabWidget*>("sourceSections");sections->setCurrentWidget(pane.debugger);pane.resize(1180,820);pane.show();QTest::qWait(30);
        QCOMPARE(pane.editor->toPlainText(),definition.sql);QVERIFY(!pane.dirty());auto* code=pane.findChild<SqlEditor*>("debugSourceEditor");QVERIFY(code);bool execution=false;for(const auto& mark:code->extraSelections())execution|=mark.cursor.blockNumber()==4 && mark.format.background().color()==QColor("#fff0a8");QVERIFY(execution);
        auto* panels=pane.findChild<QTabWidget*>("debugPanels");auto* variables=qobject_cast<QTreeView*>(panels->widget(0));QVERIFY(variables);QCOMPARE(variables->model()->rowCount(),1);QCOMPARE(variables->model()->index(0,2).data().toString(),QString("3"));
        auto* keymap=pane.findChild<QComboBox*>("debugKeymap");auto* guide=pane.findChild<QToolButton*>("debugGuide");QVERIFY(keymap);QVERIFY(guide);QTRY_VERIFY(!keymap->geometry().intersects(guide->geometry()));
        auto image=qEnvironmentVariable("QUESAIL_DEBUGGER_PREVIEW");if(!image.isEmpty())QVERIFY(pane.grab().save(image));
    }
    void splTraceControlsKeepTheSavedRoutineSeparateFromTheDraft() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Informix;
        CatalogNode node;
        node.kind = "procedure";
        node.object = node.name = "trace_fixture";
        node.database = "owned";
        node.schema = "tester";
        SourceDefinition definition;
        definition.exists = true;
        definition.node = node;
        definition.sql = "CREATE PROCEDURE trace_fixture()\n\nEND PROCEDURE;";
        definition.creationContext = {{"language", "SPL"}, {"owner", "tester"},
                                      {"sessionUser", "tester"}};
        SourcePane pane(profile, node, true);
        pane.acceptDefinition(definition);
        pane.resize(1100, 700);
        pane.show();
        pane.startDebugger(profile);
        auto *sections = pane.findChild<QTabWidget *>("sourceSections");
        QCOMPARE(sections->currentWidget(), pane.debugger);
        auto *call = pane.findChild<QToolButton *>("debugSplCall");
        auto *stop = pane.findChild<QToolButton *>("debugSplTraceStop");
        QVERIFY(call && call->isEnabled());
        QVERIFY(stop && stop->isEnabled());
        QVERIFY(pane.findChild<QToolButton *>("debugCreateLog")->isHidden());
        QSignalSpy calls(&pane, &SourcePane::debugQueryRequested);
        call->click();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls[0][0].toString(), QString("EXECUTE PROCEDURE \"trace_fixture\"();"));
        auto cursor = pane.editor->textCursor();
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::NextBlock);
        pane.editor->setTextCursor(cursor);
        stop->click();
        QCOMPARE(pane.editor->toPlainText(), QString("CREATE PROCEDURE trace_fixture()\nTRACE OFF;\n\nEND PROCEDURE;"));
        QVERIFY(pane.dirty());
        QVERIFY(!call->isEnabled());
        QCOMPARE(pane.baseline.sql, definition.sql);
    }
    void oracleDebugSourceUsesServerLineNumbersBeforeStarting(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;CatalogNode n;n.kind="function";n.schema="OWNER";n.object=n.name="DEMO";SourcePane pane(p,n,true);
        SourceDefinition d;d.exists=true;d.node=n;d.sql="\n  CREATE OR REPLACE EDITIONABLE FUNCTION OWNER.DEMO RETURN NUMBER IS\nBEGIN\n RETURN 1;\nEND;";d.debugSql="FUNCTION DEMO RETURN NUMBER IS\nBEGIN\n RETURN 1;\nEND;\n";pane.acceptDefinition(d);
        auto* code=pane.findChild<SqlEditor*>("debugSourceEditor");QVERIFY(code);QCOMPARE(code->toPlainText(),d.debugSql);QCOMPARE(pane.editor->toPlainText(),d.sql);auto state=pane.sessionState();QCOMPARE(state["debugSql"].toString(),d.debugSql);SourcePane restored(p,n,true);restored.restoreState(state);QCOMPARE(restored.findChild<SqlEditor*>("debugSourceEditor")->toPlainText(),d.debugSql);QVERIFY(!restored.debugging());
    }
    void debuggerDraftsRetainBreakpointsButNoInvocationOrValues() {
        SqlEditor source;DebugPane pane(&source);QJsonArray bps{QJsonObject{{"routine","demo"},{"schema","public"},{"key","101"},{"line",4},{"condition","x > 1"},{"hitCount",2},{"enabled",false}}};
        pane.restoreState({{"breakpoints",bps},{"watches",QJsonArray{"x","x + 1"}},{"runId","0123456789abcdef0123456789abcdef"},{"guideSeen",true}});
        auto state=pane.sessionState();QCOMPARE(state["breakpoints"].toArray().size(),1);QCOMPARE(state["watches"].toArray().size(),2);QVERIFY(!state.contains("invocation"));QVERIFY(!state.contains("variables"));QVERIFY(!pane.active());
    }
    void compactToolbarFitsTemporaryActionsAndRestoresCommands() {
        using namespace quesail::ui;
        OverflowStrip strip;
        auto* first = new Button("打开 SQL");
        auto* second = new Button("保存到查询库");
        auto* busy = new Button("停止加载目录");
        busy->setMinimumWidth(180);
        busy->hide();
        for (auto* button : {first, second, busy})
            strip.row()->addWidget(button);
        strip.complete({first, second});
        applyTheme(&strip);
        strip.ensurePolished();
        const auto margins = strip.row()->contentsMargins();
        QCOMPARE(margins.left(), 4);
        QCOMPARE(margins.right(), 4);
        QCOMPARE(strip.row()->spacing(), 1);
        auto* more = strip.findChild<QToolButton*>("queryToolbarMore");
        const int fullWidth = margins.left() + margins.right() + strip.row()->spacing()
            + first->sizeHint().width() + second->sizeHint().width();
        strip.resize(fullWidth, 40);
        strip.show();
        QTRY_VERIFY(first->isVisible() && second->isVisible() && more->isHidden());
        strip.resize(fullWidth + busy->minimumWidth() - 8, 40);
        busy->show();
        QTRY_VERIFY(more->isVisible() && second->isHidden());
        QVERIFY(busy->isVisible());
        busy->hide();
        QTRY_VERIFY(first->isVisible() && second->isVisible() && more->isHidden());
    }
    void queryToolbarOverflowKeepsHiddenCommandsReachable() {
        quesail::ui::OverflowStrip strip;QList<QToolButton*> buttons;int clicks=0;
        for(int i=0;i<8;++i){auto* b=new quesail::ui::Button(QString("操作 %1").arg(i));strip.row()->addWidget(b);buttons.push_back(b);connect(b,&QToolButton::clicked,this,[&]{++clicks;});}
        buttons.back()->setCheckable(true);
        buttons.back()->setChecked(true);
        quesail::ui::setButtonIcon(buttons.back(), quesail::ui::QuickActionIcon::LayoutBeside);
        strip.complete(buttons);strip.resize(200,45);strip.show();auto* more=strip.findChild<QToolButton*>("queryToolbarMore");QTRY_VERIFY(more->isVisible());QVERIFY(buttons.back()->isHidden());
        QCOMPARE(more->text(), QString("更多"));
        QCOMPARE(more->menu()->objectName(), QString("toolbarPopup"));
        more->menu()->popup(strip.mapToGlobal(QPoint(0,40)));
        QTRY_VERIFY(!more->menu()->actions().isEmpty());
        auto* action=more->menu()->actions().back();
        QCOMPARE(action->text(),QString("操作 7"));
        QVERIFY(!action->icon().pixmap(16,16).isNull());
        QVERIFY(action->isCheckable() && action->isChecked());
        QCOMPARE(action->icon().pixmap(16, 16).toImage(),
                 quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Check, false).pixmap(16, 16).toImage());
        const auto rightEdge = more->mapToGlobal(QPoint(more->width(), 0)).x();
        QCOMPARE(more->menu()->geometry().right() + 1, rightEdge);
        action->trigger();
        more->menu()->hide();
        QCOMPARE(clicks,1);
        QVERIFY(!buttons.back()->isChecked());
        strip.resize(2400,45);QTRY_VERIFY(!more->isVisible());for(auto* b:buttons)QVERIFY(!b->isHidden());
    }
    void scriptDdlDeclarationsParticipateInEditorChecks() {
      using namespace quesail;auto token=std::make_shared<std::atomic_bool>(false);
      auto checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN title TEXT;SELECT missing FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);
      QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto &d){return d.error && d.message.contains("missing");}));
      checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);SELECT id FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);QVERIFY(checked.diagnostics.isEmpty());
      checked=checkEditorSql("CREATE TABLE script_owned(id INTEGER);DROP TABLE script_owned;SELECT id FROM script_owned;",DatabaseKind::PostgreSQL,{},{},token);QVERIFY(!checked.diagnostics.isEmpty());QVERIFY(checked.diagnostics.back().error);
      const QString versions = "UPDATE script_owned SET id=1 RETURNING WITH (OLD AS was) was.id;";
      quesail::sql::compiler::ServerVersionOptions server;
      server.postgresMajor = 17;
      checked = checkEditorSql(versions, DatabaseKind::PostgreSQL, {}, {}, token, {}, false, server);
      QVERIFY(std::any_of(checked.diagnostics.begin(), checked.diagnostics.end(), [&](const auto &issue) {
          return issue.error && issue.message.contains("PostgreSQL 18") &&
              versions.mid(issue.begin, issue.end - issue.begin) == "WITH";
      }));
      server.postgresMajor = 18;
      checked = checkEditorSql(versions, DatabaseKind::PostgreSQL, {}, {}, token, {}, false, server);
      QVERIFY(checked.diagnostics.isEmpty());
      const QString oracle = "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER);";
      server = compilerServerVersions(DatabaseKind::Oracle, DatabaseVersion::Auto, DatabaseVersion::Oracle19, "19.27.0");
      checked = checkEditorSql(oracle, DatabaseKind::Oracle, {}, {}, token, {}, false, server);
      QVERIFY(std::any_of(checked.diagnostics.begin(), checked.diagnostics.end(), [&](const auto &issue) {
        return issue.error && issue.message.contains("19.28") &&
            oracle.mid(issue.begin, issue.end - issue.begin) == "IF";
      }));
      server = compilerServerVersions(DatabaseKind::Oracle, DatabaseVersion::Auto, DatabaseVersion::Oracle19, "19.28.0");
      checked = checkEditorSql(oracle, DatabaseKind::Oracle, {}, {}, token, {}, false, server);
      QVERIFY(checked.diagnostics.isEmpty());
    }
    void routineDiagnosticsCheckScopesAndCurrentCatalogWithoutExecuting() {
        using namespace quesail;auto token=std::make_shared<std::atomic_bool>(false);
        auto broken=checkEditorSql("CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN missing_variable;",DatabaseKind::MySQL,"owned","owned",token);
        QVERIFY(std::any_of(broken.diagnostics.begin(),broken.diagnostics.end(),[](const auto &d){return d.error&&d.message.contains("变量");}));
        auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database=snapshot->schema="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        auto checked=checkEditorSql("DELIMITER $$\nCREATE PROCEDURE p(IN v INTEGER) SQL SECURITY INVOKER BEGIN INSERT INTO missing_table(n) VALUES(v); END;$$\nDELIMITER ;",DatabaseKind::MySQL,"owned","owned",token,snapshot);
        QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto &d){return d.metadata&&d.message.contains("未找到该表");}));
        auto good=checkEditorSql("CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;",DatabaseKind::MySQL,"owned","owned",token);
        QVERIFY2(good.diagnostics.isEmpty(),qPrintable(good.status));

        const QString nested =
            "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA\n"
            "BEGIN IF _id > 0 THEN RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id);\n"
            "ELSE RETURN (SELECT SUM(id) FROM t_activity); END IF;\n"
            "IF _id = 0 THEN RETURN 1; END IF; END$$";
        good = checkEditorSql(nested, DatabaseKind::MySQL, "owned", "owned", token);
        QVERIFY2(good.diagnostics.isEmpty(), qPrintable(good.status));
        MetadataObject activity;
        activity.key = activity.name = "t_activity";
        activity.kind = "table";
        activity.database = activity.schema = "owned";
        activity.columns = {{"other_column", "int"}};
        snapshot->objects.append(activity);
        const auto missing = checkEditorSql(nested, DatabaseKind::MySQL, "owned", "owned",
                                            token, snapshot);
        QVERIFY(!missing.diagnostics.isEmpty());
        for (const auto &mark : missing.diagnostics) {
            QVERIFY(mark.metadata);
            QVERIFY(mark.message.contains("字段未找到"));
            QCOMPARE(nested.mid(mark.begin, mark.end - mark.begin), QString("id"));
        }
        const QString cursor =
            "DELIMITER //\nCREATE PROCEDURE p() BEGIN DECLARE v INT; "
            "DECLARE row_cursor CURSOR FOR SELECT 1; FETCH row_cursor INTO v; END//";
        const auto cursorCheck = checkEditorSql(cursor, DatabaseKind::MySQL, "owned", "owned", token);
        QCOMPARE(cursorCheck.diagnostics.size(), 1);
        QVERIFY(!cursorCheck.diagnostics.front().error);
        QVERIFY(cursorCheck.status.contains("游标运行提示"));
        const auto mark = cursorCheck.diagnostics.front();
        QCOMPARE(cursor.mid(mark.begin, mark.end - mark.begin), QString("row_cursor"));
        const QString prepared="CREATE PROCEDURE p() BEGIN PREPARE sample FROM 'SELECT ?,?'; "
            "EXECUTE sample USING @only_one; END;";
        const auto preparedCheck=checkEditorSql(prepared,DatabaseKind::MySQL,"owned","owned",token);
        QCOMPARE(preparedCheck.diagnostics.size(),1);
        const auto preparedMark=preparedCheck.diagnostics.front();
        QVERIFY(!preparedMark.error);
        QVERIFY(preparedCheck.status.contains("预处理语句运行提示"));
        QVERIFY(preparedMark.message.contains("参数个数"));
        QVERIFY(prepared.mid(preparedMark.begin,preparedMark.end-preparedMark.begin).startsWith("EXECUTE sample"));
    }
    void localOptimizationShowsPlansAndPersistsOnlyManualStatistics() {
        QTemporaryDir directory;QVERIFY(directory.isValid());
        const auto path=quesail::localStorePath(directory.path());
        bool complete=false,saved=false;QString failure;int stage=0;QTimer poll;poll.setInterval(30);
        connect(&poll,&QTimer::timeout,this,[&]{
            auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;
            auto* start=dialog->findChild<QToolButton*>("optimizeSqlNow");auto* status=dialog->findChild<QLabel*>("optimizationStatus");
            if(stage==0){if(!start||!status){failure="missing optimization controls";dialog->reject();return;}stage=1;QTest::mouseClick(start,Qt::LeftButton);return;}
            if(!start->isEnabled())return;
            if(!status->text().startsWith("基线")){failure=status->text();dialog->reject();return;}
            auto* tree=dialog->findChild<QTreeWidget*>("optimizationBestPlan");auto* grid=dialog->findChild<QTableView*>("optimizationStatistics");
            if(!tree || !tree->topLevelItemCount() || !grid || grid->model()->rowCount()!=1){failure="plan/statistics absent";dialog->reject();return;}
            if(stage==1){complete=true;grid->model()->setData(grid->model()->index(0,1),"12345");stage=2;QTest::mouseClick(dialog->findChild<QToolButton*>("saveOptimizationStatistics"),Qt::LeftButton);return;}
            saved=true;dialog->accept();
        });poll.start();
        QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,this,[&]{failure="local optimization timed out";if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(10000);
        quesail::sql::compiler::NameResolutionContext context;context.dialect=quesail::sql::compiler::Dialect::PostgreSQL;
        showSqlOptimization(nullptr,context.dialect,"SELECT a.id FROM a WHERE a.id=1;",context,{},path,"owned.optimizer.statistics");poll.stop();deadline.stop();
        QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(complete);QVERIFY(saved);
        quesail::LocalStore store(path);auto bytes=store.document("owned.optimizer.statistics");QVERIFY(bytes);auto tables=QJsonDocument::fromJson(*bytes).object()["tables"].toArray();QCOMPARE(tables.size(),1);QCOMPARE(tables[0].toObject()["rows"].toDouble(),12345.);
    }
    void localOptimizationCanEnableCalciteUnpivot() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTimer poll;
        poll.setInterval(25);
        int stage=0;
        QString failure;
        connect(&poll,&QTimer::timeout,this,[&] {
            auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *start=dialog->findChild<QToolButton*>("optimizeSqlNow");
            auto *status=dialog->findChild<QLabel*>("optimizationStatus");
            auto *calcite=dialog->findChild<QCheckBox*>("optimizationCalciteSyntax");
            auto *best=dialog->findChild<QTreeWidget*>("optimizationBestPlan");
            auto *preview=dialog->findChild<QPlainTextEdit*>("optimizationPlanSql");
            if (!start || !status || !calcite || !best || !preview) {
                failure="Calcite analysis controls missing";
                dialog->reject();
                return;
            }
            if (!start->isEnabled()) return;
            if (stage==0) {
                if (calcite->isChecked()) {
                    failure="Calcite syntax enabled by default";
                    dialog->reject();
                    return;
                }
                stage=1;
                start->click();
            } else if (stage==1) {
                if (!status->text().startsWith("无法完成本地优化")) {
                    failure=status->text();
                    dialog->reject();
                    return;
                }
                calcite->setChecked(true);
                stage=2;
                start->click();
            } else {
                QTreeWidgetItemIterator it(best);
                for (; *it; ++it)
                    if ((*it)->text(0).contains("unpivot",Qt::CaseInsensitive)) break;
                if (*it && preview->isReadOnly() &&
                    preview->toPlainText().contains("CROSS JOIN LATERAL",Qt::CaseInsensitive))
                    stage=3;
                else failure="UNPIVOT plan SQL missing: "+preview->placeholderText();
                dialog->accept();
            }
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline,&QTimer::timeout,this,[&] {
            failure="Calcite analysis timed out";
            if (auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
        });
        poll.start();
        deadline.start(10000);
        quesail::sql::compiler::NameResolutionContext context;
        context.dialect=quesail::sql::compiler::Dialect::PostgreSQL;
        showSqlOptimization(nullptr,context.dialect,
            "SELECT u.* FROM (VALUES (1,2,3,4)) s(q1,v1,q2,v2) "
            "UNPIVOT ((total,units) FOR (label,period) IN ((q1,v1),(q2,v2))) u",
            context,{},quesail::localStorePath(directory.path()),"owned.optimizer.calcite");
        QVERIFY2(failure.isEmpty(),qPrintable(failure));
        QCOMPARE(stage,3);
    }
    void calciteEditorSyntaxAndCompletionFollowAnalysisContext() {
        SqlEditor editor;
        auto *completion=editor.findChild<SqlCompletionController*>();
        QVERIFY(completion);
        QSignalSpy ready(completion,&SqlCompletionController::ready);
        const auto labels=[&] {
            QStringList result;
            const auto snapshot=qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0));
            for (const auto &item:snapshot.items) result.push_back(item.label);
            return result;
        };
        editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
        editor.setPlainText("SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) UNPIVOT INC");
        editor.moveCursor(QTextCursor::End);
        completion->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(!labels().contains("INCLUDE NULLS"));
        editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL,{},{},true);
        completion->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(labels().contains("INCLUDE NULLS"));
        editor.setPlainText("SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                            "UNPIVOT INCLUDE NULLS (total FOR label IN (q1,q2)) u");
        QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("未发现问题"),3000);
        QVERIFY(editor.diagnostics().isEmpty());
        editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
        QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(),3000);
        editor.setDiagnosticContext(quesail::DatabaseKind::OceanBaseOracle);
        editor.setPlainText("SELECT rownu");
        editor.moveCursor(QTextCursor::End);
        completion->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(labels().contains("ROWNUM"));
    }
    void extendedEditorChecksAndCompletesNativeSyntax() {
        using quesail::DatabaseKind;
        SqlEditor editor;
        auto* completion = editor.findChild<SqlCompletionController*>();
        QVERIFY(completion);
        QSignalSpy ready(completion, &SqlCompletionController::ready);
        auto request = [&](const QString& text) {
            ready.clear();
            editor.setPlainText(text);
            editor.moveCursor(QTextCursor::End);
            completion->request(SqlCompletionController::Activation::Manual);
        };
        editor.setDiagnosticContext(DatabaseKind::MongoDb);
        request("{\"fi");
        QTRY_VERIFY(!ready.isEmpty());
        const auto commands = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
        QVERIFY(!commands.isEmpty());
        QCOMPARE(commands.first().insertText, QString("find\": "));
        request("{\"find\": \"orders\", \"fi");
        QTRY_VERIFY(!ready.isEmpty());
        const auto options = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
        QVERIFY(!options.isEmpty());
        QCOMPARE(options.first().label, "filter");
        editor.setPlainText("{\"find\":\"orders\",\"filter\":[]}");
        QTRY_VERIFY(!editor.diagnostics().isEmpty());
        QVERIFY(editor.diagnostics().first().message.contains("filter"));
        editor.setDiagnosticContext(DatabaseKind::ClickHouse);
        request("SELECT id FROM events PREW");
        QTRY_VERIFY(!ready.isEmpty());
        const auto sqlItems = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
        QVERIFY(std::any_of(sqlItems.begin(), sqlItems.end(),
            [](const auto& item) { return item.label == "PREWHERE"; }));
    }
    void completionUsesExplicitDatabaseScopes() {
        using namespace quesail;
        const auto makeSnapshot = [](QString database, QString table, QString column) {
            auto snapshot = std::make_shared<MetadataSnapshot>();
            snapshot->driver = DatabaseKind::MySQL;
            snapshot->database = database;
            snapshot->searchPath = {database};
            snapshot->profileId = "owned-profile";
            snapshot->identity = "owned-identity";
            snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
            snapshot->verified = snapshot->tablesComplete = snapshot->columnsComplete = true;
            MetadataObject object;
            object.kind = "table";
            object.database = object.schema = database;
            object.name = std::move(table);
            object.columns = {{std::move(column), "varchar(40)"}};
            snapshot->objects.push_back(std::move(object));
            return snapshot;
        };
        auto primary = makeSnapshot("active", "active_orders", "active_label");
        auto related = makeSnapshot("archive", "archived_orders", "receipt_code");
        auto unrelated = makeSnapshot("private", "private_orders", "private_number");
        unrelated->profileId = "another-profile";
        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::MySQL, "active", {});
        editor.setMetadataSnapshot(primary, {related, unrelated});
        auto* controller = editor.findChild<SqlCompletionController*>();
        QVERIFY(controller);
        QSignalSpy ready(controller, &SqlCompletionController::ready);
        const auto request = [&](QString text) {
            const auto end = text.indexOf('|');
            text.remove(end, 1);
            editor.setPlainText(text);
            auto cursor = editor.textCursor();
            cursor.setPosition(int(end));
            editor.setTextCursor(cursor);
            ready.clear();
            controller->request(SqlCompletionController::Activation::Manual);
        };
        const auto contains = [&](const QString &name) {
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            return std::any_of(result.items.begin(), result.items.end(),
                               [&](const auto &item) { return item.label == name; });
        };
        request("SELECT * FROM archive.arch|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(contains("archived_orders"));
        request("SELECT o.rece| FROM archive.archived_orders o");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(contains("receipt_code"));
        request("SELECT * FROM private.pri|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(!contains("private_orders"));
        request("SELECT * FROM arch|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(!contains("archived_orders"));
        auto invalidated = std::make_shared<MetadataSnapshot>(*related);
        invalidated->invalidated = true;
        editor.setMetadataSnapshot(primary, {invalidated});
        request("SELECT * FROM archive.arch|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(!contains("archived_orders"));
    }
    void privilegeColumnsCompleteWhenOpeningTheList() {
        using namespace quesail;
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = DatabaseKind::PostgreSQL;
        snapshot->database = "owned";
        snapshot->schema = "public";
        snapshot->searchPath = {"public"};
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->tablesComplete = snapshot->columnsComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.name = "orders";
        table.columns = {{"order_total", "decimal"}};
        snapshot->objects.push_back(std::move(table));

        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL, snapshot->database, snapshot->schema);
        editor.setMetadataSnapshot(snapshot);
        const QString text = "GRANT SELECT ) ON public.orders TO auditor;";
        editor.setPlainText(text);
        auto cursor = editor.textCursor();
        cursor.setPosition(int(text.indexOf(')')));
        editor.setTextCursor(cursor);
        editor.resize(800, 500);
        editor.show();
        editor.activateWindow();
        editor.setFocus();

        auto *popup = editor.findChild<QTreeView *>("sqlCompletionPopup");
        QVERIFY(popup);
        QTest::keyClicks(&editor, "(");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("order_total"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), QString("GRANT SELECT (order_total) ON public.orders TO auditor;"));
    }
    void completionReplacementPreservesUnicodeDocumentOffsets() {
        using namespace quesail;
        auto metadata=std::make_shared<MetadataSnapshot>();
        metadata->driver=DatabaseKind::PostgreSQL;
        metadata->database="owned";
        metadata->schema="public";
        metadata->searchPath={"public"};
        metadata->refreshedMs=QDateTime::currentMSecsSinceEpoch();
        metadata->verified=metadata->tablesComplete=metadata->columnsComplete=true;
        MetadataObject table;
        table.kind="table";
        table.database="owned";
        table.schema="public";
        table.name="users";
        table.columns={{"display_name","text"},{"display_order","integer"}};
        metadata->objects.push_back(table);
        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");
        editor.setMetadataSnapshot(metadata);
        const QString text="-- 中文 😀\nSELECT u.disp FROM users u";
        editor.setPlainText(text);
        auto cursor=editor.textCursor();
        const auto start=text.indexOf("disp");
        cursor.setPosition(int(start+4));
        editor.setTextCursor(cursor);
        auto *controller=editor.findChild<SqlCompletionController*>();
        QVERIFY(controller);
        QSignalSpy ready(controller,&SqlCompletionController::ready);
        controller->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto output=qvariant_cast<EditorCompletionResult>(ready.takeFirst().at(0));
        int matches=0;
        for (const auto &item:output.items)
            if (item.label=="display_name" || item.label=="display_order") {
                QCOMPARE(item.begin,start);
                QCOMPARE(item.end,start+4);
                QCOMPARE(text.mid(item.begin,item.end-item.begin),QString("disp"));
                ++matches;
            }
        QCOMPARE(matches,2);
    }
    void mysqlObjectCompletionRefreshesAsMetadataArrives() {
        using namespace quesail;
        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::MySQL, "owned");
        editor.setPlainText("USE owned_ne");
        editor.moveCursor(QTextCursor::End);
        auto *controller = editor.findChild<SqlCompletionController*>();
        QVERIFY(controller);
        QSignalSpy ready(controller, &SqlCompletionController::ready);
        controller->request(SqlCompletionController::Activation::Manual);
        QTRY_COMPARE(ready.count(), 1);
        const auto initial = qvariant_cast<EditorCompletionResult>(ready.takeFirst().front());
        QVERIFY(std::none_of(initial.items.begin(), initial.items.end(), [](const auto &item) {
            return item.kind == "database";
        }));

        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = DatabaseKind::MySQL;
        snapshot->database = "owned";
        snapshot->verified = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject database;
        database.name = "owned_next";
        database.kind = "database";
        database.database = snapshot->database;
        snapshot->objects << database;
        editor.setMetadataSnapshot(snapshot);
        QTRY_COMPARE(ready.count(), 1);
        const auto refreshed = qvariant_cast<EditorCompletionResult>(ready.takeFirst().front());
        QVERIFY(std::any_of(refreshed.items.begin(), refreshed.items.end(), [](const auto &item) {
            return item.kind == "database" && item.label == "owned_next";
        }));
        QCOMPARE(editor.toPlainText(), QString("USE owned_ne"));
    }
    void automaticCompletionAcceptsEnterAndResumesAfterEscape() {
        SqlEditor editor;editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);editor.resize(800,500);editor.show();editor.activateWindow();editor.setFocus();
        auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");QVERIFY(popup);QSignalSpy completionReady(editor.findChild<SqlCompletionController*>(),&SqlCompletionController::ready);
        QTest::keyClicks(&editor,"S");QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(),QString("SELECT"));
        const auto caretBottom=editor.viewport()->mapToGlobal(editor.cursorRect().bottomLeft()).y();
        QVERIFY(popup->mapToGlobal(QPoint()).y()>=caretBottom+24);
        QTest::keyClicks(&editor,"EL");QTRY_VERIFY(completionReady.count()>=2);QTRY_VERIFY(popup->isVisible());QCOMPARE(editor.toPlainText(),QString("SEL"));
        auto selected=popup->currentIndex();QVERIFY(selected.isValid());
        auto expected=selected.data(Qt::UserRole).toString();
        QTest::keyClick(&editor,Qt::Key_Return);QCOMPARE(editor.toPlainText(),expected);QVERIFY(!popup->isVisible());
        editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 active=%2 text=%3 status=%4 rows=%5").arg(editor.hasFocus()).arg(editor.isActiveWindow()).arg(editor.toPlainText()).arg(editor.property("sqlCompletionStatus").toString()).arg(popup->model()->rowCount())));
        QTest::keyClick(&editor,Qt::Key_Escape);QVERIFY(!popup->isVisible());QCOMPARE(editor.toPlainText(),QString("S"));
        QTest::qWait(100);QVERIFY(!popup->isVisible());
        QTest::keyClicks(&editor,"E");QTRY_VERIFY(popup->isVisible());QCOMPARE(editor.toPlainText(),QString("SE"));
        expected=popup->currentIndex().data(Qt::UserRole).toString();
        QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),expected);
        editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 active=%2 text=%3 status=%4 rows=%5").arg(editor.hasFocus()).arg(editor.isActiveWindow()).arg(editor.toPlainText()).arg(editor.property("sqlCompletionStatus").toString()).arg(popup->model()->rowCount())));
        QTest::keyClick(&editor,Qt::Key_Return,Qt::ShiftModifier);QCOMPARE(editor.toPlainText(),QString("S\n"));
        editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTest::keyClick(&editor,Qt::Key_Escape);QTest::qWait(150);QVERIFY(!popup->isVisible());QCOMPARE(editor.toPlainText(),QString("S"));QTest::keyClicks(&editor,"E");QTRY_VERIFY(popup->isVisible());QTest::keyClick(&editor,Qt::Key_Escape);
        editor.setPlainText("SELECT '");auto stringCursor=editor.textCursor();stringCursor.movePosition(QTextCursor::End);editor.setTextCursor(stringCursor);QTest::keyClicks(&editor,"x");QTest::qWait(150);QVERIFY(!popup->isVisible());
        editor.applyPreferences(12,4,false,false,1);editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"SEL");QTest::qWait(250);QVERIFY(!popup->isVisible());
    }
    void projectionCompletionAfterSpaceAndSharedPreviewHighlighting() {
        SqlEditor editor;
        editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
        editor.resize(800,500);
        editor.show();
        editor.activateWindow();
        editor.setFocus();
        auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");
        QVERIFY(popup);
        QTest::keyClicks(&editor,"SELECT ");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(),QString("* FROM"));
        QTest::keyClick(&editor,Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(),QString("SELECT * FROM table_name"));
        QCOMPARE(editor.textCursor().selectedText(),QString("table_name"));
        QTest::keyClicks(&editor,"items ");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(),QString("WHERE"));
        QTest::keyClick(&editor,Qt::Key_Escape);
        QVERIFY(!popup->isVisible());
        QCOMPARE(editor.toPlainText(),QString("SELECT * FROM items "));

        SqlReadOnlyView preview;
        preview.setDatabaseKind(quesail::DatabaseKind::SQLServer);
        preview.setPlainText(QString::fromUtf8("CREATE TABLE [表名] (id INT);"));
        preview.show();
        QTRY_VERIFY(preview.document()->firstBlock().layout()->formats().size()>=3);
        QVERIFY(preview.isReadOnly());
        QCOMPARE(preview.document()->documentMargin(), qreal(0));
        QCOMPARE(preview.cursorRect(QTextCursor(preview.document())).topLeft(), QPoint(0, 0));
        const auto formats=preview.document()->firstBlock().layout()->formats();
        const auto typeStart=preview.toPlainText().indexOf("INT");
        QVERIFY(std::any_of(formats.begin(),formats.end(),[typeStart](const auto& format) {
            return format.start==typeStart && format.length==3;
        }));
    }
    void erToolbarTogglesCommentsForAllTables() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ErPane pane(dir.path());
        quesail::er::Project project;
        quesail::TableDefinition annotated;
        annotated.node.kind = "table";
        annotated.node.object = "annotated";
        quesail::TableColumn column;
        column.type = "INTEGER";
        column.comment = "字段说明";
        for (int i = 1; i <= 5; ++i) {
            column.name = QString("field_%1").arg(i);
            annotated.columns.push_back(column);
        }
        project.add(annotated);
        auto plain = annotated;
        plain.node.object = "plain";
        column.comment.clear();
        plain.columns = {column};
        project.add(plain);
        pane.useProject(std::move(project));
        pane.resize(1150,750);
        pane.show();

        auto* comments = pane.findChild<QToolButton*>("erToggleComments");
        auto* list = pane.findChild<QListView*>("erTableList");
        auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane.findChild<QWidget*>("erCanvas"));
        QVERIFY(comments && comments->isVisible() && comments->isEnabled());
        list->setCurrentIndex(list->model()->index(0,0));
        QVERIFY(comments->isEnabled());
        const auto collapsed = canvas->arrangement().boxes[0];
        canvas->zoom(.2);
        QTest::mouseClick(comments,Qt::LeftButton);
        QCOMPARE(comments->text(),QString("隐藏注释"));
        QVERIFY(comments->isChecked());
        QVERIFY(canvas->arrangement().boxes[0].height() > collapsed.height());

        list->setCurrentIndex(list->model()->index(1,0));
        QVERIFY(comments->isEnabled());
        QVERIFY(comments->isChecked());
        QVERIFY(canvas->annotationsVisible());
        list->setCurrentIndex(list->model()->index(0,0));
        QVERIFY(comments->isChecked());
        QTest::mouseClick(comments,Qt::LeftButton);
        QCOMPARE(canvas->arrangement().boxes[0],collapsed);
        QTest::mouseClick(comments,Qt::LeftButton);
        QTest::keyClick(canvas,Qt::Key_Escape);
        QVERIFY(!comments->isChecked());
        QCOMPARE(comments->text(),QString("显示注释"));
        QVERIFY(!pane.dirty());
    }
    void erDragKeepsPointerPositionWithExpandedComments() {
        quesail::er::Project project;
        for(int i=0;i<3;++i) {
            quesail::TableDefinition t;t.node.kind="table";t.node.object=QString("table_%1").arg(i);t.comment="表注释";
            for(int j=0;j<8;++j) {quesail::TableColumn c;c.name=QString("field_%1").arg(j);c.type="INTEGER";c.comment="字段注释";t.columns.push_back(c);}
            project.add(t);
        }
        auto graph=quesail::er::makeGraph(project);auto scene=quesail::er::arrange(project,graph);quesail::er::SpatialIndex index;index.reset(scene);
        quesail::ui::er::Canvas canvas;canvas.resize(1000,700);canvas.show();
        qreal scale=1;canvas.zoomed=[&](qreal value){scale=value;};
        canvas.reset(project,graph,scene,index);canvas.setAnnotationsVisible(true);canvas.select(1,true);
        const auto before=canvas.arrangement().boxes[1].topLeft();
        const QPoint start=canvas.rect().center(),delta(103,47);
        bool moved=false;
        canvas.moved=[&](int i,const QPointF& position){project.entities[i].position=position;moved=true;};
        QTest::mousePress(&canvas,Qt::LeftButton,Qt::NoModifier,start);
        QMouseEvent move(QEvent::MouseMove,start+delta,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&canvas,&move);
        const auto during=canvas.arrangement().boxes[1].topLeft();
        QTest::mouseRelease(&canvas,Qt::LeftButton,Qt::NoModifier,start+delta);
        QVERIFY(moved);QCOMPARE(canvas.arrangement().boxes[1].topLeft(),during);
        QVERIFY(QLineF(during,before+QPointF(delta)/scale).length()<2);
        scene=quesail::er::arrange(project,graph);index.reset(scene);canvas.reset(project,graph,scene,index,true);
        QCOMPARE(canvas.arrangement().boxes[1].topLeft(),during);
    }
    void erComparisonUsesOwnedDatabaseWithoutOverwritingModel() {
        using namespace quesail;
        QTemporaryDir dir;
        ConnectionProfile profile;profile.driver=DatabaseKind::SQLite;profile.database=quesail::test::sqliteFixture(dir.path());
        auto db=connectDatabase(profile);const auto token=cancellation();
        QVERIFY(db->execute("CREATE TABLE audit_er_compare(id INTEGER PRIMARY KEY)",{},token).error.isEmpty());
        CatalogNode node;node.kind="table";node.object="audit_er_compare";node.schema="main";node.database=profile.database;
        er::Project model;model.driver=profile.driver;model.schema="main";model.add(readTableDefinition(*db,profile,node,token),true);
        ErPane pane(dir.path());pane.useProject(model);pane.show();
        QVERIFY(db->execute("ALTER TABLE audit_er_compare ADD COLUMN added TEXT",{},token).error.isEmpty());
        er::ImportOptions options;options.schema="main";
        pane.compareWith(profile,options);
        QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<QDialog*>("erComparisonResult"),10000);
        auto* tree=pane.findChild<QTreeWidget*>("erComparisonTree");QVERIFY(tree && tree->topLevelItemCount()>0);
        QCOMPARE(pane.project().entities[0].table.columns.size(),1);QVERIFY(!pane.dirty());
    }
    void mysqlStringInsertInWhileHasNoEditorError() {
        const QString sql="CREATE PROCEDURE audit_loop() BEGIN DECLARE i INT DEFAULT 1; DECLARE s2_len INT DEFAULT 10; DECLARE cv1 VARBINARY(255) DEFAULT ''; WHILE i <= s2_len DO SET cv1 = INSERT(cv1, i + 1, 1, CHAR(i)); SET i = i + 1; END WHILE; END;";
        const auto checked=checkEditorSql(sql,quesail::DatabaseKind::MySQL,{}, {},std::make_shared<std::atomic_bool>(false));
        for(const auto& d:checked.diagnostics) QVERIFY2(!d.error,qPrintable(d.message));
    }
    void erCanvasEditingWaitsForMouseRelease() {
        QTemporaryDir directory;
        ErPane pane(directory.path());
        quesail::er::Project project;
        quesail::TableDefinition table;
        table.node.kind = "table";
        table.node.object = "owned";
        project.add(table);
        pane.useProject(std::move(project));
        pane.resize(1150,750);
        pane.show();
        auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane.findChild<QWidget*>("erCanvas"));
        canvas->select(0,true);
        checkDialogAfterMouseRelease(canvas,canvas->rect().center(),"编辑模型对象");
    }

    void erListEditingWaitsForMouseRelease() {
        QTemporaryDir directory;
        ErPane pane(directory.path());
        quesail::er::Project project;
        quesail::TableDefinition table;
        table.node.kind = "table";
        table.node.object = "owned";
        project.add(table);
        pane.useProject(std::move(project));
        pane.show();
        auto* list = pane.findChild<QListView*>("erTableList");
        const auto point = list->visualRect(list->model()->index(0,0)).center();
        checkDialogAfterMouseRelease(list->viewport(),point,"编辑模型对象");
    }

    void erWorkspaceImportsLocatesEditsAndRestores() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            MainWindow window(withSqliteFixture(dir.path()));
            window.show();
            const auto p = quesail::ProfileStore(quesail::localStorePath(dir.path())).load().front();
            auto db = quesail::connectDatabase(p);
            const auto token = quesail::cancellation();
            for (const auto* sql : {"CREATE TABLE er_parent (id INTEGER PRIMARY KEY, name TEXT, address TEXT, city TEXT, postcode TEXT, phone TEXT)",
                 "CREATE TABLE er_child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES er_parent(id))"}) {
                const auto result = db->execute(sql,{},token);
                QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            }
            auto* tabs = window.findChild<QTabWidget*>("queryTabs");
            auto* originalQuery = tabs->currentWidget();
            window.findChild<QAction*>("menuReverseErModel")->trigger();
            auto* dialog = window.findChild<QDialog*>("erImportDialog");
            QVERIFY(dialog && dialog->isVisible());
            QVERIFY(!QApplication::activeModalWidget());
            QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);
            QVERIFY(tabs->currentWidget() != originalQuery);
            auto* names = dialog->findChild<QLineEdit*>("erImportNames");
            auto* buttons = dialog->findChild<QDialogButtonBox*>();
            QVERIFY(names && buttons);
            names->setText("er_parent, er_child");
            const QPointer<QDialog> importDialog(dialog);
            bool formGoneBeforeTab = false;
            const auto tabOpened = connect(tabs,&QTabWidget::currentChanged,&window,[&] {
                if (qobject_cast<ErPane*>(tabs->currentWidget()))
                    formGoneBeforeTab = !importDialog;
            });
            auto* import = buttons->button(QDialogButtonBox::Save);
            QTest::mouseClick(import,Qt::LeftButton);
            QVERIFY(importDialog && importDialog->isVisible());
            QVERIFY(!import->isEnabled());
            QTRY_VERIFY(window.findChild<ErPane*>());
            disconnect(tabOpened);
            QVERIFY(formGoneBeforeTab);
            auto* pane = window.findChild<ErPane*>();
            QVERIFY(!QApplication::activeModalWidget());
            const auto clickTab = [&](QWidget* target) {
                auto* bar = tabs->tabBar();
                const auto tab = bar->tabRect(tabs->indexOf(target));
                QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                                  bar->mapTo(&window,QPoint(tab.left()+12,tab.center().y())));
            };
            clickTab(originalQuery);
            QCOMPARE(tabs->currentWidget(),originalQuery);
            QTRY_COMPARE(pane->project().entities.size(),2);
            QCOMPARE(tabs->currentWidget(),originalQuery);
            clickTab(pane);
            QCOMPARE(tabs->currentWidget(),pane);
            auto* tree = window.findChild<QTreeWidget*>("connectionTree");
            auto* root = tree->topLevelItem(0);
            const auto clickDisclosure = [&](QTreeWidgetItem* item) {
                const auto row = tree->visualItemRect(item);
                const QPoint arrow(row.left()-tree->indentation()/2,row.center().y());
                QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                                  tree->viewport()->mapTo(&window,arrow));
            };
            QVERIFY(!root->isExpanded());
            clickDisclosure(root);
            QTRY_COMPARE(root->childCount(),1);
            auto* database = root->child(0);
            clickDisclosure(database);
            QTRY_VERIFY(database->childCount() > 0);
            clickDisclosure(database);
            QVERIFY(!database->isExpanded());
            QCOMPARE(tabs->currentWidget(),pane);

#ifdef Q_OS_MACOS
            // Cocoa menus are tracked natively; the offscreen platform permits
            // a programmatic dismissal once the navigation menu is observed.
            if (QGuiApplication::platformName() != "cocoa") {
#endif
                QSignalSpy menuRequests(tree,&QWidget::customContextMenuRequested);
                QTimer closeMenu;
                connect(&closeMenu,&QTimer::timeout,&window,[] {
                    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                    if (menu && menu->objectName() == "nodeContextMenu")
                        menu->close();
                });
                closeMenu.start(10);
                const auto at = tree->viewport()->mapTo(&window,tree->visualItemRect(database).center());
                QTest::mouseClick(window.windowHandle(),Qt::RightButton,Qt::NoModifier,at);
                QTRY_VERIFY(!menuRequests.isEmpty());
                QCoreApplication::processEvents();
                QCOMPARE(menuRequests.size(),1);
                QCOMPARE(tree->currentItem(),database);
                QVERIFY(!QApplication::activePopupWidget());
#ifdef Q_OS_MACOS
            }
#endif

            auto* list = pane->findChild<QListView*>("erTableList");
            auto* search = pane->findChild<QLineEdit*>("erSearch");
            auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane->findChild<QWidget*>("erCanvas"));
            search->setText("child");
            QTRY_COMPARE(list->model()->rowCount(),1);
            list->setCurrentIndex(list->model()->index(0,0));
            QCOMPARE(list->currentIndex().data().toString(),QString("er_child"));
            const auto& entities = pane->project().entities;
            const auto target = std::find_if(entities.cbegin(),entities.cend(),[](const auto& e){ return e.table.node.object == "er_parent"; });
            QVERIFY(target!=entities.cend());
            qreal zoom = 0;
            const auto updateZoom = canvas->zoomed;
            canvas->zoomed = [&](qreal scale) { zoom = scale; updateZoom(scale); };
            canvas->select(int(target-entities.cbegin()),true);
            QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,canvas->rect().center());
            QCOMPARE(list->currentIndex().data().toString(),QString("er_parent"));
            QVERIFY(search->text().isEmpty());
            const int targetIndex = int(target-entities.cbegin());
            const auto collapsed = canvas->arrangement().boxes[targetIndex];
            const auto link = canvas->rect().center() + QPoint(0,qRound((quesail::er::cardHeight/2-12)*zoom));
            QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,link);
            const auto expanded = canvas->arrangement().boxes[targetIndex];
            QCOMPARE(expanded.topLeft(),collapsed.topLeft());
            QCOMPARE(expanded.width(),collapsed.width());
            QVERIFY(expanded.height() > collapsed.height());
            QVERIFY(!QApplication::activePopupWidget());
            QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,link+QPoint(0,qRound((expanded.height()-collapsed.height())*zoom)));
            QCOMPARE(canvas->arrangement().boxes[targetIndex],collapsed);
            canvas->zoomed = updateZoom;

            QTimer::singleShot(30,&window,[] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                auto* name = dialog->findChild<QLineEdit*>("tableName");
                auto* buttons = dialog->findChild<QDialogButtonBox*>();
                if (!name || !buttons) { dialog->reject(); return; }
                name->setText("sales_note");
                buttons->button(QDialogButtonBox::Save)->click();
            });
            QTest::mouseClick(pane->findChild<QToolButton*>("erNewTable"),Qt::LeftButton);
            QCOMPARE(pane->project().entities.size(),3);
            QCOMPARE(pane->project().entities.back().table.node.object,QString("sales_note"));
            QString generated;
            QElapsedTimer timeout;
            timeout.start();
            QTimer previewDriver;
            connect(&previewDriver,&QTimer::timeout,&window,[&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                if (auto* text = dialog->findChild<QPlainTextEdit*>("erDdlPreview")) generated = text->toPlainText();
                if (!generated.isEmpty() || timeout.elapsed()>4000) dialog->reject();
            });
            previewDriver.start(15);
            QTest::mouseClick(pane->findChild<QToolButton*>("erDDL"),Qt::LeftButton);
            previewDriver.stop();
            QVERIFY(generated.contains("CREATE TABLE \"main\".\"sales_note\""));
            const auto capture = qEnvironmentVariable("QUESAIL_TEST_ER_WORKSPACE_SCREENSHOT");
            if (!capture.isEmpty()) {
                QTest::mouseClick(pane->findChild<QToolButton*>("erFit"),Qt::LeftButton);
                QVERIFY(pane->grab().save(capture));
            }
            QVERIFY(window.close());
        }
        MainWindow restored(withSqliteFixture(dir.path()));
        auto* pane = restored.findChild<ErPane*>();
        QVERIFY(pane);
        QTRY_COMPARE(pane->project().entities.size(),3);
        QVERIFY(pane->dirty());
    }
    void tableDoubleClickKeepsWorkspaceTabsAndBranchesInteractive() {
        QTemporaryDir dir;
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        window.activateWindow();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        auto* original=tabs->currentWidget();
        auto* root=tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(),1);
        auto* database=root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount()>0);
        auto* folder=database->child(0);
        folder->setExpanded(true);
        QTRY_VERIFY(folder->childCount()>0);
        auto* table=folder->child(0);
        QCOMPARE(table->data(0,Qt::UserRole+2).value<quesail::CatalogNode>().kind,QString("table"));

        const auto point=tree->visualItemRect(table).center();
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QSignalSpy activated(tree,&QTreeWidget::itemDoubleClicked);
        QTest::mouseDClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QCOMPARE(activated.count(),1);
        QCOMPARE(tabs->currentWidget(),original);
        QTest::mouseRelease(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QTRY_VERIFY(dynamic_cast<DataPane*>(tabs->currentWidget()));
        const auto previewIndex=tabs->currentIndex();
        auto clickWindow=[&](QWidget* widget,QPoint at) {
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,widget->mapTo(&window,at));
        };
        auto* bar=tabs->tabBar();
        const auto initialTab=bar->tabRect(tabs->indexOf(original));
        clickWindow(bar,{initialTab.left()+12,initialTab.center().y()});
        QCOMPARE(tabs->currentWidget(),original);
        auto* close=bar->tabButton(previewIndex,QTabBar::RightSide);
        QVERIFY(close);
        clickWindow(close,close->rect().center());
        QTRY_COMPARE(tabs->count(),1);

        const auto row=tree->visualItemRect(folder);
        clickWindow(tree->viewport(),{row.left()-tree->indentation()/2,row.center().y()});
        QVERIFY(!folder->isExpanded());
        clickWindow(tree->viewport(),{row.left()-tree->indentation()/2,row.center().y()});
        QVERIFY(folder->isExpanded());
    }
    void navigationRowsFillTheViewportAndKeepLongNamesScrollable() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1200, 780);
        window.show();
        auto *splitter = window.findChild<QSplitter *>("workspaceSplitter");
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *row = tree->topLevelItem(0);
        QVERIFY(row);

        for (int width : {510, 275}) {
            splitter->setSizes({width, 1200 - width});
            QTRY_COMPARE(tree->columnWidth(0), tree->viewport()->width());
            const auto farEdge = QPoint(tree->viewport()->width() - 4, tree->visualItemRect(row).center().y());
            QCOMPARE(tree->itemAt(farEdge), row);
        }

        const auto point = QPoint(tree->viewport()->width() - 4, tree->visualItemRect(row).center().y());
        tree->clearSelection();
        const auto before = tree->viewport()->grab();
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QCOMPARE(tree->currentItem(), row);
        QVERIFY(row->isSelected());
        const auto after = tree->viewport()->grab();
        const auto pixel = point * after.devicePixelRatio();
        QVERIFY(after.toImage().pixelColor(pixel) != before.toImage().pixelColor(pixel));

        const auto name = row->text(0);
        row->setText(0, QString(180, 'W'));
        QTRY_VERIFY(tree->horizontalScrollBar()->maximum() > 0);
        QVERIFY(tree->columnWidth(0) > tree->viewport()->width());
        row->setText(0, name);
        QTRY_COMPARE(tree->columnWidth(0), tree->viewport()->width());
        QTRY_COMPARE(tree->horizontalScrollBar()->maximum(), 0);
    }

    void navigationDoubleClickTogglesWithoutClosingItsSession_data() {
        QTest::addColumn<bool>("connectionNode");
        QTest::newRow("connection") << true;
        QTest::newRow("database") << false;
    }

    void navigationDoubleClickTogglesWithoutClosingItsSession() {
        QFETCH(bool, connectionNode);
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
        auto *service = window.findChild<quesail::QueryService *>();
        auto *connection = navigation->connectionItem("sqlite-fixture");
        auto *node = connection;
        if (!connectionNode) {
            connection->setExpanded(true);
            QTRY_COMPARE(connection->childCount(), 1);
            node = connection->child(0);
        }
        const auto isOpen = [&] {
            return connectionNode ? service->isConnected("sqlite-fixture")
                                  : navigation->namespaceOpen(node);
        };
        const auto doubleClickNode = [&] {
            const auto point = tree->visualItemRect(node).center();
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            QTest::mouseRelease(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        };

        QVERIFY(!node->isExpanded());
        doubleClickNode();
        QTRY_VERIFY(node->isExpanded());
        QTRY_VERIFY(node->childCount() > 0);
        QVERIFY(isOpen());
        const auto firstChild = navigation->indexFor(node->child(0));
        const auto sessions = service->sessionCount();
        QVERIFY(sessions > 0);
        QSignalSpy catalogResults(service, &quesail::QueryService::catalogCompleted);

        doubleClickNode();
        QTRY_VERIFY(!node->isExpanded());
        QVERIFY(firstChild.isValid());
        QVERIFY(isOpen());
        QCOMPARE(service->sessionCount(), sessions);

        doubleClickNode();
        QTRY_VERIFY(node->isExpanded());
        QCOMPARE(navigation->indexFor(node->child(0)), firstChild);
        QVERIFY(!service->catalogBusy());
        QCOMPARE(catalogResults.count(), 0);
    }

    void navigationIconsKeepTheirArtworkAndDimWhenClosed() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto settings = ObjectNavigationSettings{};
        settings.showCounts = false;
        navigation->setObjectNavigationSettings(settings);
        auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
        auto *service = window.findChild<quesail::QueryService *>();
        auto *connection = navigation->connectionItem("sqlite-fixture");
        QVERIFY(connection);

        const auto paintRow = [&](QTreeWidgetItem *item, QAbstractItemDelegate* delegate) {
            QStyleOptionViewItem option;
            option.initFrom(tree);
            option.widget = tree;
            option.rect = QRect(0, 0, 200, 28);
            option.decorationSize = QSize(16, 16);
            option.state = QStyle::State_Enabled;
            QImage row(option.rect.size(), QImage::Format_RGB32);
            row.fill(Qt::white);
            {
                QPainter painter(&row);
                delegate->paint(&painter, option, navigation->indexFor(item));
            }
            return row;
        };
        const auto paintIcon = [&](QTreeWidgetItem *item) {
            return paintRow(item, tree->itemDelegate()).copy(0, 0, 24, 28);
        };
        const auto contrast = [](const QImage &icon) {
            int darkness = 0;
            for (int y = 0; y < icon.height(); ++y)
                for (int x = 0; x < icon.width(); ++x)
                    darkness += 255 - qGray(icon.pixel(x, y));
            return darkness;
        };

        const auto sqliteIcon = QIcon(":/database-icons/sqlite.png").pixmap(16, 16).toImage();
        QCOMPARE(connection->icon(0).pixmap(16, 16).toImage(), sqliteIcon);
        const auto connectionIcon = connection->icon(0).cacheKey();
        const auto closedConnection = paintIcon(connection);
        navigation->openConnection(connection);
        QTRY_COMPARE(connection->childCount(), 1);
        QVERIFY(service->isConnected("sqlite-fixture"));
        QCOMPARE(connection->icon(0).cacheKey(), connectionIcon);
        const auto openConnection = paintIcon(connection);
        QVERIFY(contrast(closedConnection) > 0);
        QVERIFY(contrast(closedConnection) < contrast(openConnection));
        quesail::ui::EnlargedItemIconDelegate standardDelegate;
        const auto standard = paintRow(connection, &standardDelegate);
        const auto navigationRow = paintRow(connection, tree->itemDelegate());
        QCOMPARE(navigationRow.copy(24, 0, 176, 28), standard.copy(24, 0, 176, 28));
        QStyleOptionViewItem geometry;
        geometry.widget = tree;
        geometry.decorationSize = QSize(16, 16);
        const auto index = navigation->indexFor(connection);
        QCOMPARE(tree->itemDelegate()->sizeHint(geometry, index),
                 standardDelegate.sizeHint(geometry, index));

        auto *database = connection->child(0);
        const QIcon databaseGlyph(":/navigation-icons/database.png");
        QVERIFY(!databaseGlyph.pixmap(16, 16).isNull());
        QCOMPARE(database->icon(0).pixmap(16, 16).toImage(), databaseGlyph.pixmap(16, 16).toImage());
        const auto databaseIcon = database->icon(0).cacheKey();
        const auto closedDatabase = paintIcon(database);
        navigation->openDatabase(database);
        QTRY_VERIFY(navigation->namespaceOpen(database));
        QCOMPARE(database->icon(0).cacheKey(), databaseIcon);
        const QIcon tableGlyph(":/navigation-icons/table.png");
        QVERIFY(!tableGlyph.pixmap(16, 16).isNull());
        QCOMPARE(database->child(0)->icon(0).pixmap(16, 16).toImage(), tableGlyph.pixmap(16, 16).toImage());
        const auto openDatabase = paintIcon(database);
        QVERIFY(contrast(closedDatabase) > 0);
        QVERIFY(contrast(closedDatabase) < contrast(openDatabase));

        database->setExpanded(false);
        QCOMPARE(paintIcon(database), openDatabase);
        connection->setExpanded(false);
        QCOMPARE(paintIcon(connection), openConnection);

        navigation->clearNamespace(database);
        QCOMPARE(database->icon(0).cacheKey(), databaseIcon);
        QCOMPARE(paintIcon(database), closedDatabase);
        service->disconnectProfile("sqlite-fixture");
        QTRY_VERIFY(!service->isConnected("sqlite-fixture"));
        QCOMPARE(connection->icon(0).cacheKey(), connectionIcon);
        QCOMPARE(paintIcon(connection), closedConnection);
    }

    void navigationObjectFolderOpensListOnDoubleClick() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *initialTab = tabs->currentWidget();

        auto *connection = navigation->connectionItem("sqlite-fixture");
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto *database = connection->child(0);
        database->setExpanded(true);
        QTRY_COMPARE(database->childCount(), 5);
        auto *folder = navigation->findCatalogItem("sqlite-fixture", [](const auto &node) {
            return node.kind == "tables";
        });
        QVERIFY(folder);
        const auto clickFolder = [&] {
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                              tree->visualItemRect(folder).center());
        };
        const auto doubleClickFolder = [&] {
            clickFolder();
            const auto point = tree->visualItemRect(folder).center();
            QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
            QTest::mouseRelease(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        };

        clickFolder();
        QCOMPARE(tree->currentItem(), folder);
        QVERIFY(!folder->isExpanded());
        QCOMPARE(tabs->currentWidget(), initialTab);

        doubleClickFolder();
        QTRY_VERIFY(folder->isExpanded());
        auto *objects = dynamic_cast<ObjectsPane *>(tabs->currentWidget());
        QVERIFY(objects);
        QCOMPARE(objects->folder.kind, QString("tables"));
        auto* list = objects->findChild<QTableView *>("objectList");
        QTRY_COMPARE(list->model()->rowCount(), 2);
        list->selectRow(0);
        objects->findChild<QTabWidget *>("objectInspectorTabs")->setCurrentIndex(1);
        auto* definition = objects->findChild<SqlReadOnlyView *>("objectDefinitionPreview");
        QTRY_VERIFY_WITH_TIMEOUT(definition->toPlainText().contains("CREATE TABLE", Qt::CaseInsensitive), 5000);

        tabs->setCurrentWidget(initialTab);
        doubleClickFolder();
        QTRY_VERIFY(!folder->isExpanded());
        QCOMPARE(tabs->currentWidget(), initialTab);

        doubleClickFolder();
        QTRY_VERIFY(folder->isExpanded());
        QCOMPARE(tabs->currentWidget(), static_cast<QWidget *>(objects));
    }

    void objectBrowserSortsStatisticsAndIgnoresStaleDefinitions() {
        using namespace quesail;
        ObjectsPane pane;
        quesail::ui::applyTheme(&pane);
        pane.resize(1450, 480);
        ConnectionProfile profile;
        profile.id = "owned";
        profile.name = "测试连接";
        profile.driver = DatabaseKind::MySQL;
        CatalogNode folder;
        folder.database = "owned";
        folder.kind = "tables";
        folder.name = "表";
        pane.setContext(profile, folder);
        auto table = folder;
        table.kind = "table";
        table.name = table.object = "delivery_slots";
        table.tableProperties = {{"TABLE_ROWS", 2}, {"DATA_LENGTH", 16384},
                                 {"ENGINE", "InnoDB"}, {"TABLE_COMMENT", "预约时段"},
                                 {"CREATE_TIME", "2026-10-08 13:59:23"}, {"TABLE_COLLATION", "utf8mb4_0900_ai_ci"},
                                 {"ROW_FORMAT", "Dynamic"}, {"INDEX_LENGTH", 32768}};
        auto large = table;
        large.name = large.object = "orders";
        large.tableProperties["TABLE_ROWS"] = 100;
        large.tableProperties["DATA_LENGTH"] = 98304;
        large.tableProperties["TABLE_COMMENT"] = "订单归档";
        pane.setNodes({large, table}, true);
        pane.show();
        auto *list = pane.findChild<QTableView *>("objectList");
        auto *filter = pane.findChild<QLineEdit *>("objectListFilter");
        auto *inspector = pane.findChild<QTabWidget *>("objectInspectorTabs");
        auto *definition = pane.findChild<SqlReadOnlyView *>("objectDefinitionPreview");
        list->sortByColumn(1, Qt::AscendingOrder);
        QCOMPARE(list->model()->index(0, 0).data().toString(), table.name);
        list->sortByColumn(2, Qt::AscendingOrder);
        QCOMPARE(list->model()->index(0, 0).data().toString(), table.name);
        filter->setText("订单归档");
        QCOMPARE(list->model()->rowCount(), 1);
        QCOMPARE(list->model()->index(0, 0).data().toString(), large.name);
        filter->clear();

        QSignalSpy requests(&pane, &ObjectsPane::detailsRequested);
        list->selectRow(0);
        QCOMPARE(pane.findChild<QLabel *>("objectInspectorName")->text(), table.name);
        const auto statisticsVisible = [&pane] {
            const auto labels = pane.findChildren<QLabel *>("objectPropertyValue");
            return std::any_of(labels.cbegin(), labels.cend(), [](QLabel *label) {
                return label->isVisible() && label->text() == "Dynamic";
            });
        };
        QTRY_VERIFY(statisticsVisible());
        const auto image = qEnvironmentVariable("QUESAIL_TEST_OBJECT_BROWSER_SCREENSHOT");
        if (!image.isEmpty()) QVERIFY(pane.grab().save(image));
        QCOMPARE(requests.count(), 0);
        inspector->setCurrentIndex(1);
        QTRY_COMPARE(requests.count(), 1);
        list->selectRow(1);
        CatalogObjectDetails reply;
        reply.sql = "CREATE TABLE delivery_slots (id INT);";
        pane.showDetails(requests.at(0).at(1).toString(), reply);
        QVERIFY(definition->toPlainText().isEmpty());
        QTRY_COMPARE(requests.count(), 2);
        reply.sql = "CREATE TABLE orders (id INT);";
        pane.showDetails(requests.at(1).at(1).toString(), reply);
        QCOMPARE(definition->toPlainText(), reply.sql);
        QCOMPARE(pane.findChild<QLabel *>("objectInspectorName")->text(), large.name);
    }

    void connectionGroupRefreshUpdatesLoadedMembersOnly() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile first;
        first.id = "first";
        first.name = "First loaded";
        first.groupId = "group-a";
        first.database = quesail::test::sqliteFixture(directory.path());
        auto second = first;
        second.id = "second";
        second.name = "Second loaded";
        auto closed = first;
        closed.id = "closed";
        closed.name = "Closed";
        auto other = first;
        other.id = "other";
        other.name = "Other group";
        other.groupId = "group-b";
        ProfileStore(localStorePath(directory.path())).saveWorkspace(
            {{first, second, closed, other}, {{"group-a", "Fixtures"}, {"group-b", "Other"}}});

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *service = window.findChild<QueryService *>();
        QVERIFY(navigation && tree && service);
        const auto tableFolder = [&](const QString &id) {
            return navigation->findCatalogItem(id, [](const auto &node) { return node.kind == "tables"; });
        };
        for (const auto &id : {first.id, second.id, other.id}) {
            auto *root = navigation->connectionItem(id);
            QVERIFY(root);
            root->setExpanded(true);
            QTRY_COMPARE(root->childCount(), 1);
            root->child(0)->setExpanded(true);
            QTRY_VERIFY(tableFolder(id));
            tableFolder(id)->setExpanded(true);
            QTRY_VERIFY(tableFolder(id)->childCount() > 0);
        }
        auto db = connectDatabase(first);
        const auto created = db->execute("CREATE TABLE group_refresh_fixture (id INTEGER)", {}, cancellation());
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto containsTable = [&](const QString &id) {
            return navigation->findCatalogItem(id, [](const auto &node) {
                return node.kind == "table" && node.name == "group_refresh_fixture";
            });
        };
        QVERIFY(!containsTable(first.id) && !containsTable(second.id) && !containsTable(other.id));

        auto *group = navigation->connectionItem(first.id)->parent();
        bool invoked = false;
        QTimer::singleShot(20, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (auto *action : menu->actions()) {
                if (action->text() == "刷新" && action->isEnabled()) {
                    action->trigger();
                    invoked = true;
                    break;
                }
            }
            menu->close();
        });
        navigation->showContextMenu(group, tree->viewport()->mapToGlobal(tree->visualItemRect(group).center()));
        QVERIFY(invoked);
        QTRY_VERIFY(containsTable(first.id) && containsTable(second.id));
        QCOMPARE(tree->currentItem(), group);
        QVERIFY(!containsTable(other.id));
        QVERIFY(!service->isConnected(closed.id));
    }

    void navigationSearchUsesCacheForOpenAndClosedConnectionsAndLocatesColumns() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = localStorePath(directory.path());
        ConnectionProfile opened, closed;
        opened.id = "owned-open";
        opened.name = "Open fixture";
        opened.database = quesail::test::sqliteFixture(directory.path());
        opened.groupId = "navigation-group";
        closed = opened;
        closed.id = "owned-closed";
        closed.name = "Closed fixture";
        ProfileStore(path).saveWorkspace({{opened, closed}, {{opened.groupId, "Fixtures"}}});
        {
            MetadataStore cache(path);
            for (const auto &profile : {opened, closed}) {
                MetadataSnapshot snapshot;
                snapshot.profileId = profile.id;
                snapshot.identity = metadataIdentity(profile);
                snapshot.key = metadataKey(profile, profile.database, "main");
                snapshot.database = profile.database;
                snapshot.schema = "main";
                snapshot.driver = profile.driver;
                snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
                MetadataObject orders;
                orders.key = orders.name = "orders";
                orders.database = profile.database;
                orders.schema = "main";
                orders.kind = "table";
                orders.columns = {{"order_no", "TEXT"}};
                snapshot.objects = {orders};
                cache.replace(snapshot);
            }
            CatalogNode scope;
            scope.database = scope.schema = "main";
            const QJsonObject settings{{NavigationPane::tableSettingsKey(closed.id, scope),
                QJsonObject{{"groups", QJsonArray{"Sales"}}, {"members", QJsonObject{{"orders", "Sales"}}}}}};
            LocalStore(path).putDocument("table-views", QJsonDocument(settings).toJson());
        }

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>();
        auto *service = window.findChild<QueryService *>();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *results = window.findChild<QTreeWidget *>("cachedNavigationResults");
        auto *search = window.findChild<QLineEdit *>("connectionSearch");
        auto *locate = window.findChild<QToolButton *>("locateNavigationItem");
        auto *title = window.findChild<QLabel *>("cachedNavigationResultsTitle");
        QVERIFY(navigation && service && tree && results && search && locate && title);
        auto *openRoot = navigation->connectionItem(opened.id);
        auto *closedRoot = navigation->connectionItem(closed.id);
        QVERIFY(openRoot && closedRoot);
        openRoot->parent()->setExpanded(true);
        openRoot->setExpanded(true);
        QTRY_COMPARE(openRoot->childCount(), 1);
        QVERIFY(service->isConnected(opened.id));
        auto *database = openRoot->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount() > 0);
        auto *folder = navigation->findCatalogItem(opened.id, [](const auto &n) { return n.kind == "tables"; });
        QVERIFY(folder);
        folder->setExpanded(true);
        QTRY_VERIFY(folder->childCount() > 0);
        auto *orders = navigation->findCatalogItem(opened.id, [](const auto &n) {
            return n.kind == "table" && n.name == "orders";
        });
        QVERIFY(orders);
        tree->collapseAll();

        const auto childNamed = [](QTreeWidgetItem *parent, const QString &name) -> QTreeWidgetItem * {
            if (!parent)
                return nullptr;
            for (int i = 0; i < parent->childCount(); ++i)
                if (parent->child(i)->text(0) == name)
                    return parent->child(i);
            return nullptr;
        };
        QSignalSpy catalog(service, &QueryService::catalogCompleted);
        search->setText("customers");
        QTRY_COMPARE(title->text(), QString("缓存中没有匹配的对象"));
        QCOMPARE(results->topLevelItemCount(), 0);
        QCOMPARE(catalog.count(), 0);
        search->setText("order");
        QTRY_COMPARE(results->topLevelItemCount(), 1);
        auto *group = results->topLevelItem(0);
        QCOMPARE(group->text(0), QString("Fixtures"));
        QCOMPARE(group->childCount(), 2);
        auto *openBranch = childNamed(group, opened.name);
        auto *closedBranch = childNamed(group, closed.name);
        auto *openOrders = childNamed(childNamed(childNamed(openBranch, "main"), "表"), "orders");
        auto *closedGroup = childNamed(childNamed(childNamed(closedBranch, "main"), "表"), "Sales");
        auto *closedOrders = childNamed(closedGroup, "orders");
        QVERIFY(openOrders && closedOrders);
        QVERIFY(childNamed(childNamed(openOrders, "字段"), "order_no"));
        QVERIFY(childNamed(childNamed(closedOrders, "字段"), "order_no"));
        QVERIFY(!tree->isVisible());
        QVERIFY(!service->isConnected(closed.id));
        QVERIFY(!openRoot->isExpanded());
        QCOMPARE(catalog.count(), 0);

        results->setCurrentItem(openOrders);
        QVERIFY(locate->isEnabled());
        locate->click();
        QCOMPARE(tree->currentItem(), orders);
        QVERIFY(openRoot->isExpanded() && database->isExpanded() && folder->isExpanded());
        QCOMPARE(catalog.count(), 0);

        search->setText("order_no");
        QTRY_COMPARE(results->topLevelItemCount(), 1);
        closedBranch = childNamed(results->topLevelItem(0), closed.name);
        closedGroup = childNamed(childNamed(childNamed(closedBranch, "main"), "表"), "Sales");
        auto *field = childNamed(childNamed(childNamed(closedGroup, "orders"), "字段"), "order_no");
        QVERIFY(field);
        results->scrollToItem(field);
        const auto point = results->visualItemRect(field).center();
        QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseDClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseRelease(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        const auto targetSelected = [&] {
            auto *item = tree->currentItem();
            if (!item || item->data(0, Qt::UserRole).toString() != closed.id)
                return false;
            const auto node = item->data(0, Qt::UserRole+2).value<CatalogNode>();
            return node.kind == "column" && node.name == "order_no";
        };
        QTRY_VERIFY_WITH_TIMEOUT(targetSelected(), 5000);
        QVERIFY(service->isConnected(closed.id));
        QVERIFY(search->text().isEmpty());
        QVERIFY(tree->isVisible());
        for (auto *parent = tree->currentItem()->parent(); parent; parent = parent->parent())
            QVERIFY(parent->isExpanded());
        QVERIFY(catalog.count() >= 5);
    }

    void navigationSearchRebuildsCachedDatabaseAndSchemaPathWithoutConnecting() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = localStorePath(directory.path());
        ConnectionProfile offline;
        offline.id = "offline-navigation";
        offline.name = "Offline fixture";
        offline.driver = DatabaseKind::PostgreSQL;
        offline.database = "owned";
        ProfileStore(path).save({offline});

        MetadataSnapshot snapshot;
        snapshot.profileId = offline.id;
        snapshot.identity = metadataIdentity(offline);
        snapshot.database = offline.database;
        snapshot.schema = "public";
        snapshot.driver = offline.driver;
        snapshot.key = metadataKey(offline, snapshot.database, snapshot.schema);
        snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch() - 2 * MetadataSnapshot::ttlMs;
        MetadataObject table;
        table.key = table.name = "offline_marker_offline_marker";
        table.kind = "table";
        table.database = snapshot.database;
        table.schema = snapshot.schema;
        table.columns.push_back({"offline_marker_id", "integer"});
        snapshot.objects.push_back(table);
        { MetadataStore cache(path); cache.replace(snapshot); }

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *service = window.findChild<QueryService *>();
        auto *search = window.findChild<QLineEdit *>("connectionSearch");
        auto *results = window.findChild<QTreeWidget *>("cachedNavigationResults");
        auto *resultsTitle = window.findChild<QLabel *>("cachedNavigationResultsTitle");
        QVERIFY(search && service && results && resultsTitle);
        QSignalSpy catalog(service, &QueryService::catalogCompleted);
        search->setText("OFFLINE_MARKER");
        QTRY_COMPARE(results->topLevelItemCount(), 1);
        auto *item = results->topLevelItem(0);
        QTreeWidgetItem *matchedTable = nullptr;
        const auto highlights = [](const QTreeWidgetItem *row) {
            return row->data(0, Qt::UserRole + 1).toList();
        };
        for (const auto &name : QStringList{offline.name, "owned", "public", "表", table.name, "字段"}) {
            QCOMPARE(item->text(0), name);
            if (name == table.name)
                matchedTable = item;
            else
                QVERIFY(highlights(item).isEmpty());
            QCOMPARE(item->childCount(), 1);
            item = item->child(0);
        }
        QCOMPARE(item->text(0), QString("offline_marker_id"));
        QVERIFY(matchedTable);
        QCOMPARE(highlights(matchedTable), QVariantList({QPoint(0, 14), QPoint(15, 14)}));
        QCOMPARE(highlights(item), QVariantList({QPoint(0, 14)}));

        const auto hasHighlightBackground = [&](QTreeWidgetItem *row) {
            results->scrollToItem(row);
            const auto rect = results->visualItemRect(row);
            if (rect.isEmpty())
                return false;
            const auto pixels = results->viewport()->grab(rect).toImage();
            for (int y = 0; y < pixels.height(); ++y)
                for (int x = 0; x < pixels.width(); ++x)
                    if (pixels.pixelColor(x, y) == QColor("#ffe2a7"))
                        return true;
            return false;
        };
        QTRY_VERIFY(hasHighlightBackground(matchedTable));
        QTRY_VERIFY(hasHighlightBackground(item));
        QVERIFY(!hasHighlightBackground(item->parent()));
        QVERIFY(!service->isConnected(offline.id));
        QCOMPARE(catalog.count(), 0);
        { MetadataStore cache(path); cache.invalidate(offline.id); }
        search->setText("offline_marker");
        QTRY_COMPARE(resultsTitle->text(), QString("缓存中没有匹配的对象"));
        QCOMPARE(results->topLevelItemCount(), 0);
        QCOMPARE(catalog.count(), 0);
    }

    void closingConnectionKeepsOtherNavigationInteractive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto database = quesail::test::sqliteFixture(dir.path());
        quesail::ProfileStore store(quesail::localStorePath(dir.path()));
        QVector<quesail::ConnectionProfile> profiles;
        for (auto name : {"owned-first", "owned-second", "owned-third"}) {
            quesail::ConnectionProfile profile;
            profile.id = profile.name = name;
            profile.database = database;
            profiles << profile;
        }
        store.save(profiles);

        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        window.activateWindow();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* service = window.findChild<quesail::QueryService*>();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* query = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(query);
        const auto byId = [&](const QString& id) -> QTreeWidgetItem* {
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                if (auto* root = tree->topLevelItem(i); root->data(0,Qt::UserRole).toString() == id)
                    return root;
            return nullptr;
        };
        auto* first = byId("owned-first");
        auto* second = byId("owned-second");
        auto* third = byId("owned-third");
        QVERIFY(first && second && third);
        first->setExpanded(true);
        QTRY_VERIFY(service->isConnected("owned-first"));
        QTRY_COMPARE(first->childCount(),1);

        query->connection->setCurrentIndex(query->connection->findData("owned-first"));
        query->editor->setPlainText("SELECT 42;");
        QSignalSpy executed(&window,&MainWindow::queryFinished);
        window.runCurrent();
        QTRY_COMPARE(executed.count(),1);

        tree->setCurrentItem(first);
        auto* close = window.findChild<QAction*>("menuCloseConnection");
        QVERIFY(close->isEnabled());
        bool menuSelected = false;
        bool confirmed = false;
        QTimer menuDriver;
        connect(&menuDriver,&QTimer::timeout,&window,[&] {
            if (auto* box = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
                confirmed = true;
                box->button(QMessageBox::Yes)->click();
            } else if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()); menu && !menuSelected) {
                for (auto* action : menu->actions()) {
                    if (action->text() != close->text()) continue;
                    menuSelected = true;
                    QTest::mouseClick(menu,Qt::LeftButton,Qt::NoModifier,menu->actionGeometry(action).center());
                    return;
                }
                menu->close();
            }
        });
        menuDriver.start(10);
        if (QGuiApplication::platformName() == "offscreen") {
            QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(first).center());
            QTRY_VERIFY(menuSelected);
        } else {
            close->trigger();
        }
        QTRY_VERIFY(confirmed);
        menuDriver.stop();
        QTRY_COMPARE(first->childCount(),0);

        second->setExpanded(true);
        third->setExpanded(true);
        QTRY_COMPARE(second->childCount(),1);
        QTRY_COMPARE(third->childCount(),1);
        QVERIFY(!service->isConnected("owned-first"));
        QCOMPARE(query->editor->toPlainText(),QString("SELECT 42;"));
        QCOMPARE(tabs->currentWidget(),query);

        const auto row = tree->visualItemRect(third);
        const QPoint arrow(row.left() - tree->indentation()/2,row.center().y());
        const auto clickArrow = [&] {
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                              tree->viewport()->mapTo(&window,arrow));
        };
        clickArrow();
        QVERIFY(!third->isExpanded());
        clickArrow();
        QVERIFY(third->isExpanded());

        first->setExpanded(true);
        QTRY_COMPARE(first->childCount(),1);
    }
    void committedEditorDdlReconcilesLoadedTreeWithoutReopeningBranches() {
        QTemporaryDir dir;
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        auto* query=dynamic_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(query);
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        QSignalSpy executed(window.findChild<quesail::QueryService*>(),&quesail::QueryService::completed);
        QTimer confirmDdl;
        connect(&confirmDdl, &QTimer::timeout, &window, [&] {
            if (auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety"); dialog && dialog->isVisible())
                dialog->findChild<QPushButton*>("executeRiskySql")->click();
        });
        confirmDdl.start(10);
        auto run=[&](const QString& sql) {
            const int before=executed.count();
            query->editor->setPlainText(sql);
            QTRY_VERIFY(query->run->isEnabled());
            query->run->click();
            QTRY_COMPARE(executed.count(),before+1);
            const auto result=executed.last().front().value<quesail::QueryOutcome>();
            QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));
        };
        run("CREATE TABLE owned_drop_a(id INTEGER); CREATE TABLE owned_drop_b(id INTEGER);");
        auto* root=tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(),1);
        auto* database=root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount()>0);
        auto* folder=database->child(0);
        folder->setExpanded(true);
        const auto lookup=[&](const QString& name)->QTreeWidgetItem* {
            for(int i=0;i<folder->childCount();++i)if(folder->child(i)->text(0)==name)return folder->child(i);
            return nullptr;
        };
        QTRY_VERIFY(lookup("owned_drop_a") && lookup("owned_drop_b"));
        const QPersistentModelIndex retained=tree->indexFromItem(lookup("owned_drop_b"));
        folder->setExpanded(false);
        run("DROP TABLE owned_drop_a;");
        QTRY_VERIFY(!lookup("owned_drop_a"));
        QVERIFY(!folder->isExpanded());
        QVERIFY(retained.isValid());
        QCOMPARE(tree->itemFromIndex(retained),lookup("owned_drop_b"));

        run("BEGIN; DROP TABLE owned_drop_b;");
        QVERIFY(!executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
        QVERIFY(lookup("owned_drop_b"));
        run("ROLLBACK;");
        QVERIFY(!executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
        QVERIFY(lookup("owned_drop_b"));
        run("BEGIN; DROP TABLE owned_drop_b; COMMIT;");
        QVERIFY(executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
        QTRY_VERIFY(!lookup("owned_drop_b"));
        QVERIFY(!retained.isValid());
        QVERIFY(!folder->isExpanded());
    }
    void dangerousWritesWarnPreviewAndCancelBeforeExecution() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.id = "owned-write-review";
        profile.name = "Write review fixture";
        profile.database = quesail::test::sqliteFixture(directory.path());
        ProfileStore(localStorePath(directory.path())).save({profile});
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute("CREATE TABLE owned_guard(id INTEGER PRIMARY KEY, status INTEGER)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO owned_guard VALUES (1,1),(2,1),(3,1)", {}, token).error.isEmpty());

        auto settings = loadApplicationSettings(localStorePath(directory.path()));
        settings.querySafety.previewWhileEditing = true;
        settings.querySafety.timeoutMs = 1500;
        saveApplicationSettings(localStorePath(directory.path()), settings);
        QCOMPARE(loadApplicationSettings(localStorePath(directory.path())).querySafety.timeoutMs, 1500);
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
        QVERIFY(pane);
        QSignalSpy completed(window.findChild<QueryService*>(), &QueryService::completed);
        pane->editor->setPlainText("SELECT id FROM owned_guard");
        pane->run->click();
        QTRY_COMPARE(completed.size(), 1);

        pane->editor->setPlainText("DELETE FROM owned_guard");
        QTRY_VERIFY(pane->editor->diagnosticAtPosition(0).contains("缺少筛选条件"));
        pane->editor->setFocus();
        pane->editor->setPlainText("SELECT 1;\nDELETE FROM owned_guard WHERE status = 1");
        pane->editor->moveCursor(QTextCursor::End);
        QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticAtPosition(10).contains("3 条 / 共 3 条"), 5000);

        QString review;
        bool accept = false;
        QTimer responder;
        connect(&responder, &QTimer::timeout, &window, [&] {
            if (auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety"); dialog && dialog->isVisible()) {
                review = dialog->detailedText();
                auto* button = accept ? dialog->findChild<QPushButton*>("executeRiskySql") :
                                        dialog->button(QMessageBox::Cancel);
                button->click();
            }
        });
        responder.start(10);
        pane->editor->setPlainText("DELETE FROM owned_guard WHERE status = 1");
        pane->run->click();
        QTRY_VERIFY_WITH_TIMEOUT(review.contains("3 条 / 共 3 条"), 5000);
        QCOMPARE(completed.size(), 1);
        const auto messages = pane->messages->toPlainText();
        QVERIFY(messages.contains("执行前预查 · 第 1 条 · 匹配行数"));
        QVERIFY(messages.contains("执行前预查 · 第 1 条 · 目标总行数"));
        QVERIFY(messages.contains("SELECT COUNT(*) FROM (SELECT 1 AS quesail_row FROM owned_guard"));
        QVERIFY(!messages.contains("DELETE FROM owned_guard"));
        QCOMPARE(db->execute("SELECT COUNT(*) FROM owned_guard", {}, token).rows.front().front().toInt(), 3);
        accept = true;
        pane->run->click();
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, 5000);
        QVERIFY(pane->messages->toPlainText().contains("DELETE FROM owned_guard WHERE status = 1"));
        QCOMPARE(db->execute("SELECT COUNT(*) FROM owned_guard", {}, token).rows.front().front().toInt(), 0);

        // Safe predicates that cannot be measured (e.g. no read permission)
        // proceed unless the optional unmeasured confirmation is enabled.
        pane->editor->setPlainText("UPDATE owned_guard SET status=2 WHERE ABS(id) = 1");
        review.clear();
        pane->run->click();
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, 3000);
        QVERIFY(review.isEmpty());
    }

    void sqlMessagesShowSubmittedTextAndLocateSelection() {
        using namespace quesail;
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
        QVERIFY(pane);
        const QString first = QString::fromUtf8("SELECT '中文😀' AS marker;\n");
        const QString longStatement = QString("SELECT '") + QString(2500, QChar('x')) + "TAIL_SENTINEL' AS value";
        pane->editor->setPlainText(first + longStatement);
        QTextCursor selection(pane->editor->document());
        selection.setPosition(int(first.size()));
        selection.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        pane->editor->setTextCursor(selection);
        QSignalSpy completed(window.findChild<QueryService*>(), &QueryService::completed);
        pane->run->click();
        QTRY_COMPARE(completed.size(), 1);
        const auto output = pane->messages->toPlainText();
        QVERIFY(output.contains("执行 SQL · 第 1 条 · 第 2 行 · 定位 SQL"));
        QVERIFY(output.contains("显示已截断"));
        QVERIFY(!output.contains("TAIL_SENTINEL"));
        QVERIFY(!output.contains("AS marker"));
        pane->resultTabs->setCurrentWidget(pane->messages);
        pane->editor->setTextCursor(QTextCursor(pane->editor->document()));
        pane->messages->moveCursor(QTextCursor::Start);
        QTest::keyClick(pane->messages, Qt::Key_Return);
        QCOMPARE(pane->editor->textCursor().selectionStart(), int(first.size()));
        QCOMPARE(pane->editor->textCursor().selectedText(), longStatement);

        pane->editor->setPlainText(first + "SELECT 27 AS second");
        auto atSecond = pane->editor->textCursor();
        atSecond.movePosition(QTextCursor::End);
        pane->editor->setTextCursor(atSecond);
        pane->runStatement->click();
        QTRY_COMPARE(completed.size(), 2);
        QVERIFY(pane->messages->toPlainText().contains("SELECT 27 AS second"));
        auto latest = pane->messages->document()->findBlockByNumber(0);
        for (auto block = latest; block.isValid(); block = block.next())
            if (block.text().contains("定位 SQL")) latest = block;
        pane->resultTabs->setCurrentWidget(pane->messages);
        pane->messages->setTextCursor(QTextCursor(latest));
        QTest::keyClick(pane->messages, Qt::Key_Return);
        QCOMPARE(pane->editor->textCursor().selectedText(), QString("SELECT 27 AS second"));

        pane->editor->setPlainText("SELECT 1");
        QTest::keyClick(pane->messages, Qt::Key_Return);
        QVERIFY(!pane->editor->textCursor().hasSelection());
    }
    void workspaceTabsFoldByRecencyAndKeepTheirWidgets() {
        quesail::ui::WorkspaceTabs tabs;
        quesail::ui::applyTheme(&tabs);
        QList<QLineEdit*> pages;
        for (int i = 0; i < 12; ++i) {
            auto* page = new QLineEdit(QString("draft %1").arg(i));
            tabs.insertWorkspace(page, {}, QString("query_long_%1.sql").arg(i));
            tabs.setCurrentWidget(page);
            pages.append(page);
        }
        tabs.resize(580, 320);
        tabs.show();
        QTRY_VERIFY(!tabs.isTabVisible(0));
        QVERIFY(tabs.isTabVisible(11));
        QCOMPARE(tabs.count(), 12);

        tabs.setPinned(6, true);
        QTRY_COMPARE(tabs.widget(0), pages[6]);
        QCOMPARE(tabs.tabText(0), QString("query_long_6.sql"));
        QVERIFY(tabs.tabBar()->tabText(0).isEmpty());
        QVERIFY(tabs.isTabVisible(0));
        QSignalSpy closed(&tabs, &QTabWidget::tabCloseRequested);
        QTest::mouseClick(tabs.tabBar(), Qt::MiddleButton, Qt::NoModifier, tabs.tabBar()->tabRect(0).center());
        QVERIFY(closed.isEmpty());

        tabs.showTabPicker();
        auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
        auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
        QVERIFY(search && choices);
        QCOMPARE(choices->topLevelItemCount(), 12);
        search->setText("qry_3");
        QCOMPARE(choices->topLevelItemCount(), 1);
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(tabs.currentWidget(), pages[3]);
        QCOMPARE(pages[3]->text(), QString("draft 3"));
        QVERIFY(tabs.isTabVisible(tabs.currentIndex()));
        QTest::mouseClick(tabs.tabBar(), Qt::MiddleButton, Qt::NoModifier,
                          tabs.tabBar()->tabRect(tabs.currentIndex()).center());
        QCOMPARE(closed.size(), 1);
        QCOMPARE(closed.front().front().toInt(), tabs.currentIndex());

        WorkspaceTabSettings settings;
        settings.insertion = WorkspaceTabSettings::Insertion::AfterCurrent;
        settings.newButtonOnLeft = true;
        settings.foldInactive = false;
        tabs.applyPreferences(settings);
        auto* newPage = new QWidget;
        const int index = tabs.insertWorkspace(newPage, {}, "Untitled");
        QCOMPARE(index, tabs.indexOf(pages[3]) + 1);
        QTRY_VERIFY(tabs.isTabVisible(tabs.indexOf(pages[1])));
        QVERIFY(tabs.cornerWidget(Qt::TopLeftCorner)->findChild<QToolButton*>("workspaceNewTab"));
    }

    void workspaceOverflowListsOnlyFoldedTabsAndHidesWhenAllFit() {
        quesail::ui::WorkspaceTabs tabs;
        quesail::ui::applyTheme(&tabs);
        tabs.resize(480, 300);
        tabs.show();
        auto* overflow = tabs.findChild<QToolButton*>("workspaceTabPicker");
        QVERIFY(overflow);
        QVERIFY(overflow->isHidden());
        tabs.insertWorkspace(new QWidget, {}, "Single draft");
        QTRY_VERIFY(overflow->isHidden());

        const QStringList titles{"alpine-archive", "birch-report", "cedar-export", "delta-summary",
                                 "elm-batch", "forest-query"};
        for (const auto& title : titles)
            tabs.insertWorkspace(new QWidget, {}, title);
        tabs.setCurrentIndex(tabs.count() - 1);
        QTRY_VERIFY(overflow->isVisible());

        QStringList folded;
        for (int i = 0; i < tabs.count(); ++i)
            if (!tabs.isTabVisible(i))
                folded << tabs.tabText(i);
        QVERIFY(!folded.isEmpty());
        QVERIFY(tabs.isTabVisible(tabs.currentIndex()));

        overflow->click();
        auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
        auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
        QVERIFY(search && choices);
        QStringList listed;
        for (int i = 0; i < choices->topLevelItemCount(); ++i)
            listed << choices->topLevelItem(i)->text(0);
        QCOMPARE(listed, folded);
        search->setText(tabs.tabText(tabs.currentIndex()));
        QCOMPARE(choices->topLevelItemCount(), 1);
        QVERIFY(!choices->topLevelItem(0)->data(0, Qt::UserRole).isValid());
        search->setText(folded.front());
        QCOMPARE(choices->topLevelItemCount(), 1);
        QCOMPARE(choices->topLevelItem(0)->text(0), folded.front());
        QTest::keyClick(search, Qt::Key_Return);
        QTRY_COMPARE(tabs.tabText(tabs.currentIndex()), folded.front());
        QVERIFY(tabs.isTabVisible(tabs.currentIndex()));
        QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));

        overflow->click();
        QTRY_VERIFY(tabs.findChild<QFrame*>("workspaceTabsPopup"));
        tabs.resize(2200, 300);
        QTRY_VERIFY(overflow->isHidden());
        QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));
        for (int i = 0; i < tabs.count(); ++i)
            QVERIFY(tabs.isTabVisible(i));

        tabs.showTabPicker();
        choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
        QVERIFY(choices && choices->isVisible());
        QCOMPARE(choices->topLevelItemCount(), tabs.count());
        tabs.findChild<QFrame*>("workspaceTabsPopup")->close();
        QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));

        int fittingWidth = tabs.width() - tabs.contentsRect().width() + 8;
        fittingWidth += tabs.cornerWidget(Qt::TopRightCorner)->sizeHint().width();
        for (int i = 0; i < tabs.count(); ++i)
            fittingWidth += tabs.tabBar()->tabRect(i).width();
        tabs.resize(fittingWidth - 1, 300);
        QTRY_VERIFY(overflow->isVisible());
        tabs.resize(fittingWidth, 300);
        QTRY_VERIFY(overflow->isHidden());

        tabs.resize(480, 300);
        QTRY_VERIFY(overflow->isVisible());
        WorkspaceTabSettings settings;
        settings.foldInactive = false;
        settings.newButtonOnLeft = true;
        tabs.applyPreferences(settings);
        QTRY_VERIFY(overflow->isHidden());
        for (int i = 0; i < tabs.count(); ++i)
            QVERIFY(tabs.isTabVisible(i));
    }

    void workspaceOverflowShowsCountAndUnsavedStatus() {
        quesail::ui::WorkspaceTabs tabs;
        quesail::ui::applyTheme(&tabs);
        WorkspaceTabSettings settings;
        settings.keepEditedVisible = false;
        tabs.applyPreferences(settings);
        tabs.resize(360, 300);
        tabs.show();
        auto* overflow = tabs.findChild<QToolButton*>("workspaceTabPicker");
        QVERIFY(overflow);
        QCOMPARE(overflow->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);

        for (int i = 0; i < 18; ++i)
            tabs.insertWorkspace(new QWidget, {}, QString("Query draft number %1").arg(i, 2, 10, QChar('0')));
        tabs.setCurrentIndex(tabs.count() - 1);
        tabs.setTabText(tabs.currentIndex(), "Visible draft *");
        const auto foldedCount = [&] {
            int folded = 0;
            for (int i = 0; i < tabs.count(); ++i)
                folded += !tabs.isTabVisible(i);
            return folded;
        };
        QTRY_VERIFY(foldedCount() >= 10);
        QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));
        QTRY_VERIFY(overflow->width() >= overflow->sizeHint().width());
        QVERIFY(!overflow->toolTip().contains("未保存"));

        int dirtyIndex = 0;
        while (tabs.isTabVisible(dirtyIndex))
            ++dirtyIndex;
        const auto title = tabs.tabText(dirtyIndex);
        tabs.setTabText(dirtyIndex, title + " *");
        overflow->click();
        auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
        auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
        QVERIFY(search && choices);
        QCOMPARE(choices->topLevelItemCount(), foldedCount());
        search->setText(title + " *");
        QCOMPARE(choices->topLevelItemCount(), 1);
        QCOMPARE(choices->topLevelItem(0)->text(0), title + " *");
        QVERIFY(choices->topLevelItem(0)->toolTip(0).endsWith("未保存修改"));
        QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));

        search->setText(title);
        QCOMPARE(choices->topLevelItemCount(), 1);
        tabs.setTabText(dirtyIndex, title);
        QTRY_COMPARE(choices->topLevelItem(0)->text(0), title);
        QVERIFY(!choices->topLevelItem(0)->toolTip(0).contains("未保存"));
        search->clear();
        const int beforeClose = foldedCount();
        auto* foldedPane = tabs.widget(dirtyIndex);
        tabs.removeTab(dirtyIndex);
        delete foldedPane;
        QTRY_VERIFY(foldedCount() < beforeClose);
        QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));
        QTRY_COMPARE(choices->topLevelItemCount(), foldedCount());
    }

    void workspaceTabsPersistSettingsAndPinnedTitles() {
        using quesail::ui::WorkspaceTabs;
        struct DraftPage final : WorkspacePane {
            QJsonObject sessionState() const override { return {{"kind", "query"}}; }
        };
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = quesail::localStorePath(directory.path());
        ApplicationSettings preferences;
        preferences.workspaceTabs = {WorkspaceTabSettings::Insertion::Start, true, false, false, false, false};
        saveApplicationSettings(path, preferences);
        const auto saved = loadApplicationSettings(path).workspaceTabs;
        QCOMPARE(saved.insertion, WorkspaceTabSettings::Insertion::Start);
        QVERIFY(saved.newButtonOnLeft && !saved.compact && !saved.foldInactive &&
                !saved.keepEditedVisible && !saved.hoverClose);

        QMainWindow window;
        WorkspaceTabs tabs;
        tabs.addTab(new DraftPage, "Personal draft *");
        tabs.setPinned(0, true);
        tabs.setTabText(0, "Renamed draft *");
        WorkspaceSessionStore store(directory.path());
        store.save(window, tabs, true);
        const auto session = store.load();
        QVERIFY(session && session->tabs && session->tabs->size() == 1);
        const auto state = session->tabs->first().toObject();
        QVERIFY(state.value("tabPinned").toBool());
        QCOMPARE(state.value("title").toString(), QString("Renamed draft *"));
        QVERIFY(state.value("tabLastUsed").toString().toULongLong() > 0);
    }

    void completionLeavesTreeBranchesAndWorkspaceTabsClickable() {
        QWidget window;
        QHBoxLayout layout(&window);
        quesail::ui::ObjectTree tree;
        tree.setHeaderHidden(true);
        auto* group = new QTreeWidgetItem(&tree, {"Owned group"});
        new QTreeWidgetItem(group, {"Owned child"});
        layout.addWidget(&tree);

        quesail::ui::WorkspaceTabs tabs;
        auto* alternate = new QWidget;
        auto* editor = new SqlEditor;
        tabs.addTab(alternate, "Alternate");
        tabs.addTab(editor, "SQL");
        tabs.setCurrentWidget(editor);
        layout.addWidget(&tabs, 3);
        connect(&tabs, &QTabWidget::tabCloseRequested, &tabs, &QTabWidget::removeTab);
        window.resize(1000, 640);
        window.show();
        window.activateWindow();
        editor->setFocus();
        QTRY_VERIFY(editor->hasFocus());
        auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
        QVERIFY(popup);
        auto clickWindow = [&](QWidget* target, QPoint pos) {
            QTest::mouseClick(window.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                              target->mapTo(&window, pos));
        };
        const auto item = tree.visualItemRect(group);
        const QPoint arrow(item.left() - tree.indentation() / 2, item.center().y());

        QTest::keyClicks(editor, "S");
        QTRY_VERIFY(popup->isVisible());
        QVERIFY(!QApplication::activePopupWidget());
        clickWindow(tree.viewport(), arrow);
        QVERIFY(group->isExpanded());
        QVERIFY(!popup->isVisible());
        clickWindow(tree.viewport(), arrow);
        QVERIFY(!group->isExpanded());

        editor->setFocus();
        QTest::keyClicks(editor, "E");
        QTRY_VERIFY(popup->isVisible());
        auto* bar = tabs.tabBar();
        const auto alternateTab = bar->tabRect(0);
        clickWindow(bar, {alternateTab.left() + 12, alternateTab.center().y()});
        QCOMPARE(tabs.currentWidget(), alternate);
        QVERIFY(!popup->isVisible());

        tabs.setCurrentWidget(editor);
        editor->setFocus();
        QTest::keyClicks(editor, "L");
        QTRY_VERIFY(popup->isVisible());
        const auto firstCandidate = popup->model()->index(0, 0);
        const auto insertText = firstCandidate.data(Qt::UserRole).toString();
        clickWindow(popup->viewport(), popup->visualRect(firstCandidate).center());
        QCOMPARE(editor->toPlainText(), insertText);
        QVERIFY(editor->hasFocus());
        QVERIFY(!popup->isVisible());

        editor->clear();
        QTest::keyClicks(editor, "S");
        QTRY_VERIFY(popup->isVisible());
        auto* close = bar->tabButton(1, QTabBar::RightSide);
        QVERIFY(close && close->isVisible());
        clickWindow(close, close->rect().center());
        QCOMPARE(tabs.count(), 1);
        QCOMPARE(tabs.currentWidget(), alternate);
        QVERIFY(!popup->isVisible());
    }
    void connectionAndWorkspaceHoverCardsShowContextWithoutSelecting() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        quesail::ConnectionProfile profile;
        profile.id = "hover-fixture";
        profile.name = "Local <dev>";
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.host = "127.0.0.1";
        profile.port = 3306;
        profile.database = "sandbox";
        profile.user = "reader";
        profile.serverVersion = "8.4.9";
        quesail::ProfileStore(directory.filePath("quesail.sqlite")).save({profile});

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        QCoreApplication::processEvents();
        auto* navigation = window.findChild<NavigationPane*>("navigationPane");
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(navigation && tree && tabs);
        auto* connection = navigation->connectionItem(profile.id);
        QVERIFY(connection);
        const auto originalSelection = tree->currentItem();
        const auto preview = qEnvironmentVariable("QUESAIL_HOVER_PREVIEW_DIR");

        const auto showDetails = [](QWidget* anchor, const QPoint& position) {
            QHelpEvent event(QEvent::ToolTip, position, anchor->mapToGlobal(position));
            QApplication::sendEvent(anchor, &event);
        };
        const auto hasText = [](const QWidget* card, const QString& text) {
            for (auto* label : card->findChildren<QLabel*>())
                if (label->text() == text && label->textFormat() == Qt::PlainText) return true;
            return false;
        };

        const auto connectionPoint = tree->visualItemRect(connection).center();
        showDetails(tree->viewport(), connectionPoint);
        auto* connectionCard = tree->findChild<QFrame*>("hoverDetailsCard");
        QVERIFY(connectionCard && connectionCard->isVisible());
        QVERIFY(connectionCard->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
        QVERIFY(hasText(connectionCard, profile.name));
        QVERIFY(hasText(connectionCard, profile.host));
        QVERIFY(hasText(connectionCard, profile.user));
        QVERIFY(hasText(connectionCard, profile.serverVersion));
        QCOMPARE(tree->currentItem(), originalSelection);
        const auto beforeMove = connectionCard->pos();
        auto* viewport = tree->viewport();
        const auto movedPoint = connectionPoint + QPoint(10, 0);
        QMouseEvent movement(QEvent::MouseMove, movedPoint, viewport->mapToGlobal(movedPoint),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &movement);
        QVERIFY(connectionCard->isVisible());
        QCOMPARE(connectionCard->pos(), beforeMove + QPoint(10, 0));
        const auto previewImage = connectionCard->grab().toImage();
        QCOMPARE(previewImage.pixelColor(previewImage.width() / 2, previewImage.height() - 5), QColor(Qt::white));
        if (!preview.isEmpty())
            QVERIFY(previewImage.save(QDir(preview).filePath("connection-hover.png")));
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(tree->viewport(), &leave);
        QVERIFY(!connectionCard->isVisible());

        auto* service = window.findChild<quesail::QueryService*>();
        QVERIFY(service);
        connection->setData(0, Qt::UserRole + 3, true);
        auto addChild = [&](QTreeWidgetItem* parent, const QString& kind, const QString& name) {
            auto* item = new QTreeWidgetItem(parent, {name});
            quesail::CatalogNode node;
            node.kind = kind;
            node.name = name;
            node.database = profile.database;
            if (kind == "schema") node.schema = name;
            item->setData(0, Qt::UserRole, profile.id);
            item->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
            item->setData(0, Qt::UserRole + 3, true);
            item->setToolTip(0, "已关闭");
            item->setIcon(0, quesail::ui::objectIcon(kind, true));
            return item;
        };
        auto* database = addChild(connection, "database", profile.database);
        auto* schema = addChild(database, "schema", "reporting");
        connection->setExpanded(true);
        database->setExpanded(true);
        QCoreApplication::processEvents();
        showDetails(viewport, tree->visualItemRect(database).center());
        QVERIFY(connectionCard->isVisible());
        QVERIFY(hasText(connectionCard, profile.database));
        QVERIFY(hasText(connectionCard, profile.name));
        QVERIFY(hasText(connectionCard, "已关闭"));
        if (!preview.isEmpty())
            QVERIFY(connectionCard->grab().save(QDir(preview).filePath("database-hover.png")));
        showDetails(viewport, tree->visualItemRect(schema).center());
        QVERIFY(connectionCard->isVisible());
        QVERIFY(hasText(connectionCard, "reporting"));
        QVERIFY(hasText(connectionCard, profile.database));
        QCOMPARE(tree->currentItem(), originalSelection);
        QApplication::sendEvent(viewport, &leave);
        QVERIFY(!connectionCard->isVisible());

        auto* pane = dynamic_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(pane);
        pane->profileId = profile.id;
        pane->database = profile.database;
        pane->schema = "reporting";
        pane->script.path = directory.filePath("analytical-query.sql");
        int index = tabs->currentIndex();
        tabs->setTabText(index, "Reporting query");
        QCoreApplication::processEvents();
        auto* tabBar = tabs->tabBar();
        showDetails(tabBar, tabBar->tabRect(index).center());
        auto* tabCard = tabBar->findChild<QFrame*>("hoverDetailsCard");
        QVERIFY(tabCard && tabCard->isVisible());
        QVERIFY(hasText(tabCard, "Reporting query"));
        QVERIFY(hasText(tabCard, profile.name));
        QVERIFY(hasText(tabCard, profile.database));
        QVERIFY(hasText(tabCard, "reporting"));
        QVERIFY(hasText(tabCard, "文件"));
        QCOMPARE(tabs->currentIndex(), index);
        if (!preview.isEmpty())
            QVERIFY(tabCard->grab().save(QDir(preview).filePath("workspace-tab-hover.png")));
        QApplication::sendEvent(tabBar, &leave);
        QVERIFY(!tabCard->isVisible());
        QCOMPARE(service->sessionCount(), 0);
    }

    void sharedMessageDialogKeepsSafeKeyboardDefaultsAndReadableDetails() {
        using quesail::ui::MessageDialog;
        MessageDialog prompt(QMessageBox::Question, "未保存的更改",
            "“订单查询”还有未保存修改。关闭前是否保存到文件？",
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        prompt.show();
        QCoreApplication::processEvents();
        auto* cancel = prompt.button(QMessageBox::Cancel);
        QVERIFY(cancel->isDefault());
        QVERIFY(prompt.button(QMessageBox::Save)->property("messagePrimary").toBool());
        const auto preview = qEnvironmentVariable("QUESAIL_DIALOG_PREVIEW_DIR");
        if (!preview.isEmpty())
            QVERIFY(prompt.grab().save(QDir(preview).filePath("unsaved-dialog.png")));
        QTest::keyClick(&prompt, Qt::Key_Return);
        QCOMPARE(prompt.result(), int(QMessageBox::Cancel));

        MessageDialog update(QMessageBox::Warning, "暂时无法检查更新",
            "GitHub API 请求已达上限。可在 12:14:04 后重新检查，或直接打开发布页。",
            QMessageBox::Close);
        update.setDefaultButton(QMessageBox::Close);
        auto* release = update.addButton("查看 GitHub 发布", QMessageBox::ActionRole);
        release->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Link, false));
        update.show();
        QCoreApplication::processEvents();
        if (!preview.isEmpty())
            QVERIFY(update.grab().save(QDir(preview).filePath("update-dialog.png")));
        QTest::mouseClick(release, Qt::LeftButton);
        QCOMPARE(update.clickedButton(), release);
        QVERIFY(!update.isVisible());

        MessageDialog details(QMessageBox::Information, "操作详情", "查看本次操作的详细信息。",
                              QMessageBox::Ok);
        details.setDetailedText("第一项\n第二项");
        details.show();
        auto* reveal = details.findChild<QPushButton*>("showMessageDetails");
        auto* text = details.findChild<QPlainTextEdit*>();
        QVERIFY(reveal && text && !text->isVisible());
        QTest::mouseClick(reveal, Qt::LeftButton);
        QVERIFY(text->isVisible());
        QCOMPARE(text->toPlainText(), details.detailedText());
        QTest::mouseClick(reveal, Qt::LeftButton);
        QVERIFY(!text->isVisible());
    }

    void diagnosticHoverCardIsBoundedEscapedAndNonActivating() {
      SqlEditor editor;editor.applyPreferences(14,2,false,false);editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
      editor.setPlainText("SELECT FROM");editor.resize(780,460);editor.show();editor.activateWindow();editor.setFocus();
      QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(),4000);
      const auto mark=editor.diagnostics().front();auto cursor=editor.textCursor();cursor.setPosition(mark.begin);editor.setTextCursor(cursor);
      const auto caret=editor.cursorRect(cursor);QHelpEvent help(QEvent::ToolTip,caret.center(),editor.viewport()->mapToGlobal(caret.center()));
      QApplication::sendEvent(editor.viewport(),&help);auto *card=editor.findChild<QFrame*>("sqlDiagnosticCard");QVERIFY(card);QVERIFY(card->isVisible());
      QVERIFY(card->testAttribute(Qt::WA_ShowWithoutActivating));QVERIFY(editor.hasFocus());
      QEvent leaving(QEvent::Leave);QApplication::sendEvent(editor.viewport(),&leaving);
      QVERIFY(card->isVisible());
      auto* copy=card->findChild<QPushButton*>("copySqlDiagnostic");QVERIFY(copy);
      QTest::mouseClick(copy,Qt::LeftButton);
      QVERIFY(QApplication::clipboard()->text().contains(mark.message));
      auto *title=card->findChild<QLabel*>("diagnosticCardTitle"),*body=card->findChild<QLabel*>("diagnosticCardBody"),*footer=card->findChild<QLabel*>("diagnosticCardFooter");
      QVERIFY(title && body && footer);QVERIFY(title->text().contains("SQL"));QVERIFY(footer->text().contains("第 1 行"));QCOMPARE(body->textFormat(),Qt::PlainText);QVERIFY(card->width()<=440);
      const auto screenshot=qEnvironmentVariable("QUESAIL_TEST_HOVER_SCREENSHOT");if(!screenshot.isEmpty())QVERIFY(card->grab().save(screenshot));
      QTest::keyClick(&editor,Qt::Key_End);QVERIFY(!card->isVisible());QCOMPARE(editor.toPlainText(),QString("SELECT FROM"));
      // A completion popup above the cursor must also leave a full gap.
      QWidget hint;hint.resize(300,220);auto area=QGuiApplication::primaryScreen()->availableGeometry();
      QRect lowCaret(area.left()+30,area.bottom()-45,2,20);QVERIFY(quesail::ui::placeEditorHint(&hint,lowCaret,32));
      QVERIFY(hint.geometry().bottom()<=lowCaret.top()-32);QVERIFY(area.contains(hint.geometry()));
    }
    void completionSettingsMigrateThePreviousDefault() {
        QTemporaryDir owned;const auto path=owned.filePath("settings.json");ApplicationSettings settings;QCOMPARE(settings.completionMinPrefix,1);settings.completionMinPrefix=2;saveApplicationSettings(path,settings);
        QCOMPARE(loadApplicationSettings(path).completionMinPrefix,2);
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));auto root=QJsonDocument::fromJson(file.readAll()).object();file.close();root.remove("completionBehaviorVersion");QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(root).toJson());file.close();QCOMPARE(loadApplicationSettings(path).completionMinPrefix,1);
        root["completionMinPrefix"]=3;QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(root).toJson());file.close();QCOMPARE(loadApplicationSettings(path).completionMinPrefix,3);
    }
    void sqlEditorContextCommandsPreserveSelectionAndRouteToOwner() {
        QTemporaryDir owned;MainWindow window(withSqliteFixture(owned.path()));window.show();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        pane->editor->setPlainText("SELECT 1;\nSELECT 2;");auto cursor=pane->editor->textCursor();cursor.setPosition(10);cursor.movePosition(QTextCursor::End,QTextCursor::KeepAnchor);pane->editor->setTextCursor(cursor);
        const auto selection=pane->editor->textCursor().selectedText();
        QSignalSpy executed(&window,&MainWindow::queryFinished);QString failure;int seen=0;
        for(const auto& command:{QString("editorConvertSql"),QString("editorOptimizeSql")}) {
            QTimer poll;poll.setInterval(10);bool routed=false,selected=false;
            connect(&poll,&QTimer::timeout,[&]{
                if(auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget())){
                    auto* action=menu->findChild<QAction*>(command);if(!action){failure="missing editor command";menu->close();return;}
                    const auto entries = menu->actions();
                    const auto copy = std::find_if(entries.cbegin(), entries.cend(), [](const QAction* entry) {
                        return entry->objectName() == "edit-copy";
                    });
                    if (action->icon().pixmap(16, 16).isNull() || copy == entries.cend() ||
                        (*copy)->icon().pixmap(16, 16).isNull()) {
                        failure = "missing editor menu icon";
                        menu->close();
                        return;
                    }
                    if(!selected){selected=true;action->trigger();menu->close();}
                }
                if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
                    const auto expected=command=="editorConvertSql"?QString("sqlConversionDialog"):QString("sqlOptimizationDialog");
                    if(dialog->objectName()!=expected){failure="wrong editor command target";dialog->reject();return;}
                    auto* source=dialog->findChild<SqlEditor*>(command=="editorConvertSql"?"conversionSource":"optimizationSource");
                    routed=source && source->toPlainText()==selection;dialog->reject();++seen;
                }
            });
            QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,[&]{failure="context command timed out";if(auto* w=QApplication::activePopupWidget())w->close();if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(5000);poll.start();
            QContextMenuEvent event(QContextMenuEvent::Keyboard,QPoint(20,20),pane->editor->mapToGlobal(QPoint(20,20)));QCoreApplication::sendEvent(pane->editor,&event);
            QTRY_VERIFY_WITH_TIMEOUT(routed || !failure.isEmpty(),5000);poll.stop();deadline.stop();QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(selected && routed);QCOMPARE(pane->editor->textCursor().selectedText(),selection);
        }
        QCOMPARE(seen,2);QCOMPARE(executed.count(),0);
    }
    void sourceSqlToolsUseTheirOwnSelectionWhileAnotherTabIsActive() {
        QTemporaryDir directory;
        quesail::test::sqliteFixture(directory.path());
        QJsonObject node{{"kind", "view"}, {"object", "owned_view"}, {"schema", "main"}};
        QJsonObject source{{"kind", "source"}, {"profileId", "sqlite-fixture"}, {"node", node},
                           {"sql", "CREATE VIEW owned_view AS\nSELECT 271 AS value\nFROM customers;"}};
        QJsonObject query{{"kind", "query"}, {"profileId", "sqlite-fixture"}, {"sql", "SELECT 42;"}};
        quesail::LocalStore(quesail::localStorePath(directory.path())).putDocument(
            "workspace-session", QJsonDocument(QJsonObject{{"queries", QJsonArray{query, source}},
                                                            {"active", 0}}).toJson());
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *pane = window.findChild<SourcePane *>();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        QVERIFY(pane && tabs);
        QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()));
        auto cursor = pane->editor->textCursor();
        cursor.setPosition(QString("CREATE VIEW owned_view AS\n").size());
        cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        pane->editor->setTextCursor(cursor);
        const QString selected = "SELECT 271 AS value\nFROM customers;";
        QCOMPARE(pane->editor->selectedSqlOrAll(), selected);

        QSignalSpy executed(&window, &MainWindow::queryFinished);
        for (const auto convert : {true, false}) {
            QString dialogName, input;
            QTimer closeDialog;
            connect(&closeDialog, &QTimer::timeout, &window, [&] {
                if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                    dialogName = dialog->objectName();
                    if (auto *editor = dialog->findChild<SqlEditor *>(
                            convert ? "conversionSource" : "optimizationSource"))
                        input = editor->toPlainText();
                    dialog->reject();
                }
            });
            closeDialog.start(10);
            QVERIFY(QMetaObject::invokeMethod(pane->editor,
                convert ? "conversionRequested" : "optimizationRequested", Qt::DirectConnection));
            QCOMPARE(dialogName, QString(convert ? "sqlConversionDialog" : "sqlOptimizationDialog"));
            QCOMPARE(input, selected);
        }
        QCOMPARE(executed.count(), 0);
        QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()));
    }
    void contextualCompletionInsertsColumnsAndTemplates() {
        using namespace quesail;
        SqlEditor editor;editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");
        auto metadata=std::make_shared<MetadataSnapshot>();metadata->driver=DatabaseKind::PostgreSQL;metadata->database="owned";metadata->schema="public";metadata->verified=true;metadata->refreshedMs=QDateTime::currentMSecsSinceEpoch();metadata->tablesComplete=metadata->columnsComplete=true;metadata->searchPath={"public"};
        MetadataObject object;object.kind="table";object.database="owned";object.schema="public";object.name="owned_users";object.columns={{"name","text",{},0,true,false,false},{"id","integer",{},1,true,false,false}};metadata->objects.push_back(object);editor.setMetadataSnapshot(metadata);
        editor.resize(800,500);editor.show();editor.activateWindow();editor.setFocus();editor.setPlainText("SELECT u.na FROM owned_users u;");auto cursor=editor.textCursor();cursor.setPosition(11);editor.setTextCursor(cursor);
        auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");QVERIFY(popup);QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTRY_VERIFY(popup->isVisible());
        auto index=popup->model()->index(0,0);QCOMPARE(index.data().toString(),QString("name"));QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("SELECT u.name FROM owned_users u;"));editor.undo();QCOMPARE(editor.toPlainText(),QString("SELECT u.na FROM owned_users u;"));
        editor.setPlainText("CREATE TA");cursor=editor.textCursor();cursor.movePosition(QTextCursor::End);editor.setTextCursor(cursor);editor.activateWindow();editor.setFocus();QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 rows=%2 status=%3").arg(editor.hasFocus()).arg(popup->model()->rowCount()).arg(editor.property("sqlCompletionStatus").toString())));
        QModelIndex selected;for(int i=0;i<popup->model()->rowCount();++i){auto item=popup->model()->index(i,0);if(item.data(Qt::UserRole).toString().startsWith("CREATE TABLE"))selected=item;}QVERIFY(selected.isValid());popup->setCurrentIndex(selected);QTest::keyClick(&editor,Qt::Key_Return);QVERIFY(editor.toPlainText().startsWith("CREATE TABLE object_name"));QCOMPARE(editor.textCursor().selectedText(),QString("object_name"));
        editor.setPlainText("SELECT u. FROM owned_users u;");cursor=editor.textCursor();cursor.setPosition(9);editor.setTextCursor(cursor);editor.activateWindow();editor.setFocus();QInputMethodEvent composition;composition.setCommitString("n");QCoreApplication::sendEvent(&editor,&composition);QTRY_VERIFY(popup->isVisible());QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("SELECT u.name FROM owned_users u;"));
        const auto completeColumn = [&](const QString &source, const QString &tail, const QString &expected) {
            editor.setPlainText(source + tail);
            auto at = editor.textCursor();
            at.setPosition(source.size());
            editor.setTextCursor(at);
            editor.activateWindow();
            editor.setFocus();
            QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);
            QTRY_VERIFY(popup->isVisible());
            QCOMPARE(popup->model()->rowCount(),1);
            QCOMPARE(popup->model()->index(0,0).data().toString(),QString("name"));
            QTest::keyClick(&editor,Qt::Key_Tab);
            QCOMPARE(editor.toPlainText(),expected);
        };
        completeColumn("INSERT INTO owned_users(id, na",") VALUES (1, 'n');",
                       "INSERT INTO owned_users(id, name) VALUES (1, 'n');");
        completeColumn("SELECT * FROM owned_users u JOIN owned_users v USING (id, na",");",
                       "SELECT * FROM owned_users u JOIN owned_users v USING (id, name);");
        auto typePunctuation = [&](const QString &text, const char *punctuation) {
            editor.setPlainText(text);
            auto at = editor.textCursor();
            at.movePosition(QTextCursor::End);
            editor.setTextCursor(at);
            editor.setFocus();
            QTest::keyClicks(&editor,punctuation);
        };
        typePunctuation("INSERT INTO owned_users", "(");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(),2);
        // With zero document margin the caret can reach the viewport edge
        // when the editor scrolls horizontally to the newly inserted comma.
        editor.resize(400, 500);
        typePunctuation("SELECT * FROM owned_users u JOIN owned_users v USING (id", ",");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(),1);
        QCOMPARE(popup->model()->index(0,0).data().toString(),QString("name"));
        editor.resize(800, 500);
        QSignalSpy punctuationReady(editor.findChild<SqlCompletionController*>(),&SqlCompletionController::ready);
        typePunctuation("CREATE TABLE own_ref(id int REFERENCES owned_users", "(");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(),2);
        typePunctuation("SELECT COUNT(*) OVER ", "(");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(),2);
        QStringList windowChoices;
        for (int row=0;row<popup->model()->rowCount();++row)
            windowChoices.push_back(popup->model()->index(row,0).data().toString());
        QVERIFY(windowChoices.contains("PARTITION BY") && windowChoices.contains("ORDER BY"));
        punctuationReady.clear();
        typePunctuation("SELECT id FROM owned_users WHERE COALESCE", "(");
        QTRY_VERIFY(!punctuationReady.isEmpty());
        QTRY_VERIFY(popup->isVisible());
        QStringList argumentChoices;
        for (int row = 0; row < popup->model()->rowCount(); ++row)
            argumentChoices.push_back(popup->model()->index(row, 0).data().toString());
        QVERIFY(argumentChoices.contains("id") && argumentChoices.contains("name"));
        editor.setDiagnosticContext(DatabaseKind::MySQL,"different",{});editor.setPlainText("SELECT * FROM own");cursor=editor.textCursor();cursor.movePosition(QTextCursor::End);editor.setTextCursor(cursor);QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTest::qWait(300);QVERIFY(!popup->isVisible());
    }
    void conversionDoesNotRequireTablesInAFreshDirectorySnapshot() {
        using namespace quesail;using namespace quesail::sql::compiler;
        auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        NameResolutionContext names;names.dialect=Dialect::PostgreSQL;names.database="owned";names.schema="public";
        const QString text="SELECT id FROM future_orders;";auto cancelled=std::make_shared<std::atomic_bool>(false);
        auto checked=checkEditorSql(text,DatabaseKind::PostgreSQL,"owned","public",cancelled,snapshot);QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto& d){return d.metadata;}));
        QTimer poll;poll.setInterval(10);bool started=false,converted=false;QString failure;
        connect(&poll,&QTimer::timeout,[&]{if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
            if(d->objectName()!="sqlConversionDialog")return;auto* run=d->findChild<QToolButton*>("convertSqlNow");auto* output=d->findChild<QPlainTextEdit*>("conversionOutput");
            if(!started){started=true;run->click();return;}
            if(!run->isEnabled())return;
            converted=output->toPlainText().contains("future_orders");if(!converted)failure=d->findChild<QLabel*>("conversionStatus")->text();d->reject();
        }});
        QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,[&]{failure="conversion timed out";if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(5000);poll.start();showSqlConversion(nullptr,Dialect::PostgreSQL,text,names,snapshot);poll.stop();deadline.stop();QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(converted);
    }
    void sqlConversionDialogIsAtomicAndInvalidatesEditedResults() {
        using namespace quesail::sql::compiler;
        const QString original="CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC SQL SECURITY INVOKER BEGIN DECLARE v INTEGER DEFAULT p+1; RETURN v; END;";
        QTimer poll;poll.setInterval(10);int stage=0;bool success=false,scope=false,cleared=false,failed=false,explained=false,highlighted=false;QPointer<QDialog> active;
        connect(&poll,&QTimer::timeout,[&]{
            auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d||d->objectName()!="sqlConversionDialog")return;active=d;
            auto* input=d->findChild<SqlEditor*>("conversionSource");auto* output=d->findChild<QPlainTextEdit*>("conversionOutput");auto* model=d->findChild<QPlainTextEdit*>("conversionModel");auto* run=d->findChild<QToolButton*>("convertSqlNow");auto* copy=d->findChild<QToolButton*>("copyConvertedSql");auto* errors=d->findChild<QListWidget*>("conversionDiagnostics");
            auto* changes=d->findChild<QListWidget*>("conversionChanges");
            if(stage==0){stage=1;run->click();}
            else if(stage==1 && !output->toPlainText().isEmpty()) {success=input->toPlainText()==original;scope=model->toPlainText().contains("boundSymbols");explained=changes->count()>0 && changes->item(0)->text().contains("作用域");highlighted=output->isReadOnly() && !output->document()->firstBlock().layout()->formats().isEmpty();copy->click();success=success && QApplication::clipboard()->text()==output->toPlainText();input->setPlainText("SELECT NOW();");cleared=output->toPlainText().isEmpty() && model->toPlainText().isEmpty() && !copy->isEnabled() && changes->count()==0;stage=2;run->click();}
            else if(stage==2 && run->isEnabled() && errors->count()>0){failed=output->toPlainText().isEmpty() && !copy->isEnabled();stage=3;d->reject();}
        });
        poll.start();QTimer watchdog;watchdog.setSingleShot(true);connect(&watchdog,&QTimer::timeout,[&]{if(active)active->reject();else if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});watchdog.start(5000);
        showSqlConversion(nullptr,Dialect::MySQL,original);poll.stop();QCOMPARE(stage,3);QVERIFY(success);QVERIFY(scope);QVERIFY(explained);QVERIFY(highlighted);QVERIFY(cleared);QVERIFY(failed);
    }
    void sqlConversionUsesSelectedSqlServerNullMode() {
        using namespace quesail::sql::compiler;
        QString failure;
        int stage = 0;
        QTimer poll;
        poll.setInterval(15);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
            auto *mode = dialog->findChild<QComboBox *>("conversionSourceAnsiNulls");
            auto *targetMode = dialog->findChild<QComboBox *>("conversionTargetAnsiNulls");
            auto *run = dialog->findChild<QToolButton *>("convertSqlNow");
            auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
            auto *diagnostics = dialog->findChild<QListWidget *>("conversionDiagnostics");
            if (!mode || !mode->isVisible() || !targetMode || targetMode->isVisible() || !run || !output || !diagnostics) {
                failure = "SQL Server source mode control is missing or visible for the wrong dialect";
                dialog->reject();
                return;
            }
            if (!run->isEnabled()) return;
            if (stage == 0) {
                ++stage;
                run->click();
            } else if (stage == 1) {
                if (diagnostics->count() == 0 || !output->toPlainText().isEmpty()) {
                    failure = "conversion accepted unknown ANSI_NULLS";
                    dialog->reject();
                    return;
                }
                ++stage;
                mode->setCurrentIndex(mode->findText("OFF"));
                run->click();
            } else {
                if (!output->toPlainText().contains("NULL IS NULL"))
                    failure = "conversion did not use the selected ANSI_NULLS OFF mode";
                ++stage;
                dialog->reject();
            }
        });
        QTimer watchdog;
        watchdog.setSingleShot(true);
        connect(&watchdog, &QTimer::timeout, this, [&] {
            failure = "SQL Server mode conversion timed out";
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        watchdog.start(5000);
        poll.start();
        showSqlConversion(nullptr, Dialect::SQLServer, "SELECT 1 WHERE NULL = NULL;");
        poll.stop();
        watchdog.stop();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(stage, 3);
    }
    void sqlConversionVersionsAreIndependent() {
        using namespace quesail::sql::compiler;
        using quesail::DatabaseKind;
        using quesail::DatabaseVersion;
        const QString source = "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY FALSE);";
        ServerVersionOptions versions;
        versions.postgresMajor = 19;
        int stage = 0;
        QString failure;
        QTimer poll;
        poll.setInterval(15);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
            auto *dialect = dialog->findChild<QComboBox *>("conversionTargetDialect");
            auto *target = dialog->findChild<QComboBox *>("conversionTargetVersion");
            auto *editor = dialog->findChild<SqlEditor *>("conversionSource");
            auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
            auto *start = dialog->findChild<QToolButton *>("convertSqlNow");
            auto *changes = dialog->findChild<QListWidget *>("conversionChanges");
            if (!dialect || !target || !editor || !output || !start || !changes ||
                editor->serverVersions().postgresMajor != 19) {
                failure = "missing conversion version controls";
                dialog->reject();
                return;
            }
            if (!start->isEnabled()) return;
            const auto choose = [&](DatabaseVersion version) {
                const auto index = target->findData(QVariant::fromValue(version));
                if (index < 0) {
                    failure = "requested PostgreSQL version was unavailable";
                    dialog->reject();
                    return false;
                }
                target->setCurrentIndex(index);
                return true;
            };
            if (stage == 0) {
                dialect->setCurrentIndex(dialect->findData(int(Dialect::PostgreSQL)));
                if (!choose(DatabaseVersion::PostgreSQL18)) return;
                stage = 1;
                start->click();
            } else if (stage == 1) {
                if (output->toPlainText().isEmpty() || output->toPlainText().contains("FORCE_ARRAY") ||
                    !changes->count() || !changes->item(0)->text().contains("FORCE_ARRAY FALSE")) {
                    failure = "PostgreSQL 18 downgrade lost the output or option change";
                    dialog->reject();
                    return;
                }
                if (!choose(DatabaseVersion::PostgreSQL19)) return;
                if (!output->toPlainText().isEmpty()) {
                    failure = "target version change retained invalidated output";
                    dialog->reject();
                    return;
                }
                stage = 2;
                start->click();
            } else {
                if (output->toPlainText().contains("FORCE_ARRAY FALSE")) stage = 3;
                else failure = "PostgreSQL 19 output did not retain FORCE_ARRAY";
                dialog->accept();
            }
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, this, [&] {
            failure = "version-specific conversion timed out";
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        poll.start();
        deadline.start(8000);
        showSqlConversion(nullptr, Dialect::PostgreSQL, source, {}, {}, {}, {},
                          DatabaseKind::PostgreSQL, versions);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(stage, 3);
    }
    void localOptimizationUsesTheQueryServerVersion() {
        using namespace quesail::sql::compiler;
        ServerVersionOptions versions;
        versions.postgresMajor = 18;
        NameResolutionContext context;
        context.dialect = Dialect::PostgreSQL;
        int stage = 0;
        QString failure;
        QTimer poll;
        poll.setInterval(15);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog->objectName() != "sqlOptimizationDialog") return;
            auto *start = dialog->findChild<QToolButton *>("optimizeSqlNow");
            auto *advice = dialog->findChild<QListWidget *>("optimizationAdvice");
            auto *editor = dialog->findChild<SqlEditor *>("optimizationSource");
            if (!start || !advice || !editor || editor->serverVersions().postgresMajor != 18) {
                failure = "optimization editor has no connection version";
                dialog->reject();
                return;
            }
            if (!start->isEnabled()) return;
            if (stage == 0) {
                stage = 1;
                start->click();
            } else {
                if (advice->count() && advice->item(0)->text().contains("PostgreSQL 19")) stage = 2;
                else failure = "optimization parser did not enforce the PostgreSQL version";
                dialog->accept();
            }
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, this, [&] {
            failure = "version-specific optimization timed out";
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
        });
        poll.start();
        deadline.start(8000);
        showSqlOptimization(nullptr, Dialect::PostgreSQL,
            "SELECT FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY v) FROM (VALUES (1)) t(v);",
            context, {}, {}, {}, {}, {}, quesail::DatabaseKind::PostgreSQL, versions);
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(stage, 2);
    }
    void queryToolbarHitTargetsFollowTheVisibleTab() {
        QTemporaryDir owned;MainWindow window(withSqliteFixture(owned.path()));window.resize(1728,970);window.show();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        window.findChild<QToolButton*>("newQuery")->click();
        QTest::qWait(50);
        auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        QVERIFY(!pane->findChild<QToolButton*>("formatSettings"));
        for(auto* widget:QList<QWidget*>{pane->run,pane->format,pane->connection,pane->databaseContext}) {
            const auto center=widget->mapTo(&window,widget->rect().center());
            auto* target=window.childAt(center);
            QVERIFY2(target==widget || widget->isAncestorOf(target),qPrintable(QString("%1 hit %2 (%3)").arg(widget->objectName(),target?target->objectName():"null",target?target->metaObject()->className():"null")));
        }
    }
    void mysqlAndMariaDbTriggerNavigationMenusCreateDrafts() {
        using namespace quesail;
        for(auto driver:{DatabaseKind::MySQL,DatabaseKind::MariaDB}) {
            QTemporaryDir own;
            ConnectionProfile profile;profile.id="owned-trigger-menu";profile.name="Owned trigger menu";
            profile.driver=driver;profile.database="owned";profile.host="127.0.0.1";
            ProfileStore store(localStorePath(own.path()));store.save({profile});
            MainWindow window(withSqliteFixture(own.path()));window.resize(1200,800);window.show();
            auto* tree=window.findChild<QTreeWidget*>("connectionTree");QVERIFY(tree);
            auto* root=tree->topLevelItem(0);QVERIFY(root);
            // Synthetic catalog nodes exercise menu routing without a live server.
            CatalogNode folder;folder.kind="triggers";folder.name="触发器";folder.database="owned";
            folder.object="owned_table";folder.expandable=false;
            auto* item=new QTreeWidgetItem(root,{folder.name});item->setData(0,Qt::UserRole,profile.id);
            item->setData(0,Qt::UserRole+2,QVariant::fromValue(folder));
            {QSignalBlocker block(tree);root->setExpanded(true);}
            tree->setCurrentItem(item);
            bool created=false;
            QTimer::singleShot(20,&window,[&]{
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
                for(auto* action:menu->actions())if(action->text()=="新建触发器"){
                    QVERIFY(action->isEnabled());created=true;action->trigger();break;
                }
                menu->close();
            });
            QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                      Q_ARG(QPoint,tree->visualItemRect(item).center()));
            QVERIFY(created);
            auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);
            QVERIFY(pane->editor->toPlainText().contains("ON `owned`.`owned_table`"));
            QVERIFY(pane->run->isHidden());QVERIFY(!pane->debugger);
            CatalogNode trigger;trigger.kind="trigger";trigger.name=trigger.object="audit_owned";
            trigger.database="owned";trigger.key="owned_table";trigger.expandable=false;
            item->setData(0,Qt::UserRole+2,QVariant::fromValue(trigger));
            QSet<QString> labels;
            QTimer::singleShot(20,&window,[&]{
                if(auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget())){
                    for(auto* action:menu->actions())labels.insert(action->text());menu->close();
                }
            });
            QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                      Q_ARG(QPoint,tree->visualItemRect(item).center()));
            for(const auto& expected:{"设计 / 编辑定义","删除触发器","复制名称","刷新"})
                QVERIFY2(labels.contains(expected),expected);
            QVERIFY(!labels.contains("启用触发器"));QVERIFY(!labels.contains("生成调用 SQL"));
            window.close();
        }
    }
    void crossDatabaseTriggerEditorsRestoreTheirOwnDrafts() {
        using namespace quesail;
        for(auto kind:{DatabaseKind::SQLite,DatabaseKind::PostgreSQL,DatabaseKind::Oracle,
                       DatabaseKind::SQLServer,DatabaseKind::Db2,DatabaseKind::H2,
                       DatabaseKind::Dameng,DatabaseKind::OpenGauss}) {
            ConnectionProfile p;p.id="trigger-ui-owned";p.driver=kind;p.database="owned";
            CatalogNode n;n.kind="trigger";n.object=n.name="owned_trigger";n.schema="owned_schema";n.key="owned_table";
            SourcePane pane(p,n,false);pane.resize(1100,700);pane.show();
            QVERIFY(pane.run->isHidden());QVERIFY(pane.debug->isHidden());
            QVERIFY(pane.editor->toPlainText().contains("owned_table"));
            pane.name->setText("renamed_trigger");
            QVERIFY(pane.editor->toPlainText().contains("renamed_trigger"));
            QVERIFY(pane.editor->toPlainText().contains("owned_table"));
            if(usesPostgresTriggers(kind))QVERIFY(pane.editor->toPlainText().contains("RETURNS trigger"));
            auto definition=pane.baseline;definition.node=pane.desiredNode();definition.exists=true;
            definition.sql=pane.editor->toPlainText();definition.creationContext={{"state","R"},{"enabled",true}};
            pane.acceptDefinition(definition);pane.editor->appendPlainText("-- local draft");
            SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
            QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());
            QCOMPARE(restored.baseline.creationContext,definition.creationContext);
            QVERIFY(restored.dirty());
        }
    }
    void mysqlAndMariaDbTriggerEditorAndObjectBrowser() {
        using namespace quesail;
        for(auto driver:{DatabaseKind::MySQL,DatabaseKind::MariaDB}) {
            ConnectionProfile profile;profile.id="owned-trigger-ui";profile.name="Owned trigger UI";
            profile.driver=driver;profile.database="owned";
            CatalogNode trigger;trigger.kind="trigger";trigger.name=trigger.object="new_trigger";
            trigger.database="owned";trigger.key="owned_table";
            SourcePane draft(profile,trigger,false);draft.resize(1100,700);draft.show();
            QVERIFY(draft.editor->toPlainText().contains("ON `owned`.`owned_table`"));
            QVERIFY(draft.run->isHidden());QVERIFY(draft.debug->isHidden());
            QVERIFY(draft.save->isEnabled());
            draft.name->setText("audit_insert");
            QVERIFY(draft.editor->toPlainText().contains("TRIGGER `owned`.`audit_insert`"));
            QVERIFY(draft.editor->toPlainText().contains("ON `owned`.`owned_table`"));
            auto definition=draft.baseline;definition.node=draft.desiredNode();definition.exists=true;
            definition.sql=draft.editor->toPlainText();
            definition.creationContext={{"table","owned_table"},{"next","another_trigger"},{"charset","utf8mb4"}};
            draft.acceptDefinition(definition);QVERIFY(!draft.dirty());
            draft.editor->appendPlainText("-- local draft");
            SourcePane restored(profile,trigger,true);restored.restoreState(draft.sessionState());
            QCOMPARE(restored.baseline.creationContext,definition.creationContext);QVERIFY(restored.dirty());
            auto readonly=profile;readonly.readOnly=true;
            SourcePane readOnlyPane(readonly,trigger,true);readOnlyPane.acceptDefinition(definition);
            readOnlyPane.editor->appendPlainText("-- unsaved");QVERIFY(!readOnlyPane.save->isEnabled());
            CatalogNode folder;folder.kind="triggers";folder.name="触发器";folder.database="owned";
            ObjectsPane browser;browser.setContext(profile,folder);browser.setNodes({definition.node},true);
            auto* list=browser.findChild<QTableView*>("objectList");
            QVERIFY(list);list->setCurrentIndex(list->model()->index(0,0));
            QCOMPARE(browser.findChild<QToolButton*>("newBrowserObject")->text(),QString("新建触发器"));
            QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
            QVERIFY(browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
        }
    }
    void sourceDesignerOffersLocalFormatting() {
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.id = "format-test";
        for (const auto* kind : {"function", "procedure", "trigger", "view"}) {
            quesail::CatalogNode node;
            node.kind = kind;
            node.object = "example";
            SourcePane pane(profile, node, false);
            QSignalSpy format(&pane, &SourcePane::formatRequested);
            auto* button = pane.findChild<QToolButton*>("formatSource");
            QVERIFY(button);
            button->click();
            QCOMPARE(format.count(), 1);
            QVERIFY(!pane.findChild<QToolButton*>("formatSourceSettings"));
            QVERIFY(!pane.save->icon().isNull());
            auto* outline = pane.findChild<QToolButton*>("toggleSqlOutline");
            QVERIFY(outline && !outline->icon().isNull());
        }
    }
    void restoredDefinitionKeepsTextClearOfLineNumbers() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        CatalogNode node;
        node.kind = "function";
        node.object = "f_get_quantity";
        SourcePane pane(profile, node, false);
        auto* editor = pane.editor;
        auto* gutter = editor->findChild<QWidget*>("sqlLineNumbers");
        QVERIFY(gutter);
        editor->applyPreferences(15, 2, false);
        pane.resize(900, 690);

        auto draft = pane.sessionState();
        const QString sql =
            "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT\nBEGIN\n" +
            QString("  -- restored draft\n").repeated(27) + "  RETURN _id;\nEND$$";
        draft["sql"] = sql;
        pane.restoreState(draft);
        pane.show();
        QTRY_VERIFY(editor->viewport()->isVisible());
        QCOMPARE(editor->toPlainText(), sql);
        QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
        QCOMPARE(gutter->width(), editor->gutterWidth());
        QCOMPARE(editor->document()->documentMargin(), qreal(0));
        const auto caret = editor->cursorRect(QTextCursor(editor->document()));
        QCOMPARE(caret.topLeft(), QPoint(0, 0));

        draft["sql"] = "SELECT 1;";
        pane.restoreState(draft);
        QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
        QCOMPARE(gutter->width(), editor->gutterWidth());
        editor->applyPreferences(20, 2, true);
        QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
    }
    void mysqlFunctionDesignerCompletesParameterInDelimitedDraft() {
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::MySQL;
        quesail::CatalogNode node;
        node.kind = "function";
        node.object = "f_get_quantity";
        SourcePane pane(profile, node, false);
        pane.resize(900, 660);
        pane.show();
        pane.activateWindow();
        auto* editor = pane.editor;
        editor->setFocus();
        QTRY_VERIFY(editor->hasFocus());
        const QString prefix =
            "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA\n"
            "BEGIN\n  IF _id > 0 THEN\n    ";
        const QString suffix =
            "\n    RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id);\n"
            "  ELSE\n    RETURN (SELECT SUM(id) FROM t_activity);\n  END IF;\nEND$$";
        editor->setPlainText(prefix + suffix);
        auto cursor = editor->textCursor();
        cursor.setPosition(prefix.size());
        editor->setTextCursor(cursor);
        QTest::keyClicks(editor, "_i");
        auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
        QVERIFY(popup);
        QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
        QCOMPARE(popup->currentIndex().data().toString(), QString("_id"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QCOMPARE(editor->toPlainText(), prefix + "SET _id = " + suffix);

        const QString branch = prefix + "RETURN 1;\n  ";
        const QString tail = "\nEND$$";
        editor->setPlainText(branch + tail);
        cursor = editor->textCursor();
        cursor.setPosition(branch.size());
        editor->setTextCursor(cursor);
        QTest::keyClicks(editor, "end");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("END IF;"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QCOMPARE(editor->toPlainText(), branch + "END IF;" + tail);

        editor->setPlainText(branch + tail);
        cursor = editor->textCursor();
        cursor.setPosition(branch.size());
        editor->setTextCursor(cursor);
        QTest::keyClicks(editor, "end i");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("END IF;"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QCOMPARE(editor->toPlainText(), branch + "END IF;" + tail);

        const QString nextStatement = branch + "END IF;\n  ";
        editor->setPlainText(nextStatement + tail);
        cursor = editor->textCursor();
        cursor.setPosition(nextStatement.size());
        editor->setTextCursor(cursor);
        QTest::keyClicks(editor, "if");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("IF"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QCOMPARE(editor->toPlainText(),
                 nextStatement + "IF condition THEN\n    \n  END IF;" + tail);
        QCOMPARE(editor->textCursor().selectedText(), QString("condition"));
    }
    void sqlEditorCompletesFuzzyNamesWithOriginalSpelling() {
        using namespace quesail;
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = DatabaseKind::MySQL;
        snapshot->database = snapshot->schema = "owned";
        snapshot->searchPath = {"owned"};
        snapshot->verified = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->tablesComplete = snapshot->columnsComplete = true;
        MetadataObject object;
        object.key = object.name = "order_items";
        object.kind = "table";
        object.database = object.schema = "owned";
        object.columns = {{"user_id", "int"}};
        snapshot->objects.append(object);
        SqlEditor editor;
        editor.resize(900, 440);
        editor.setDiagnosticContext(DatabaseKind::MySQL, "owned", "owned");
        editor.setMetadataSnapshot(snapshot);
        editor.show();
        editor.activateWindow();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto* popup = editor.findChild<QTreeView*>("sqlCompletionPopup");
        QVERIFY(popup);
        editor.setPlainText("SELECT * FROM ");
        editor.moveCursor(QTextCursor::End);
        QTest::keyClicks(&editor, "orderitems");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("order_items"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), QString("SELECT * FROM order_items"));

        editor.setPlainText("SELECT o. FROM order_items o");
        auto cursor = editor.textCursor();
        cursor.setPosition(QString("SELECT o.").size());
        editor.setTextCursor(cursor);
        QTest::keyClicks(&editor, "usrid");
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().data().toString(), QString("user_id"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), QString("SELECT o.user_id FROM order_items o"));
    }
    void sqlServerEditorUsesTheSelectedDatabaseCompatibility() {
        using namespace quesail;
        sql::compiler::ServerVersionOptions options;
        options.sqlServerMajor = 16;
        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::SQLServer, "legacy", "dbo", false, options);
        auto metadata = std::make_shared<MetadataSnapshot>();
        metadata->driver = DatabaseKind::SQLServer;
        metadata->database = "legacy";
        metadata->schema = "dbo";
        metadata->caseSensitive = true;
        metadata->sqlServerCompatibilityLevel = 150;
        metadata->verified = true;
        metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        editor.setMetadataSnapshot(metadata);
        QCOMPARE(editor.serverVersions().sqlServerCompatibilityLevel.value_or(0), 150);
        QVERIFY(editor.serverVersions().sqlServerCaseSensitiveIdentifiers.value_or(false));
        editor.setDiagnosticContext(DatabaseKind::SQLServer, "modern", "dbo", false, options);
        QVERIFY(editor.serverVersions() == options);
        editor.setMetadataSnapshot(metadata);
        QVERIFY(editor.serverVersions() == options);
    }
    void procedureDesignerCompletesVariablesAndCachedRelations() {
        using namespace quesail;
        QTemporaryDir directory;
        const auto path = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "owned-routine-pg";
        profile.name = "Offline routine fixture";
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "owned";
        ProfileStore(path).save({profile});

        MetadataSnapshot snapshot;
        snapshot.database = profile.database;
        snapshot.schema = "public";
        snapshot.driver = profile.driver;
        snapshot.profileId = profile.id;
        snapshot.identity = metadataIdentity(profile);
        snapshot.key = metadataKey(profile, snapshot.database, snapshot.schema);
        snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject object;
        object.name = "owned_relation";
        object.key = object.name;
        object.kind = "table";
        object.database = snapshot.database;
        object.schema = snapshot.schema;
        snapshot.objects.append(object);
        { MetadataStore cache(path); cache.replace(snapshot); }

        const QJsonObject node{{"kind", "procedure"}, {"object", "p"},
                               {"database", "owned"}, {"schema", "public"}};
        const QJsonObject tab{{"kind", "source"}, {"profileId", profile.id},
                             {"database", profile.database}, {"node", node},
                             {"baselineNode", node}, {"exists", false}};
        LocalStore(path).putDocument("workspace-session",
            QJsonDocument(QJsonObject{{"version", 3}, {"queries", QJsonArray{tab}},
                                      {"active", 0}}).toJson());

        MainWindow window(withSqliteFixture(directory.path()));
        auto* service = window.findChild<QueryService*>();
        QSignalSpy metadataReady(service, &QueryService::metadataCompleted);
        window.show();
        window.activateWindow();
        QTRY_VERIFY(!metadataReady.isEmpty());
        auto* pane = window.findChild<SourcePane*>("sourceDesigner");
        QVERIFY(pane);
        auto* editor = pane->editor;
        editor->setFocus();
        QTRY_VERIFY(editor->hasFocus());
        auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
        QVERIFY(popup);
        QSignalSpy ready(editor->findChild<SqlCompletionController*>(), &SqlCompletionController::ready);
        const auto prefix = QString("CREATE PROCEDURE p(p_value INT) LANGUAGE plpgsql AS $$\n"
                                    "DECLARE local_value INT := p_value;\nBEGIN\n  ");
        editor->setPlainText(prefix + "local_value := ");
        editor->moveCursor(QTextCursor::End);
        QTest::keyClicks(editor, "loc");
        QCOMPARE(editor->toPlainText(), prefix + "local_value := loc");
        QCOMPARE(editor->textCursor().position(), editor->toPlainText().size());
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 3000);
        QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
        const auto completion = qvariant_cast<EditorCompletionResult>(ready.back().at(0));
        QStringList candidates;
        for (const auto &item : completion.items) candidates << item.label;
        QVERIFY2(candidates.contains("local_value"), qPrintable(candidates.join(", ") + " · " + completion.status));
        QCOMPARE(popup->currentIndex().data().toString(), QString("local_value"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QVERIFY(editor->toPlainText().endsWith("local_value := local_value"));

        QTRY_VERIFY(std::any_of(metadataReady.begin(), metadataReady.end(), [&](const auto &entry) {
            const auto metadata = qvariant_cast<MetadataResult>(entry.at(1));
            return metadata.snapshot && metadata.snapshot->key == snapshot.key;
        }));
        editor->setPlainText(prefix + "SELECT * FROM ");
        editor->moveCursor(QTextCursor::End);
        QTest::keyClicks(editor, "owned_rel");
        QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
        QCOMPARE(popup->currentIndex().data().toString(), QString("owned_relation"));
        QVERIFY(ready.count() >= 2);
        const auto cte = prefix + "RAISE NOTICE 'editing';\n"
            "WITH staged AS (SELECT 1 AS staged_id) SELECT s. INTO local_value FROM staged s;\nEND; $$;";
        editor->setPlainText(cte);
        auto caret = editor->textCursor();
        caret.setPosition(cte.indexOf("s. INTO") + 2);
        editor->setTextCursor(caret);
        QTest::keyClicks(editor, "sta");
        QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
        QCOMPARE(popup->currentIndex().data().toString(), QString("staged_id"));
        QTest::keyClick(editor, Qt::Key_Tab);
        QVERIFY(editor->toPlainText().contains("s.staged_id INTO"));
        const auto bad = prefix + "missing := p_value;\nEND; $$;";
        editor->setPlainText(bad);
        QTRY_VERIFY(!editor->diagnostics().isEmpty());
        const auto error = editor->diagnostics().front();
        QVERIFY(error.error && !error.metadata);
        QCOMPARE(bad.mid(error.begin, error.end - error.begin), QString("missing"));
        QCOMPARE(service->sessionCount(), 0);
    }
    void sqlPreviewFormatsAndCopiesWithoutLosingNewerSource() {
        using namespace quesail::sql::compiler;
        QTemporaryDir directory;
        const auto path = quesail::localStorePath(directory.path());
        ApplicationSettings settings;
        settings.formatting.keywordCase = KeywordCase::Lower;
        saveApplicationSettings(path, settings);
        QWidget owner;
        setSqlPreviewFormattingPath(owner, path);
        auto *preview = new SqlReadOnlyView(&owner);
        preview->setDialect(Dialect::SQLite);
        auto *panel = preview->withActions();
        auto *format = panel->findChild<QToolButton *>("formatSqlPreview");
        auto *copy = panel->findChild<QToolButton *>("copySqlPreview");
        QVERIFY(format && copy);
        auto *status = panel->findChild<QLabel *>("sqlPreviewStatus");
        QVERIFY(status);
        QVERIFY(!format->icon().isNull() && !copy->icon().isNull());
        QVERIFY(preview->isReadOnly());
        QCOMPARE(preview->fontMetrics().horizontalAdvance('i'),
                 preview->fontMetrics().horizontalAdvance('W'));
        QVERIFY(!format->isEnabled() && !copy->isEnabled());

        const QString original = "SELECT a,b FROM owned_items WHERE a=1";
        preview->setSourceSql(original);
        QVERIFY(format->isEnabled() && copy->isEnabled());
        format->click();
        QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
        const auto formatted = preview->toPlainText();
        QVERIFY(formatted.startsWith("select a, b"));
        QVERIFY(formatted.contains("\nfrom owned_items"));
        QVERIFY(formatted.contains("a = 1"));
        QVERIFY(status->text().isEmpty());
        preview->setSourceSql(original);
        QCOMPARE(preview->toPlainText(), formatted);
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), formatted);

        format->click();
        QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
        QCOMPARE(preview->toPlainText(), formatted);
        QVERIFY(status->text().isEmpty());

        format->click();
        const QString replacement = "SELECT 421";
        preview->setSourceSql(replacement);
        QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
        QCOMPARE(preview->toPlainText(), replacement);

        preview->setDialect(Dialect::MySQL);
        preview->setSourceSql("ALTER TABLE t CHANGE COLUMN a label varchar(\n256\n) NULL, "
                              "MODIFY COLUMN amount decimal(18,4) NOT NULL;");
        format->click();
        QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
        QVERIFY(preview->toPlainText().contains("varchar(256) null,\n"));
        QVERIFY(preview->toPlainText().contains("decimal(18, 4)"));

        QueryPane definition({}, quesail::WorkspaceTabKind::Definition);
        definition.setConnectionCapabilities(quesail::DatabaseKind::SQLite, true);
        quesail::QueryOutcome outcome;
        outcome.result.columns = {"sql"};
        outcome.result.rows = {{original}};
        outcome.results = {outcome.result};
        definition.applyOutcome(outcome, {}, nullptr);
        auto *definitionPage = definition.resultTabs->currentWidget();
        QVERIFY(definitionPage->findChild<SqlReadOnlyView *>("returnedDefinitionSql"));
        QVERIFY(definitionPage->findChild<QToolButton *>("formatSqlPreview")->isEnabled());
        QVERIFY(definitionPage->findChild<QToolButton *>("copySqlPreview")->isEnabled());
    }
    void formatterSelectionUndoAndStaleResult() {
        QTemporaryDir dir;SqlEditor editor;
        const QString original="-- preserve prefix\nselect a,b from t where a=1 and b=2;\n-- preserve suffix";
        editor.setPlainText(original);auto cursor=editor.textCursor();const auto start=original.indexOf("select");const auto finish=original.indexOf(";",start)+1;cursor.setPosition(start);cursor.setPosition(finish,QTextCursor::KeepAnchor);editor.setTextCursor(cursor);
        QString message;formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);
        QVERIFY(message.isEmpty());
        QVERIFY(editor.toPlainText().startsWith("-- preserve prefix\nSELECT"));QVERIFY(editor.toPlainText().endsWith("\n-- preserve suffix"));QVERIFY(editor.toPlainText().contains("\nFROM t"));editor.undo();QCOMPARE(editor.toPlainText(),original);
        cursor=editor.textCursor();cursor.clearSelection();editor.setTextCursor(cursor);
        formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
        editor.insertPlainText("changed");const auto changed=editor.toPlainText();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);QCOMPARE(editor.toPlainText(),changed);QVERIFY(message.contains("忽略"));
        editor.setPlainText("SELECT 1;");
        formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);
        QCOMPARE(editor.toPlainText(), QString("SELECT 1;"));
        QVERIFY(message.isEmpty());
    }
    void unifiedSettingsCategoriesTabsAndAtomicSave() {
        QTemporaryDir dir;const auto path=dir.filePath("settings.json");QFile legacy(dir.filePath("sql-format.yaml"));QVERIFY(legacy.open(QIODevice::WriteOnly));legacy.write("IndentWidth: 3\n");legacy.close();QCOMPARE(loadApplicationSettings(path).formatting.indentWidth,3u);
        bool saw=false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* categories = dialog->findChild<QListWidget*>("settingsCategories");
            auto* pages = dialog->findChild<QStackedWidget*>("settingsPages");
            auto* tabs = dialog->findChild<QTabWidget*>("formatCategoryTabs");
            auto* spin = dialog->findChild<QSpinBox*>("formatIndentWidth");
            auto* search = dialog->findChild<QLineEdit*>("settingsSearch");
            auto* searchResults = dialog->findChild<QListWidget*>("settingsSearchResults");
            auto* split = dialog->findChild<QSplitter*>("preferencePreviewSplit");
            if (categories && pages && tabs && spin && search && searchResults && split) {
                saw = true;
                const auto check = [&](bool passed, const char* detail) {
                    if (!passed) qWarning("Settings check failed: %s", detail);
                    saw &= passed;
                };
                check(dialog->windowTitle() == "首选项" && categories->count() == 12 && pages->count() == 12 &&
                      categories->item(9)->text() == "对象导航" &&
                      categories->item(aiSettingsCategory)->text() == "AI" &&
                      tabs->count() == 4 && categories->currentRow() == 3 &&
                      !categories->item(3)->icon().pixmap(16, 16).isNull(), "initial format page and category icons");
                dialog->resize(1120, 700);
                QCoreApplication::processEvents();
                check(split->orientation() == Qt::Horizontal, "wide preview alignment");
                const auto screenshot = qEnvironmentVariable("QUESAIL_SETTINGS_SCREENSHOT");
                if (!screenshot.isEmpty()) {
                    QTest::qWait(350);
                    check(dialog->grab().save(screenshot), "save preview screenshot");
                }
                dialog->resize(800, 650);
                QCoreApplication::processEvents();
                check(split->orientation() == Qt::Vertical, "narrow preview alignment");
                search->setFocus();
                search->setText("函数 / 过程参数");
                check(searchResults->isVisible() && searchResults->count() == 1, "find format parameter setting");
                QTest::keyClick(search, Qt::Key_Return);
                check(pages->currentIndex() == 3 && tabs->currentIndex() == 3, "jump to format subcategory");
                QCoreApplication::processEvents();
                search->setFocus();
                search->setText("自动补全的最短前缀");
                check(searchResults->count() == 1, "find editor field from formatting");
                check(searchResults->currentItem() &&
                      searchResults->currentItem()->text().startsWith("自动补全的最短前缀"),
                      "select the matching editor field");
                QTest::keyClick(search, Qt::Key_Return);
                check(pages->currentIndex() == 1 && search->text().isEmpty(), "jump from formatting to editor field");
                dialog->findChild<QSpinBox*>("settingsEditorFontSize")->setValue(16);
                dialog->findChild<QSpinBox*>("settingsEditorIndentWidth")->setValue(2);
                auto* wrap = dialog->findChild<QCheckBox*>("settingsEditorWordWrap");
                QTest::mouseClick(wrap, Qt::LeftButton);
                check(wrap->isChecked(), "toggle changes the setting");
                spin->setValue(4);
                dialog->findChild<QCheckBox*>("settingsEditorCompletion")->setChecked(false);
                dialog->findChild<QSpinBox*>("settingsCompletionMinPrefix")->setValue(3);
                auto *queryStatements = dialog->findChild<QSpinBox*>("settingsQueryStatementLimit");
                auto *fileStatements = dialog->findChild<QSpinBox*>("settingsSqlFileStatementLimit");
                check(queryStatements->value() == 200, "default query batch limit");
                check(fileStatements->value() == 100000, "default SQL file statement limit");
                queryStatements->setValue(240);
                fileStatements->setValue(4096);
                dialog->findChild<QSpinBox*>("settingsOptimizerAssumedRows")->setValue(33333);
                dialog->findChild<QSpinBox*>("settingsOptimizerTimeMs")->setValue(1500);
                dialog->findChild<QCheckBox*>("settingsOptimizerHep")->setChecked(false);
                search->setText("保活间隔");
                check(searchResults->count() == 1, "find SSH keepalive setting");
                QTest::keyClick(search, Qt::Key_Return);
                check(categories->currentItem()->text() == "SSH" && pages->currentIndex() == 7,
                      "jump to SSH preferences");
                dialog->findChild<QSpinBox*>("settingsSshKeepAlive")->setValue(55);
                auto *cursor = dialog->findChild<QComboBox*>("settingsSshCursorStyle");
                cursor->setCurrentIndex(cursor->findData(int(SshCursorStyle::Bar)));
                dialog->findChild<QCheckBox*>("settingsSshCursorBlink")->setChecked(false);
                search->setText("输出字号");
                check(searchResults->count() == 1, "find console output font");
                QTest::keyClick(search, Qt::Key_Return);
                check(categories->currentItem()->text() == "数据库命令行" && pages->currentIndex() == 8,
                      "jump to database console preferences");
                dialog->findChild<QSpinBox*>("settingsConsoleInputFontSize")->setValue(15);
                dialog->findChild<QSpinBox*>("settingsConsoleOutputFontSize")->setValue(18);
                dialog->findChild<QSpinBox*>("settingsConsoleInputLines")->setValue(410);
                dialog->findChild<QSpinBox*>("settingsConsoleResultRows")->setValue(750);
                dialog->findChild<QSpinBox*>("settingsConsoleRetainedLines")->setValue(850);
            }
            dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
        });
        QVERIFY(editApplicationSettings(nullptr,path,quesail::sql::compiler::Dialect::PostgreSQL,"select a,b from t;",3));QVERIFY(saw);auto saved=loadApplicationSettings(path);QCOMPARE(saved.formatting.indentWidth,4u);QCOMPARE(saved.editorFontSize,16);QCOMPARE(saved.editorIndentWidth,2);QVERIFY(saved.editorWordWrap);QVERIFY(!saved.editorCompletion);QCOMPARE(saved.completionMinPrefix,3);QCOMPARE(saved.optimizerAssumedRows,33333);QVERIFY(!saved.optimizerHep);QVERIFY(!optimizationOptions(saved).heuristic.enabled);QCOMPARE(optimizationOptions(saved).maxTimeMs,std::size_t(1500));
        QCOMPARE(saved.queryStatementLimit, 240);
        QCOMPARE(saved.sqlFileStatementLimit, 4096);
        QCOMPARE(saved.sshDefaults.keepAliveSeconds,55);
        QCOMPARE(saved.sshCursorStyle,SshCursorStyle::Bar);
        QVERIFY(!saved.sshCursorBlink);
        QCOMPARE(saved.databaseConsole.inputFontSize, 15);
        QCOMPARE(saved.databaseConsole.outputFontSize, 18);
        QCOMPARE(saved.databaseConsole.inputLines, 410);
        QCOMPARE(saved.databaseConsole.resultRows, 750);
        QCOMPARE(saved.databaseConsole.retainedLines, 850);
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
        QTimer::singleShot(0,[&]{auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;dialog->findChild<QSpinBox*>("formatIndentWidth")->setValue(7);dialog->reject();});
        QVERIFY(!editApplicationSettings(nullptr,path,quesail::sql::compiler::Dialect::PostgreSQL,"select 1;"));QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);file.close();
        MainWindow window(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->editor->font().pointSize(),16);QCOMPARE(pane->editor->lineWrapMode(),QPlainTextEdit::WidgetWidth);pane->editor->setPlainText("select 1");pane->editor->indentLines();QVERIFY(pane->editor->toPlainText().startsWith("  select"));
        QVERIFY(window.findChild<QAction*>("applicationSettingsAction"));QVERIFY(!window.findChild<QAction*>("sqlFormatSettingsAction"));
    }
    void sqlFontSettingUpdatesOpenAndNewSqlViews() {
        QTemporaryDir dir;
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        auto *settings = window.findChild<QAction *>("applicationSettingsAction");
        QVERIFY(pane);
        QVERIFY(settings);
        const auto oldFont = pane->editor->font();
        const auto oldText = pane->editor->toPlainText();
        QString chosen;
        bool previewMatches = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *families = dialog->findChild<QComboBox *>("settingsEditorFontFamily");
            auto *preview = dialog->findChild<SqlReadOnlyView *>("settingsSqlAppearancePreview");
            if (!families || !preview) {
                dialog->reject();
                return;
            }
            for (int i = 1; i < families->count(); ++i)
                if (families->itemData(i).toString().compare(oldFont.family(), Qt::CaseInsensitive)) {
                    families->setCurrentIndex(i);
                    chosen = families->currentData().toString();
                    break;
                }
            dialog->findChild<QSpinBox *>("settingsEditorFontSize")->setValue(19);
            previewMatches = preview->font().pointSize() == 19 &&
                preview->font().family().compare(chosen, Qt::CaseInsensitive) == 0 &&
                pane->editor->font() == oldFont;
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        settings->trigger();
        QVERIFY(!chosen.isEmpty());
        QVERIFY(previewMatches);
        QCOMPARE(loadApplicationSettings(quesail::localStorePath(dir.path())).editorFontFamily, chosen);
        QCOMPARE(pane->editor->font().pointSize(), 19);
        QCOMPARE(pane->editor->font().family().compare(chosen, Qt::CaseInsensitive), 0);
        QCOMPARE(pane->editor->toPlainText(), oldText);
        QCOMPARE(pane->generatedSql->document()->defaultFont().pointSize(), 19);
        QCOMPARE(pane->messages->font().family(), pane->editor->font().family());

        QDialog lateDialog(&window);
        auto *latePreview = new SqlReadOnlyView(&lateDialog);
        QCOMPARE(latePreview->font().pointSize(), 19);
        latePreview->setSourceSql("SELECT 42;");
        pane->messages->appendSql("SQL trace", "SELECT 42;");
        pane->messages->appendPlainText("SELECT here is ordinary status text");
        const auto trace = pane->messages->document()->lastBlock().previous();
        QVERIFY(!trace.layout()->formats().isEmpty());
        QTRY_VERIFY(!latePreview->document()->firstBlock().layout()->formats().isEmpty());
        QCOMPARE(trace.layout()->formats().front().format.foreground().color(),
            latePreview->document()->firstBlock().layout()->formats().front().format.foreground().color());
        QVERIFY(pane->messages->document()->lastBlock().layout()->formats().isEmpty());
    }

    void pgCronTasksOpenFromTheEventsDesigner() {
        using namespace quesail;
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_PG_CRON_PORT", &configured);
        if (!configured || port <= 0 || port > 65535)
            QSKIP("Set QUESAIL_TEST_PG_CRON_PORT to a disposable localhost pg_cron instance");
        ConnectionProfile profile;
        profile.id = "owned-pg-cron-ui";
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "postgres";
        profile.database = "postgres";
        profile.tls = false;
        profile.advanced.connectTimeout = 3;
        auto database = connectDatabase(profile);
        const auto extension = database->execute("CREATE EXTENSION IF NOT EXISTS pg_cron", {}, cancellation());
        QVERIFY2(extension.error.isEmpty(), qPrintable(extension.error));
        QTemporaryDir directory;
        profile.name = "Owned pg_cron";
        profile.credentialSource = CredentialSource::Passwordless;
        ProfileStore(localStorePath(directory.path())).save({profile});
        const auto name = "quesail_ui_" + QUuid::createUuid().toString(QUuid::Id128).left(8);
        const QString sql = "SELECT 'owned fixture';";
        {
            MainWindow window(withSqliteFixture(directory.path()));
            window.resize(1300, 720);
            window.show();
            auto *workbench = window.findChild<QTabWidget *>("queryTabs");
            auto *entry = window.findChild<QToolButton *>("browse_events");
            auto *connections = window.findChild<QTreeWidget *>("connectionTree");
            QVERIFY(workbench && entry && connections);
            QTreeWidgetItem *target = nullptr;
            for (int i = 0; i < connections->topLevelItemCount(); ++i) {
                auto *item = connections->topLevelItem(i);
                if (item->data(0, Qt::UserRole).toString() == profile.id) target = item;
            }
            QVERIFY(target);
            connections->setCurrentItem(target);
            const auto initialCount = workbench->count();
            QTRY_VERIFY(entry->isEnabled());
            entry->click();
            QTRY_VERIFY(dynamic_cast<ScheduledJobsPane *>(workbench->currentWidget()));
            auto *list = static_cast<ScheduledJobsPane *>(workbench->currentWidget());
            auto *create = list->findChild<QToolButton *>("newScheduledJob");
            QVERIFY(create);
            QTRY_VERIFY(create->isEnabled());
            create->click();
            auto *draft = dynamic_cast<ScheduledJobEditor *>(workbench->currentWidget());
            QVERIFY(draft);
            QCOMPARE(workbench->count(), initialCount + 2);
            QVERIFY(!QApplication::activeModalWidget());
            auto *body = draft->findChild<SqlEditor *>("scheduledJobBody");
            auto *save = draft->findChild<QPushButton *>("saveScheduledJob");
            QVERIFY(body && save);
            QVERIFY(!save->isEnabled());
            QVERIFY(!draft->hasDraftChanges());
            draft->findChild<QLineEdit *>("scheduledJobName")->setText(name);
            body->setPlainText(sql);
            workbench->setCurrentWidget(list);
            workbench->setCurrentWidget(draft);
            QVERIFY(draft->hasDraftChanges());
            QCOMPARE(body->toPlainText(), sql);
            QVERIFY(window.close());
        }
        {
            MainWindow window(withSqliteFixture(directory.path()));
            window.show();
            auto *workbench = window.findChild<QTabWidget *>("queryTabs");
            auto *draft = dynamic_cast<ScheduledJobEditor *>(window.findChild<QWidget *>("scheduledJobPane"));
            auto *list = dynamic_cast<ScheduledJobsPane *>(window.findChild<QWidget *>("scheduledJobsPane"));
            QVERIFY(workbench && draft && list);
            const auto originalCount = workbench->count();
            QCOMPARE(workbench->currentWidget(), draft);
            QCOMPARE(draft->findChild<SqlEditor *>("scheduledJobBody")->toPlainText(), sql);
            auto *editor = draft->findChild<QTabWidget *>("scheduledJobEditor");
            auto *preview = draft->findChild<SqlReadOnlyView *>("scheduledJobSqlPreview");
            auto *save = draft->findChild<QPushButton *>("saveScheduledJob");
            QVERIFY(editor && preview && save);
            editor->setCurrentWidget(preview->parentWidget());
            auto *lineNumbers = preview->findChild<QWidget *>("sqlLineNumbers");
            QVERIFY(lineNumbers && lineNumbers->isVisible());
            QVERIFY(preview->toPlainText().contains("cron.schedule_in_database"));
            QVERIFY(save->isEnabled());
            save->click();
            QTRY_COMPARE(workbench->count(), originalCount - 1);
            workbench->setCurrentWidget(list);
            list->findChild<QToolButton *>("refreshScheduledJobs")->click();
            auto *table = list->findChild<QTableView *>("scheduledJobsTable");
            QVERIFY(table);
            const auto hasJob = [&] {
                for (int row = 0; row < table->model()->rowCount(); ++row)
                    if (table->model()->index(row, 0).data().toString() == name)
                        return true;
                return false;
            };
            QTRY_VERIFY_WITH_TIMEOUT(hasJob(), 10000);
        }
        const auto cleanup = database->execute("SELECT cron.unschedule('" + name + "')", {}, cancellation());
        QVERIFY2(cleanup.error.isEmpty(), qPrintable(cleanup.error));
    }

    void restoredMysqlEventListShowsCommandIconsWithoutConnecting() {
        using namespace quesail;
        QTemporaryDir directory;
        const auto path = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "owned-event-toolbar";
        profile.name = "Owned event toolbar";
        profile.driver = DatabaseKind::MySQL;
        profile.host = "127.0.0.1";
        profile.port = 9;
        profile.database = "owned";
        ProfileStore(path).save({profile});
        const QJsonObject tab{{"kind", "mysqlEventList"}, {"profileId", profile.id}, {"database", profile.database}};
        LocalStore(path).putDocument("workspace-session",
            QJsonDocument(QJsonObject{{"queries", QJsonArray{tab}}, {"active", 0}}).toJson());

        MainWindow window(withSqliteFixture(directory.path()));
        const auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(pane && pane->property("mysqlEventList").toBool());
        QCOMPARE(pane->run->icon().cacheKey(),
                 quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Refresh, false, Qt::white).cacheKey());
        for (const auto* name : {"newServerEvent", "viewServerEventDefinition", "editServerEvent",
                                  "eventENABLE", "eventDISABLE", "eventDROP"}) {
            const auto* button = pane->findChild<QToolButton*>(name);
            QVERIFY2(button && !button->icon().isNull(), name);
        }
        QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
    }
    void mysqlEventFormValidatesAndPreviewsSql() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "owned_schema";
        MysqlEventDefinition original;
        original.database = profile.database;
        original.timeZone = "+00:00";
        QueryService service;
        QTabWidget workbench;
        auto *eventPane = new MysqlEventPane(profile, original, service);
        workbench.addTab(eventPane, "新建事件");
        workbench.resize(800, 600);
        workbench.show();
        auto &dialog = *eventPane;
        QCOMPARE(workbench.currentWidget(), eventPane);
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(!eventPane->hasDraftChanges());
        auto *tabs = dialog.findChild<QTabWidget *>("mysqlEventTabs");
        auto *preview = dialog.findChild<SqlReadOnlyView *>("mysqlEventSqlPreview");
        auto *save = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        QVERIFY(tabs && preview && save);
        QStringList names;
        for (int i = 0; i < tabs->count(); ++i)
            names << tabs->tabText(i);
        QCOMPARE(names, QStringList({"定义", "计划", "注释", "SQL 预览"}));
        QVERIFY(!save->isEnabled());
        dialog.findChild<QLineEdit *>("mysqlEventName")->setText("event_with_`_quote");
        dialog.findChild<SqlEditor *>("mysqlEventBody")->setPlainText("BEGIN\n  SET @owned = 1;\nEND;");
        QVERIFY(save->isEnabled());
        QVERIFY(preview->toPlainText().contains("CREATE EVENT `owned_schema`.`event_with_``_quote`"));
        QVERIFY(preview->toPlainText().contains("EVERY 1 DAY"));
        QVERIFY(preview->toPlainText().contains("\nDISABLE\n"));
        tabs->setCurrentIndex(1);
        auto *schedule = dialog.findChild<QComboBox *>("mysqlEventSchedule");
        schedule->setCurrentIndex(schedule->findData(int(MysqlEventSchedule::Once)));
        auto *executeAt = dialog.findChild<QLineEdit *>("mysqlEventExecuteAt");
        QVERIFY(executeAt->isVisible());
        QVERIFY(!dialog.findChild<QLineEdit *>("mysqlEventInterval")->isVisible());
        executeAt->setText("2032-02-30 09:00:00");
        QVERIFY(!save->isEnabled());
        executeAt->setText("2032-02-29 09:00:00");
        QVERIFY(save->isEnabled());
        dialog.findChild<QLineEdit *>("mysqlEventComment")->setText("owner's note");
        tabs->setCurrentIndex(3);
        QVERIFY(preview->findChild<QWidget *>("sqlLineNumbers")->isVisible());
        QVERIFY(preview->toPlainText().contains("ON SCHEDULE AT '2032-02-29 09:00:00'"));
        QVERIFY(preview->toPlainText().contains("COMMENT 'owner''s note'"));
        dialog.findChild<QToolButton *>("copyMysqlEventSql")->click();
        QCOMPARE(QApplication::clipboard()->text(), preview->toPlainText());
    }

    void queryEditorPaintsContinuousMultilineSelection() {
        SqlEditor editor;
        const QString sql = QStringLiteral("            DO $sample$\n            DECLARE\n            n integer;\n            sequence_name text;\n            -- 注释\n");
        editor.setPlainText(sql);
        editor.resize(510, 260);
        editor.show();
        QApplication::setActiveWindow(&editor);
        editor.setFocus();
        const QColor selected("#dceafa");
        auto colors = editor.palette();
        colors.setColor(QPalette::Highlight, selected);
        colors.setColor(QPalette::HighlightedText, QColor("#18324b"));
        editor.setPalette(colors);
        editor.selectAll();
        QCoreApplication::processEvents();
        const auto image = editor.viewport()->grab().toImage();
        const auto scale = image.devicePixelRatio();
        const auto first = editor.cursorRect(QTextCursor(editor.document()->firstBlock()));
        QTextCursor whitespace(editor.document()->firstBlock());
        whitespace.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 6);
        const auto x = qRound(editor.cursorRect(whitespace).left() * scale);
        const auto top = first.top();
        const auto end = editor.cursorRect(QTextCursor(editor.document()->findBlockByNumber(4))).top();
        QVERIFY(end > top);
        if (const auto path = qEnvironmentVariable("QUESAIL_SQL_UI_CAPTURE"); !path.isEmpty())
            QVERIFY(editor.grab().save(QDir(path).filePath("multiline-selection.png")));
        for (int y = qCeil((top + 1) * scale); y < qFloor(end * scale); ++y) {
            const auto color = image.pixelColor(x, y);
            QVERIFY2(color == selected, qPrintable(QString("Unexpected selection color %1 at y=%2 (top=%3)")
                .arg(color.name()).arg(y).arg(top)));
        }
        editor.copy();
        QCOMPARE(QApplication::clipboard()->text(), sql);
    }

    void queryFailureDetailsStayInMessagesWithRedMarkers() {
        QTemporaryDir directory;
        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane);
        const QString serverError = QStringLiteral("ERROR:  syntax error at or near \"PACKAGE\"\n"
            "LINE 1: CREATE PACKAGE sample AS\n"
            "        ^\n"
            "CONTEXT:  PL/pgSQL function inline_code_block line 118 at EXECUTE");
        quesail::QueryOutcome failure;
        failure.result.error = QStringLiteral("第 1 条语句失败：\n") + serverError;
        pane->applyOutcome(failure, QueryPane::resultSummary(failure.result), nullptr);
        QVERIFY(pane->summary->text().isEmpty());
        QCOMPARE(pane->resultTabs->currentWidget(), static_cast<QWidget *>(pane->messages));
        QVERIFY(pane->messages->toPlainText().contains(serverError));
        const auto colorAt = [pane](const QString &marker) {
            auto cursor = pane->messages->document()->find(marker);
            if (cursor.isNull()) return QColor{};
            const auto block = cursor.block();
            const int offset = cursor.selectionStart() - block.position();
            for (const auto &format : block.layout()->formats())
                if (format.start <= offset && offset < format.start + format.length)
                    return format.format.foreground().color();
            return QColor{};
        };
        const QColor red("#bd303d");
        QCOMPARE(colorAt("执行失败："), red);
        QCOMPARE(colorAt("ERROR:"), red);
        QVERIFY(colorAt("syntax error") != red);
        QVERIFY(colorAt("CONTEXT:") != red);
        if (const auto path = qEnvironmentVariable("QUESAIL_SQL_UI_CAPTURE"); !path.isEmpty())
            QVERIFY(pane->resultArea->grab().save(QDir(path).filePath("query-failure.png")));

        quesail::QueryOutcome success;
        success.result.affectedRows = 3;
        pane->applyOutcome(success, QueryPane::resultSummary(success.result), nullptr);
        QVERIFY(pane->summary->text().contains("影响 3 行"));
        QVERIFY(colorAt("执行成功") != red);
    }

    void queryEditorFoldsSqlWithoutChangingTheDocument() {
        SqlEditor editor;
        const QString sql = "SELECT *\nFROM (\n  SELECT\n    42 AS answer\n) AS item;\nSELECT 7;";
        editor.setPlainText(sql);
        editor.resize(600, 280);
        editor.show();
        auto *gutter = editor.findChild<QWidget *>("sqlLineNumbers");
        QVERIFY(gutter && gutter->isVisible());
        auto *document = editor.document();
        document->setModified(false);
        const auto revision = document->revision();
        QSignalSpy changed(&editor, &QPlainTextEdit::textChanged);
        const auto clickFold = [&](int line) {
            const QTextCursor cursor(document->findBlockByNumber(line));
            const auto y = editor.cursorRect(cursor).center().y();
            QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier, {gutter->width() - 7, y});
        };
        const auto visible = [document](int line) { return document->findBlockByNumber(line).isVisible(); };
        const auto collapse = [&](int header, int body) {
            if (visible(body))
                clickFold(header);
            return !visible(body);
        };
        QTRY_VERIFY(collapse(1, 3));
        QVERIFY(!visible(2));
        QTRY_VERIFY(collapse(0, 1));
        QVERIFY(visible(5));
        QCOMPARE(document->findBlockByNumber(5).blockNumber(), 5);
        clickFold(0);
        QVERIFY(visible(1));
        QVERIFY(!visible(3));
        editor.setTextCursor(QTextCursor(document->findBlockByNumber(3)));
        QVERIFY(visible(3));
        QCOMPARE(editor.textCursor().blockNumber(), 3);
        QCOMPARE(editor.selectedSqlOrAll(), sql);
        QVERIFY(!document->isModified());
        QCOMPARE(document->revision(), revision);
        QCOMPARE(changed.size(), 0);
        QVERIFY(!document->isUndoAvailable());

        const auto start = document->findBlockByNumber(2).position();
        const auto end = document->findBlockByNumber(4).position();
        QTextCursor selection(document);
        selection.setPosition(start);
        selection.setPosition(end, QTextCursor::KeepAnchor);
        editor.setTextCursor(selection);
        QTRY_VERIFY(collapse(0, 3));
        QCOMPARE(editor.textCursor().selectionStart(), start);
        QCOMPARE(editor.textCursor().selectionEnd(), end);
        QCOMPARE(editor.selectedSqlOrAll(), sql.mid(start, end - start));
        QTextCursor tail(document->lastBlock());
        tail.movePosition(QTextCursor::EndOfBlock);
        tail.insertText(" -- independent edit");
        QTest::qWait(250);
        QVERIFY(!visible(3));
        editor.setPlainText("SELECT 21;\nSELECT 22;");
        QVERIFY(visible(1));
    }

    void sqlPreviewsShowLineNumbersAndFoldWithoutLosingSql() {
        SqlReadOnlyView preview;
        const QString sql = "/* 注释\n   detail\n*/\nSELECT\n  42;\nSELECT 9;";
        preview.setSourceSql(sql);
        preview.resize(600, 240);
        preview.show();
        QVERIFY(preview.isReadOnly());
        auto *gutter = preview.findChild<QWidget *>("sqlLineNumbers");
        QVERIFY(gutter && gutter->isVisible());
        QVERIFY(gutter->geometry().right() < preview.viewport()->geometry().left());
        const auto commentBody = preview.document()->findBlockByNumber(1);
        const auto last = preview.document()->lastBlock();
        const auto unfoldedY = preview.cursorRect(QTextCursor(last)).top();
        const auto toggleComment = [&] {
            QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier,
                              {gutter->width() - 7, preview.cursorRect(QTextCursor(preview.document()->firstBlock())).center().y()});
        };
        const auto collapseComment = [&] {
            if (commentBody.isVisible())
                toggleComment();
            return !commentBody.isVisible();
        };
        QTRY_VERIFY(collapseComment());
        QVERIFY(last.isVisible());
        QCOMPARE(last.blockNumber(), 5);
        QTRY_VERIFY(preview.cursorRect(QTextCursor(last)).top() < unfoldedY);
        preview.copySql();
        QCOMPARE(QApplication::clipboard()->text(), sql);
        toggleComment();
        QVERIFY(commentBody.isVisible());
        QTRY_COMPARE(preview.cursorRect(QTextCursor(last)).top(), unfoldedY);

        const auto menuAction = [&](const QString &label) {
            bool triggered = false;
            QTimer choose;
            connect(&choose, &QTimer::timeout, &preview, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                for (auto *action : menu->actions()) {
                    if (action->text() == label && action->isEnabled()) {
                        action->trigger();
                        triggered = true;
                        break;
                    }
                }
                menu->close();
            });
            choose.start(10);
            const QPoint position(10, 10);
            QContextMenuEvent event(QContextMenuEvent::Keyboard, position, preview.viewport()->mapToGlobal(position));
            QCoreApplication::sendEvent(preview.viewport(), &event);
            return triggered;
        };
        QVERIFY(menuAction("折叠全部代码块"));
        QVERIFY(!commentBody.isVisible());
        QVERIFY(!preview.document()->findBlockByNumber(4).isVisible());
        QVERIFY(menuAction("展开全部代码块"));
        QVERIFY(commentBody.isVisible());
        QVERIFY(preview.document()->findBlockByNumber(4).isVisible());
    }

    void objectNavigationPreferencesUpdateLoadedTree() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto storePath = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "navigation-fixture";
        profile.name = "Fixture";
        profile.groupId = "navigation-group";
        profile.database = quesail::test::sqliteFixture(directory.path());
        ProfileStore(storePath).saveWorkspace({{profile}, {{profile.groupId, "Owned connections"}}});

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>();
        QVERIFY(navigation);
        auto *root = navigation->connectionItem(profile.id);
        QVERIFY(root && root->parent());
        const auto suffix = [](QTreeWidgetItem *item) {
            return item->data(0, Qt::AccessibleDescriptionRole).toString().trimmed();
        };
        QCOMPARE(suffix(root->parent()), QString("1"));
        QVERIFY(loadApplicationSettings(storePath).objectNavigation.showCounts);
        QVERIFY(!loadApplicationSettings(storePath).objectNavigation.showComments);
        QVERIFY(loadApplicationSettings(storePath).objectNavigation.prefetchCounts);
        ObjectNavigationSettings manualCounts;
        manualCounts.prefetchCounts = false;
        navigation->setObjectNavigationSettings(manualCounts);

        root->parent()->setExpanded(true);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        QVERIFY(suffix(root).isEmpty());
        auto *database = root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount() > 0);
        const auto find = [&](const QString &kind) {
            return navigation->findCatalogItem(profile.id, [&](const CatalogNode &n) { return n.kind == kind; });
        };
        auto *tables = find("tables");
        QVERIFY(tables);
        QVERIFY(suffix(tables).isEmpty());
        tables->setExpanded(true);
        QTRY_COMPARE(suffix(tables), QString("2"));
        {
            auto db = connectDatabase(profile);
            const auto result = db->execute("CREATE TABLE owned_navigation_count(id INTEGER)", {}, cancellation());
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        navigation->expandCatalog(tables, true);
        QTRY_COMPARE(suffix(tables), QString("3"));
        auto *table = find("table");
        QVERIFY(table);
        table->setExpanded(true);
        QTRY_VERIFY(find("columns"));
        auto *columns = find("columns");
        auto *functions = find("functions");
        QVERIFY(columns && functions && !columns->isHidden());
        functions->setExpanded(true);
        QTRY_VERIFY(functions->childCount() > 0);
        auto *builtin = navigation->findCatalogItem(profile.id, [](const CatalogNode &n) {
            return n.kind == "builtin" && n.tableProperties.value("builtin").toBool();
        });
        QVERIFY(builtin && !builtin->isHidden());

        auto *preferences = window.findChild<QAction *>("applicationSettingsAction");
        QVERIFY(preferences);
        bool categoryVisible = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            if (!dialog) return;
            auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
            auto *system = dialog->findChild<QAbstractButton *>("settingsNavigationShowSystemObjects");
            auto *fields = dialog->findChild<QAbstractButton *>("settingsNavigationShowColumns");
            auto *counts = dialog->findChild<QAbstractButton *>("settingsNavigationShowCounts");
            auto *prefetch = dialog->findChild<QAbstractButton *>("settingsNavigationPrefetchCounts");
            auto *comments = dialog->findChild<QAbstractButton *>("settingsNavigationShowComments");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!categories || !system || !fields || !counts || !prefetch || !comments || !buttons) {
                dialog->reject();
                return;
            }
            const auto items = categories->findItems("对象导航", Qt::MatchExactly);
            if (items.isEmpty()) {
                dialog->reject();
                return;
            }
            categories->setCurrentItem(items.first());
            categoryVisible = system->isVisible() && fields->isVisible() &&
                              counts->isVisible() && prefetch->isVisible() && comments->isVisible();
            prefetch->setChecked(false);
            system->setChecked(false);
            fields->setChecked(false);
            counts->setChecked(false);
            comments->setChecked(true);
            buttons->button(QDialogButtonBox::Save)->click();
        });
        preferences->trigger();
        QVERIFY(categoryVisible);
        QVERIFY(suffix(root->parent()).isEmpty());
        QVERIFY(suffix(tables).isEmpty());
        QVERIFY(columns->isHidden());
        QVERIFY(builtin->isHidden());
        const auto saved = loadApplicationSettings(storePath).objectNavigation;
        QVERIFY(!saved.showCounts && !saved.showColumns && !saved.showSystemObjects && saved.showComments);
        QVERIFY(!saved.prefetchCounts);

        navigation->setObjectNavigationSettings({});
        QVERIFY(!columns->isHidden() && !builtin->isHidden());
        QCOMPARE(suffix(tables), QString("3"));

        auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
        QVERIFY(tree);
        const auto tableName = table->text(0);
        QVERIFY(suffix(table).isEmpty());
        columns->setExpanded(true);
        QTRY_VERIFY(!suffix(columns).isEmpty());
        auto node = table->data(0, Qt::UserRole + 2).value<CatalogNode>();
        node.comment = "Catalog annotation";
        table->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        ObjectNavigationSettings display;
        display.showComments = true;
        navigation->setObjectNavigationSettings(display);
        QCOMPARE(table->text(0), tableName);
        QCOMPARE(suffix(table), QString("Catalog annotation"));

        auto font = table->font(0);
        font.setPixelSize(16);
        font.setBold(true);
        table->setFont(0, font);
        columns->setFont(0, font);
        QStyleOptionViewItem option;
        option.initFrom(tree);
        option.widget = tree;
        option.rect = QRect(0, 0, 450, 28);
        option.decorationSize = QSize(16, 16);
        QImage row(option.rect.size(), QImage::Format_RGB32);
        const auto containsColor = [&](const QColor &color) {
            for (int y = 0; y < row.height(); ++y)
                for (int x = 0; x < row.width(); ++x) {
                    const auto pixel = row.pixelColor(x, y);
                    if (qAbs(pixel.red() - color.red()) <= 4 &&
                        qAbs(pixel.green() - color.green()) <= 4 &&
                        qAbs(pixel.blue() - color.blue()) <= 4)
                        return true;
                }
            return false;
        };
        const auto paintRow = [&](QTreeWidgetItem *item) {
            row.fill(Qt::white);
            QPainter painter(&row);
            tree->itemDelegate()->paint(&painter, option, navigation->indexFor(item));
        };
        for (const bool selected : {false, true}) {
            option.state = QStyle::State_Enabled;
            option.state.setFlag(QStyle::State_Selected, selected);
            paintRow(table);
            QVERIFY(containsColor(QColor("#65717e")));
            paintRow(columns);
            QVERIFY(containsColor(QColor("#296b98")));
        }
    }

    void navigationPrefetchesCountsWhileChildFoldersRemainCollapsed() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>();
        auto *service = window.findChild<QueryService *>();
        QVERIFY(navigation && service);
        auto *connection = navigation->connectionItem("sqlite-fixture");
        QVERIFY(connection);
        const auto countText = [](const QTreeWidgetItem *item) {
            return item->data(0, Qt::AccessibleDescriptionRole).toString();
        };
        const auto childByKind = [](QTreeWidgetItem *parent, const QString &kind) -> QTreeWidgetItem * {
            for (int i = 0; i < parent->childCount(); ++i) {
                auto *child = parent->child(i);
                if (child->data(0, Qt::UserRole + 2).value<CatalogNode>().kind == kind)
                    return child;
            }
            return nullptr;
        };

        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto *database = connection->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(childByKind(database, "tables"));
        QVERIFY(countText(connection).isEmpty());
        QVERIFY(countText(database).isEmpty());
        auto *tables = childByKind(database, "tables");
        QTRY_COMPARE(countText(tables), QString("2"));
        QVERIFY(!tables->isExpanded());
        QCOMPARE(tables->childCount(), 0);
        const auto sessionCount = service->sessionCount();

        tables->setExpanded(true);
        QTRY_COMPARE(tables->childCount(), 2);
        auto *customers = navigation->findCatalogItem("sqlite-fixture", [](const auto &node) {
            return node.kind == "table" && node.name == "customers";
        });
        QVERIFY(customers);
        customers->setExpanded(true);
        QTRY_VERIFY(childByKind(customers, "columns"));
        QVERIFY(countText(customers).isEmpty());
        auto *columns = childByKind(customers, "columns");
        auto *foreignKeys = childByKind(customers, "foreignKeys");
        QVERIFY(foreignKeys);
        QTRY_COMPARE(countText(columns), QString("4"));
        QTRY_COMPARE(countText(foreignKeys), QString("0"));
        QVERIFY(!columns->isExpanded());
        QCOMPARE(columns->childCount(), 0);
        QCOMPARE(service->sessionCount(), sessionCount);

        ObjectNavigationSettings settings;
        settings.prefetchCounts = false;
        navigation->setObjectNavigationSettings(settings);
        QVERIFY(countText(columns).isEmpty());
        QVERIFY(countText(foreignKeys).isEmpty());
        QCOMPARE(countText(tables), QString("2"));
        customers->setExpanded(false);
        customers->setExpanded(true);
        QVERIFY(countText(columns).isEmpty());

        navigation->setObjectNavigationSettings({});
        QTRY_COMPARE(countText(columns), QString("4"));
        columns->setExpanded(true);
        QTRY_COMPARE(columns->childCount(), 4);
        QCOMPARE(countText(columns), QString("4"));
    }

    void navigationCountsActualObjectsRatherThanFixedSections() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MainWindow window(withSqliteFixture(directory.path()));
        auto *navigation = window.findChild<NavigationPane *>();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        QVERIFY(navigation && tree);
        auto *connection = navigation->connectionItem("sqlite-fixture");
        QVERIFY(connection);
        const auto child = [](QTreeWidgetItem *parent, const QString &kind, const QString &name) {
            CatalogNode node;
            node.kind = kind;
            node.name = name;
            auto *item = new QTreeWidgetItem(parent, {name});
            item->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
            item->setData(0, Qt::UserRole + 3, true);
            return item;
        };
        const auto countText = [](const QTreeWidgetItem *item) {
            return item->data(0, Qt::AccessibleDescriptionRole).toString();
        };

        auto *schema = child(connection, "schema", "TEST");
        auto *tables = child(schema, "tables", "表");
        auto *group = child(tables, "tableGroup", "Grouped tables");
        child(group, "table", "first_table");
        child(group, "table", "second_table");
        auto *views = child(schema, "views", "视图");
        auto *packages = child(schema, "packages", "包");
        auto *package = child(packages, "package", "NEW_PACKAGE");
        child(package, "packageSpec", "包头");
        child(package, "packageBody", "包体");
        child(schema, "queryLibrary", "查询库");
        auto *service = child(tree->invisibleRootItem(), "connection", "NATS");
        auto *streams = child(service, "natsStreams", "Streams");
        child(streams, "natsStream", "TEST_STREAM");

        navigation->setObjectNavigationSettings({});
        QVERIFY(countText(schema).isEmpty());
        QVERIFY(countText(package).isEmpty());
        QCOMPARE(countText(packages), QString("1"));
        QCOMPARE(countText(tables), QString("2"));
        QCOMPARE(countText(group), QString("2"));
        QCOMPARE(countText(views), QString("0"));
        QVERIFY(countText(service).isEmpty());
        QCOMPARE(countText(streams), QString("1"));
    }

    void exportPreferencesApplyToOpenQueryAndFileFormat() {
        using namespace quesail::ui;
        const QDateTime time(QDate(2026, 11, 27), QTime(21, 2, 3));
        QCOMPARE(exportStem({"QA:/East", {}, "public"}, "查询:结果", time),
                 QString("QA__East-public-查询_结果-20261127-210203"));
        QCOMPARE(exportStem({}, "查询脚本", time), QString("Quesail-查询脚本-20261127-210203"));

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkdir("exports"));
        const auto folder = directory.filePath("exports");
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        QVERIFY(tabs);
        auto *pane = dynamic_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane);
        QCOMPARE(exportDirectory(pane), systemDownloadDirectory());

        auto *settings = window.findChild<QAction *>("applicationSettingsAction");
        QVERIFY(settings);
        auto setPreference = [&](bool reset) {
            QTimer::singleShot(0, &window, [&window, folder, reset] {
                auto *dialog = window.findChild<QDialog *>("applicationSettings");
                if (!dialog) return;
                auto *edit = dialog->findChild<QLineEdit *>("settingsExportDirectory");
                auto *resetButton = dialog->findChild<QPushButton *>("settingsResetExportDirectory");
                auto *buttons = dialog->findChild<QDialogButtonBox *>();
                if (!edit || !resetButton || !buttons) { dialog->reject(); return; }
                if (reset) resetButton->click();
                else edit->setText(folder);
                buttons->button(QDialogButtonBox::Save)->click();
            });
            settings->trigger();
        };
        setPreference(false);
        QCOMPARE(exportDirectory(pane), folder);
        const auto storePath = quesail::localStorePath(directory.path());
        QCOMPARE(loadApplicationSettings(storePath).exportDirectory, folder);

        pane->editor->setPlainText("SELECT 7 AS number");
        QSignalSpy complete(&window, &MainWindow::queryFinished);
        window.runCurrent();
        QTRY_COMPARE_WITH_TIMEOUT(complete.size(), 1, 4000);
        QString suggested, initialDirectory;
        QTimer::singleShot(0, &window, [&] {
            auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!picker) picker = window.findChild<QFileDialog *>();
            if (!picker) return;
            initialDirectory = picker->directory().absolutePath();
            suggested = QFileInfo(picker->selectedFiles().value(0)).fileName();
            picker->selectNameFilter("JSON (*.json)");
            QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
        });
        pane->exportButton->click();
        QCOMPARE(initialDirectory, folder);
        QVERIFY(QRegularExpression(R"(^SQLite test fixture-sqlite-fixture-查询结果-\d{8}-\d{6}\.csv$)").match(suggested).hasMatch());
        auto expected = suggested;
        expected.chop(4);
        expected += ".json";
        QFile result(QDir(folder).filePath(expected));
        QTRY_VERIFY_WITH_TIMEOUT(result.exists(), 4000);
        QVERIFY(result.open(QIODevice::ReadOnly));
        QVERIFY(result.readAll().contains("\"number\""));

        setPreference(true);
        QVERIFY(loadApplicationSettings(storePath).exportDirectory.isEmpty());
        QCOMPARE(exportDirectory(pane), systemDownloadDirectory());
    }
    void mysqlWindowsAndDialectErrorsDoNotSuppressOtherStatementCatalogChecks(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database=snapshot->schema="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        MetadataObject table;table.kind="table";table.name="orders";table.schema=table.database="owned";table.key="orders";table.columns={{"id","int",{},1},{"user_id","int",{},2}};snapshot->objects<<table;
        const QString sql="INSERT INTO missing_target(id) SELECT ROW_NUMBER() OVER (ORDER BY id) FROM orders ON CONFLICT(id) DO UPDATE SET id=EXCLUDED.id;\nWITH q AS(SELECT ROW_NUMBER() OVER(PARTITION BY absent ORDER BY id) AS rn FROM orders) SELECT * FROM q JOIN absent_table t ON t.id=q.rn;";
        auto result=checkEditorSql(sql,DatabaseKind::MySQL,"owned","owned",std::make_shared<std::atomic_bool>(false),snapshot);bool dialect=false,tableMissing=false,columnMissing=false;for(const auto& mark:result.diagnostics){if(mark.error && mark.message.contains("ON DUPLICATE"))dialect=true;if(mark.metadata && mark.message.contains("未找到该表"))tableMissing=true;if(mark.metadata && mark.message.contains("absent"))columnMissing=true;QVERIFY(mark.begin>=0 && mark.end<=sql.size());}QVERIFY(dialect);QVERIFY(tableMissing);QVERIFY(columnMissing);
        auto offline=checkEditorSql("SELECT ROW_NUMBER() OVER(ORDER BY id) FROM absent",DatabaseKind::MySQL,"owned","owned",std::make_shared<std::atomic_bool>(false));QVERIFY(offline.diagnostics.isEmpty());QVERIFY(offline.status.contains("表/字段未校验"));
    }

    void mergeChecksBothRelationsUsingCurrentCatalog(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=true;
        const QString sql="MERGE INTO missing_target t USING missing_source s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=s.n;";
        auto result=checkEditorSql(sql,DatabaseKind::PostgreSQL,"owned","public",std::make_shared<std::atomic_bool>(false),snapshot);QStringList missing;
        for(const auto &mark:result.diagnostics)if(mark.metadata && mark.message.contains("未找到该表"))missing<<sql.mid(mark.begin,mark.end-mark.begin);
        QVERIFY(missing.contains("missing_target"));QVERIFY(missing.contains("missing_source"));
    }

    void connectionDialogOffersEncryptedRememberingWithoutKeychain(){
        using namespace quesail;ConnectionProfile legacy;legacy.id="owned-ui-password";legacy.name="Owned";legacy.driver=DatabaseKind::MySQL;legacy.credentialSource=CredentialSource::SystemStore;legacy.savePassword=true;legacy.password="owned-runtime-only";QueryService service;ConnectionDialog dialog(legacy,true,{},service);dialog.show();auto* control=dialog.findChild<QCheckBox*>("saveConnectionPassword");QVERIFY(control && control->isVisible() && control->isEnabled());QVERIFY(!control->isChecked());control->setChecked(true);auto profile=dialog.profile();QCOMPARE(profile.password,legacy.password);QCOMPARE(profile.credentialSource,CredentialSource::LocalEncrypted);QVERIFY(profile.savePassword);control->setChecked(false);QVERIFY(!dialog.profile().savePassword);
    }
    void renameDialogDoesNotClaimUnreadableSavedPasswordWasLoaded(){
        quesail::ConnectionProfile saved;saved.id="owned-unloaded";saved.name="Owned";saved.driver=quesail::DatabaseKind::MySQL;saved.credentialSource=quesail::CredentialSource::LocalEncrypted;saved.savePassword=true;
        quesail::QueryService service;ConnectionDialog dialog(saved,true,{},service);auto result=dialog.profile();QVERIFY(result.savePassword);QVERIFY(result.password.isEmpty());QVERIFY(!result.secretsLoaded);
    }
    void sqliteMigrationKeepsLegacyFilesAndWorkspaceDrafts(){
        using namespace quesail;QTemporaryDir owned;ConnectionProfile p;p.id="owned-migration";p.name="Legacy connection";p.database=quesail::test::sqliteFixture(owned.path());p.groupId="legacy-group";ProfileStore legacy(owned.filePath("connections.json"));legacy.saveWorkspace({{p},{{"legacy-group","Legacy group"}}});ApplicationSettings preferences;preferences.editorFontSize=15;saveApplicationSettings(owned.filePath("settings.json"),preferences);
        QJsonObject draft{{"version",3},{"active",0},{"queries",QJsonArray{QJsonObject{{"kind","query"},{"title","Original draft"},{"profileId",p.id},{"sql","SELECT migration_owned_draft"}}}}};QFile session(owned.filePath("session.json"));QVERIFY(session.open(QIODevice::WriteOnly));const auto sessionBytes=QJsonDocument(draft).toJson();session.write(sessionBytes);session.close();QFile oldProfiles(owned.filePath("connections.json"));QVERIFY(oldProfiles.open(QIODevice::ReadOnly));const auto profileBytes=oldProfiles.readAll();oldProfiles.close();
        {MainWindow window(owned.path());auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->editor->toPlainText(),QString("SELECT migration_owned_draft"));QCOMPARE(pane->editor->font().pointSize(),15);QVERIFY(window.close());}
        LocalStore central(localStorePath(owned.path()));QVERIFY(central.document("connections"));QVERIFY(central.document("application-settings"));QVERIFY(central.document("workspace-session"));QVERIFY(session.open(QIODevice::ReadOnly));QCOMPARE(session.readAll(),sessionBytes);QVERIFY(oldProfiles.open(QIODevice::ReadOnly));QCOMPARE(oldProfiles.readAll(),profileBytes);
        auto loaded=ProfileStore(localStorePath(owned.path())).loadWorkspace();QVERIFY(!loaded.groups.isEmpty());QCOMPARE(loaded.groups.front().name,QString("Legacy group"));
    }
    void queryContextHidesRedundantMySqlSchemaAndDropdownStillOpens(){
        using namespace quesail;QTemporaryDir owned;ConnectionProfile mysql;mysql.id="owned-dropdown";mysql.name="Owned MySQL";mysql.driver=DatabaseKind::MySQL;mysql.database="owned";ProfileStore(localStorePath(owned.path())).save({mysql});MainWindow window(withSqliteFixture(owned.path()));window.show();auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());pane->connection->setCurrentIndex(pane->connection->findData(mysql.id));QVERIFY(pane->schemaContext->isHidden());QVERIFY(!pane->databaseContext->isHidden());QVERIFY(!window.findChild<QToolButton*>("syncMetadata"));QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);
        for (const auto *database : {"owned_one", "owned_two"}) {
            pane->databaseContext->setEditText(database);
            QSignalSpy changes(pane, &QueryPane::contextChangeRequested);
            QVERIFY(QMetaObject::invokeMethod(pane->databaseContext->lineEdit(), "editingFinished"));
            QCOMPARE(changes.count(), 1);
            QCOMPARE(pane->database, QString(database));
            pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));
            QVERIFY(!pane->databaseContext->isEditable());
            pane->connection->setCurrentIndex(pane->connection->findData(mysql.id));
            QVERIFY(pane->databaseContext->isEditable());
        }
        auto* picker = pane->connection->findChild<QLineEdit*>("contextPickerSearch");
        QVERIFY(picker);
        QTest::mouseClick(pane->connection, Qt::LeftButton, {},
                          QPoint(pane->connection->width() - 10, pane->connection->height() / 2));
        QTRY_VERIFY(picker->isVisible());
        QTest::keyClick(picker, Qt::Key_Escape);
        QVERIFY(!picker->isVisible());
        QCOMPARE(pane->profileId, mysql.id);
        quesail::ui::Select select;quesail::ui::applyTheme(&select);select.addItems({"First","Second"});select.resize(180,32);select.show();QTest::mouseClick(&select,Qt::LeftButton,{},QPoint(select.width()-10,select.height()/2));QTRY_VERIFY(select.view()->isVisible());select.hidePopup();
    }
    void namespaceDropKeepsConfirmationOpenUntilServerResult() {
        using namespace quesail;
        NamespaceDropDialog dialog(DatabaseKind::OceanBase, NamespaceKind::Database,
                                   "owned", "DROP DATABASE `owned`;", nullptr);
        int calls = 0;
        dialog.setSubmit([&] { ++calls; return true; });
        dialog.show();
        auto* name = dialog.findChild<QLineEdit*>("confirmNamespaceDrop");
        auto* submit = dialog.findChild<QPushButton*>("executeNamespaceDrop");
        QVERIFY(name && submit);
        name->setText("owned");
        submit->click();
        QCOMPARE(calls, 1);
        QVERIFY(dialog.isVisible() && !submit->isEnabled());
        dialog.reject();
        QVERIFY(dialog.isVisible());
        NamespaceResult failure;
        failure.error = "server declined the request";
        dialog.finish(failure);
        QVERIFY(dialog.isVisible() && submit->isEnabled());
        submit->click();
        QCOMPARE(calls, 2);
        NamespaceResult success;
        success.applied = true;
        dialog.finish(success);
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QVERIFY(!dialog.isVisible());
    }

    void customJdbcTableDraftRestoresItsDialectAndOriginalColumn() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::JdbcX;
        TableDefinition before;
        before.exists=before.detailsLoaded=true;
        before.node.kind="table";
        before.node.name=before.node.object="orders";
        before.node.schema="public";
        before.node.database="app";
        before.node.key="901";
        before.node.detail="TABLE";
        before.node.tableProperties["jdbcTableDesignProduct"]="PostgreSQL";
        before.node.tableProperties["jdbcTableDesignVersion"]="16.3";
        TableColumn column;
        column.name=column.originalName="amount";
        column.type="INTEGER";
        before.columns={column};
        TablePane pane(profile,before.node,true);
        pane.acceptDefinition(before);
        QVERIFY(pane.model->setData(pane.model->index(0,0),"total",Qt::EditRole));
        QVERIFY(pane.canSave());
        QCOMPARE(pane.definition().columns.front().name,"total");

        auto fresh=before.node;
        fresh.detail.clear();
        fresh.key.clear();
        fresh.tableProperties.clear();
        TablePane restored(profile,fresh,true);
        restored.restoreState(pane.sessionState());
        QCOMPARE(restored.originalDefinition().node.key,"901");
        QCOMPARE(restored.originalDefinition().columns.front().name,"amount");
        QCOMPARE(restored.definition().columns.front().name,"total");
        QVERIFY(restored.dirty());
        QVERIFY(restored.canSave());
        QVERIFY(restored.sql->toPlainText().contains("RENAME COLUMN \"amount\" TO \"total\""));
    }

    void tableDraftTriggerFollowsTableNameAndShowsPrimaryKey() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        CatalogNode node;
        node.kind = "table";
        node.database = "owned";
        node.name = node.object = "first_name";
        TablePane pane(profile, node, false);
        auto* name = pane.findChild<QLineEdit*>("tableName");
        auto* trigger = pane.findChild<QPlainTextEdit*>("tableTriggerSql");
        QVERIFY(name && trigger);
        QVERIFY(!qvariant_cast<QIcon>(pane.model->index(0, 0).data(Qt::DecorationRole)).isNull());
        pane.focusObject("trigger", {}, 1);
        QVERIFY(trigger->toPlainText().contains("ON `owned`.`first_name`"));
        trigger->setPlainText(trigger->toPlainText().replace("SET @quesail_trigger_seen = 1;",
            "SET @quesail_trigger_seen = 'owned.first_name';"));
        name->setText("renamed");
        QVERIFY(trigger->toPlainText().contains("ON `owned`.`renamed`"));
        QVERIFY(trigger->toPlainText().contains("'owned.first_name'"));
        auto* feedback = pane.findChild<QLabel*>("tableDesignMessage");
        QVERIFY(feedback);
        QCOMPARE(feedback->property("level").toString(), QString("warning"));
    }

    void namespaceDropDialogRequiresTheExactName() {
        using namespace quesail;
        NamespaceDropDialog dialog(DatabaseKind::PostgreSQL, NamespaceKind::Schema,
                                   "Owned Schema", "DROP SCHEMA \"Owned Schema\";", nullptr);
        auto* preview = dialog.findChild<QPlainTextEdit*>("dropNamespaceSqlPreview");
        QVERIFY(preview && preview->isReadOnly());
        QCOMPARE(preview->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR");
        if (!screenshots.isEmpty()) {
            NamespaceDropDialog database(DatabaseKind::MySQL, NamespaceKind::Database,
                                         "workbench_dev", "DROP DATABASE `workbench_dev`;", nullptr);
            database.show();
            QApplication::processEvents();
            QVERIFY(database.grab().save(QDir(screenshots).filePath("delete-database.png")));
        }
        auto *name = dialog.findChild<QLineEdit *>("confirmNamespaceDrop");
        auto *drop = dialog.findChild<QPushButton *>("executeNamespaceDrop");
        QVERIFY(name && drop);
        name->setText("owned schema");
        QVERIFY(!drop->isEnabled());
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        name->setText("Owned Schema");
        QVERIFY(drop->isEnabled());
        drop->click();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
    }
    void missingJoinedTablesAreMarkedEvenWithAnInvalidAlias(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=true;
        const QString sql="SELECT *\nFROM abc a\nLEFT JOIN cccc c2\nON a.b=c.df\nWHERE 1=4;";
        auto result=checkEditorSql(sql,DatabaseKind::MySQL,"owned",{},std::make_shared<std::atomic_bool>(false),snapshot);QStringList missing;for(const auto& mark:result.diagnostics)if(mark.metadata && mark.message.contains("未找到该表"))missing<<sql.mid(mark.begin,mark.end-mark.begin);QVERIFY(missing.contains("abc"));QVERIFY(missing.contains("cccc"));QVERIFY(result.status.contains("对象提示"));
        snapshot->verified=false;result=checkEditorSql(sql,DatabaseKind::MySQL,"owned",{},std::make_shared<std::atomic_bool>(false),snapshot);for(const auto& mark:result.diagnostics)QVERIFY(!mark.metadata);QVERIFY(result.status.contains("表/字段未校验"));
    }
    void trailingInvalidStatementKeepsEarlierTableChecksAndVisibleRedWaves(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="hello";snapshot->searchPath={"hello"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        const QString text="-- 示例 SQL\nSELECT o.id, c.name\nFROM orders AS o\nJOIN customers AS c ON c.id=o.customer_id;\n\na";
        auto cancel=std::make_shared<std::atomic_bool>(false);auto checked=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);QStringList missing;bool syntax=false;for(const auto& mark:checked.diagnostics){if(mark.metadata)missing<<text.mid(mark.begin,mark.end-mark.begin);else if(mark.error)syntax=true;}QVERIFY(missing.contains("orders"));QVERIFY(missing.contains("customers"));QVERIFY(syntax);QVERIFY(checked.status.contains("对象提示"));
        auto barrier=checkEditorSql("SELECT * FROM orders; a; SELECT * FROM later_table;",DatabaseKind::MySQL,"hello",{},cancel,snapshot);missing.clear();for(const auto& mark:barrier.diagnostics)if(mark.metadata)missing<<mark.message;QVERIFY(std::any_of(missing.begin(),missing.end(),[](const auto& message){return message.contains("orders");}));QVERIFY(std::none_of(missing.begin(),missing.end(),[](const auto& message){return message.contains("later_table");}));
        auto ddl=checkEditorSql("SELECT * FROM orders; CREATE TABLE orders(id int); SELECT id FROM orders;",DatabaseKind::MySQL,"hello",{},cancel,snapshot);int missingBeforeDeclaration=0;for(const auto& mark:ddl.diagnostics)if(mark.metadata && mark.message.contains("未找到该表")){++missingBeforeDeclaration;QVERIFY(mark.begin<20);}QCOMPARE(missingBeforeDeclaration,1);
        snapshot->verified=false;auto disk=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:disk.diagnostics)QVERIFY(!mark.metadata);snapshot->verified=true;
        SqlEditor editor;editor.resize(900,420);editor.applyPreferences(14,2,false);editor.setDiagnosticContext(DatabaseKind::MySQL,"hello",{});editor.setMetadataSnapshot(snapshot);editor.setPlainText(text);editor.show();QTRY_VERIFY_WITH_TIMEOUT(editor.diagnostics().size()>=3,4000);QVERIFY(editor.diagnosticAtPosition(text.indexOf("orders")).contains("未找到该表"));
        QTextCursor cursor(editor.document());cursor.setPosition(text.indexOf("orders"));const auto start=editor.cursorRect(cursor);cursor.setPosition(text.indexOf("orders")+6);const auto finish=editor.cursorRect(cursor);auto raster=editor.viewport()->grab().toImage();const auto scale=qreal(raster.width())/editor.viewport()->width();int pixels=0;
        for(int y=qMax(0,qRound((start.bottom()-5)*scale));y<qMin(raster.height(),qRound((start.bottom()+2)*scale));++y)for(int x=qMax(0,qRound(start.left()*scale));x<qMin(raster.width(),qRound(finish.left()*scale));++x){const auto color=raster.pixelColor(x,y);if(color.red()>140 && color.green()<95 && color.blue()<125)++pixels;}QVERIFY2(pixels>15,"Expected a clearly visible red wave below orders");
        const auto capture=qEnvironmentVariable("QUESAIL_TEST_DIAGNOSTIC_SCREENSHOT");if(!capture.isEmpty())QVERIFY(editor.grab().save(capture));
    }
    void fullwidthCommaIsVisibleAndDoesNotHideMissingTablesInTheSameStatement(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="hello";snapshot->searchPath={"hello"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        const QString text=QString::fromUtf8(R"SQL(-- SQLite test fixture · 100,000 条订单

SELECT
  o.order_no,
  c.name AS
  -- 选中一条 SQL 运行，或运行当前编辑器全部内容
  customer，
  c.city,
  o.status,
  ROUND(o.total_cents / 100.0, 2) AS amount,
  o.created_at
FROM orders AS o
JOIN customers AS c
ON c.id = o.customer_id
WHERE o.status = 'paid'
ORDER BY o.id DESC
LIMIT 100;
a
)SQL");
        auto cancel=std::make_shared<std::atomic_bool>(false);auto checked=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);QStringList missing;bool comma=false,tail=false;
        for(const auto& mark:checked.diagnostics){if(mark.metadata)missing<<text.mid(mark.begin,mark.end-mark.begin);if(mark.message.startsWith("疑似中文")){QCOMPARE(mark.begin,text.lastIndexOf(QChar(0xff0c)));QCOMPARE(mark.end,mark.begin+1);QVERIFY(mark.error);comma=true;}if(mark.error && text.mid(mark.begin,mark.end-mark.begin)=="a")tail=true;}
        QVERIFY(comma);QVERIFY(tail);QVERIFY(missing.contains("orders"));QVERIFY(missing.contains("customers"));QVERIFY(checked.status.contains("对象提示"));
        auto offline=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel);QVERIFY(std::any_of(offline.diagnostics.begin(),offline.diagnostics.end(),[](const auto& mark){return mark.message.startsWith("疑似中文");}));for(const auto& mark:offline.diagnostics)QVERIFY(!mark.metadata);
        const auto before=text;SqlEditor editor;editor.resize(940,680);editor.applyPreferences(13,2,false);editor.setDiagnosticContext(DatabaseKind::MySQL,"hello",{});editor.setMetadataSnapshot(snapshot);editor.setPlainText(text);editor.show();QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticAtPosition(text.lastIndexOf(QChar(0xff0c))).contains("疑似中文"),4000);QVERIFY(editor.diagnosticAtPosition(text.indexOf("orders AS")).contains("未找到该表"));QCOMPARE(editor.toPlainText(),before);const auto capture=qEnvironmentVariable("QUESAIL_TEST_PUNCTUATION_SCREENSHOT");if(!capture.isEmpty())QVERIFY(editor.grab().save(capture));
        const QString emoji="SELECT 1 AS 前😀缀， 2 FROM absent;";auto unicode=checkEditorSql(emoji,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:unicode.diagnostics)if(mark.message.startsWith("疑似中文"))QCOMPARE(mark.begin,emoji.indexOf(QChar(0xff0c)));
        const QString fragment="SELECT * FROM odd，name;";auto exact=checkEditorSql(fragment,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:exact.diagnostics)if(mark.metadata)QCOMPARE(fragment.mid(mark.begin,mark.end-mark.begin),QString("odd，name"));
    }
    void silentCatalogSyncChecksTablesEvenWithAFullwidthProjectionComma(){
        using namespace quesail;QTemporaryDir owned;ConnectionProfile p;p.id="owned-punctuation-catalog";p.name="Owned empty SQLite";p.database=owned.filePath("empty.sqlite");{QFile file(p.database);QVERIFY(file.open(QIODevice::WriteOnly));}ProfileStore(localStorePath(owned.path())).save({p});
        MainWindow window(withSqliteFixture(owned.path()));window.show();auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);pane->connection->setCurrentIndex(pane->connection->findData(p.id));const QString text="SELECT o.id AS customer， c.name FROM orders o JOIN customers c ON c.id=o.id; a";pane->editor->setPlainText(text);QSignalSpy executed(&window,&MainWindow::queryFinished);CatalogNode root;root.kind="connection";QVERIFY(window.findChild<QueryService*>()->catalog(p,root,"owned-punctuation-sync"));
        QTRY_VERIFY2_WITH_TIMEOUT(pane->editor->diagnosticAtPosition(text.indexOf("orders o")).contains("未找到该表"),qPrintable(pane->editor->diagnosticStatus()),5000);QVERIFY(pane->editor->diagnosticAtPosition(text.indexOf("customers c")).contains("未找到该表"));QVERIFY(pane->editor->diagnosticAtPosition(text.indexOf(QChar(0xff0c))).contains("疑似中文"));QCOMPARE(executed.count(),0);QCOMPARE(pane->editor->toPlainText(),text);
    }
    void punctuationInsideStringsCommentsAndQuotedNamesIsOpaque(){
        const auto cancel=std::make_shared<std::atomic_bool>(false);
        const QList<QPair<quesail::DatabaseKind,QString>> examples={
          {quesail::DatabaseKind::MySQL,"-- 注释，；（）\nSELECT '字符串，；（）', `字段，名` FROM `表，名`;"},
          {quesail::DatabaseKind::PostgreSQL,"SELECT $$字符串，；（）$$, \"字段，名\" FROM \"表，名\";"},
          {quesail::DatabaseKind::SQLServer,"SELECT N'字符串，', [字段，名] FROM [表，名];"},
          {quesail::DatabaseKind::Oracle,"SELECT q'[字符串，；]', \"字段，名\" FROM \"表，名\";"},
          {quesail::DatabaseKind::SQLite,"SELECT '字符串，', \"字段，名\" FROM \"表，名\";"}};
        for(const auto& example:examples){auto checked=checkEditorSql(example.second,example.first,"owned",{},cancel);for(const auto& mark:checked.diagnostics)QVERIFY2(!mark.message.startsWith("疑似中文"),qPrintable(example.second));}
    }
    void metadataHintsUseFreshSnapshotsAndWithdrawOnInvalidation(){
        using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"pg_catalog","public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
        MetadataObject table;table.kind="table";table.name="items";table.schema="public";table.database="owned";table.key="items";table.columns={{"id","integer",{},1}};snapshot->objects<<table;
        SqlEditor editor;editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");editor.setMetadataSnapshot(snapshot);editor.setPlainText("SELECT absent FROM public.items");
        QTRY_COMPARE_WITH_TIMEOUT(editor.diagnostics().size(),1,4000);QVERIFY(editor.diagnostics()[0].metadata);QVERIFY(!editor.diagnostics()[0].error);QVERIFY(editor.diagnosticAtPosition(editor.diagnostics()[0].begin).contains("后台"));
        const auto rendered = [&] {
            const auto decorations = editor.extraSelections();
            return std::any_of(decorations.cbegin(), decorations.cend(), [](const auto& mark) {
                return mark.format.background().color() == QColor("#fff0f2");
            });
        };
        QTRY_VERIFY(rendered());
        auto stale=std::make_shared<MetadataSnapshot>(*snapshot);stale->invalidated=true;editor.setMetadataSnapshot(stale);QVERIFY(editor.diagnostics().isEmpty());QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("失效"),4000);QVERIFY(editor.diagnostics().isEmpty());
        auto disk=std::make_shared<MetadataSnapshot>(*snapshot);disk->verified=false;editor.setMetadataSnapshot(disk);QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("待验证"),4000);QVERIFY(editor.diagnostics().isEmpty());
        auto cancel=std::make_shared<std::atomic_bool>(false);auto ddl=checkEditorSql("CREATE TABLE fresh_owned(id int);SELECT id FROM fresh_owned",DatabaseKind::PostgreSQL,"owned","public",cancel,snapshot);for(const auto& mark:ddl.diagnostics)QVERIFY(!mark.metadata);
    }
    void metadataSyncInQueryWindowIsLocalAndDdlInvalidates(){
        using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);pane->editor->setPlainText("SELECT absent FROM orders");
        QSignalSpy done(&window,&MainWindow::queryFinished);auto profile=quesail::ProfileStore(quesail::localStorePath(dir.path())).load().front();quesail::CatalogNode root;root.kind="connection";QVERIFY(!window.findChild<QToolButton*>("syncMetadata"));QVERIFY(window.findChild<quesail::QueryService*>()->catalog(profile,root,"owned-background-sync"));QTRY_VERIFY2_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("元数据有效"),qPrintable(pane->editor->diagnosticStatus()),5000);QCOMPARE(done.count(),0);QVERIFY(!pane->editor->diagnostics().isEmpty());QVERIFY(pane->editor->diagnostics()[0].metadata);QVERIFY(QFile::exists(quesail::localStorePath(dir.path())));
        pane->editor->setPlainText("SELECT id FROM orders");QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("未发现问题"),4000);QVERIFY(pane->editor->diagnostics().isEmpty());
        pane->beginTransaction->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
        pane->editor->setPlainText("CREATE TABLE metadata_ui_transaction_owned(n int)");pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
        pane->editor->setPlainText("SELECT absent FROM orders");QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("未同步"),4000);QVERIFY(pane->editor->diagnostics().isEmpty());
        pane->rollbackTransaction->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("元数据有效"),5000);
        pane->editor->setPlainText("SELECT n FROM metadata_ui_transaction_owned");QTRY_VERIFY_WITH_TIMEOUT(!pane->editor->diagnostics().isEmpty(),4000);QVERIFY(pane->editor->diagnostics()[0].metadata);
    }
    void liveSqlDiagnosticsUnderlineHoverAndClearAfterEdit(){
        using namespace quesail;SqlEditor editor;editor.resize(900,400);editor.show();
        editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"offline","public");
        const QString sql=QString::fromUtf8("SELECT '中文😀';\r\nSELECT (1 + );\nUPDATE t SET n=;\nSELECT 1");
        editor.setPlainText(sql);editor.document()->setModified(false);
        QTRY_COMPARE_WITH_TIMEOUT(editor.diagnostics().size(),2,4000);
        const auto actual=editor.toPlainText();const int bad=actual.indexOf(")");
        QCOMPARE(editor.diagnostics()[0].begin,bad);QCOMPARE(editor.diagnostics()[0].end,bad+1);
        QCOMPARE(editor.diagnostics()[1].begin,actual.indexOf(';',actual.indexOf("UPDATE")));
        QVERIFY(editor.diagnosticAtPosition(bad).contains("缺少表达式"));QVERIFY(!editor.document()->isModified());
        const auto errorMarkCount = [&] {
            const auto decorations = editor.extraSelections();
            return std::count_if(decorations.cbegin(), decorations.cend(), [](const auto& mark) {
                return mark.format.background().color() == QColor("#fff0f2") &&
                       mark.format.underlineStyle() == QTextCharFormat::NoUnderline;
            });
        };
        QTRY_COMPARE(errorMarkCount(), 2);
        auto cursor=editor.textCursor();cursor.setPosition(bad);editor.setTextCursor(cursor);
        QCOMPARE(editor.extraSelections().size(),3);auto point=editor.cursorRect(cursor).center()+QPoint(2,0);
        QHelpEvent help(QEvent::ToolTip,point,editor.viewport()->mapToGlobal(point));QApplication::sendEvent(editor.viewport(),&help);
        auto *hover=editor.findChild<QFrame*>("sqlDiagnosticCard");QVERIFY(hover && hover->isVisible());QVERIFY(hover->findChild<QLabel*>("diagnosticCardBody")->text().contains("缺少表达式"));
        editor.setPlainText("SELECT 1");QVERIFY(editor.diagnostics().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("未发现问题"),4000);QVERIFY(editor.diagnostics().isEmpty());QVERIFY(QToolTip::text().isEmpty());
    }
    void localSqlChecksDistinguishUnsupportedAndBoundWork(){
        using namespace quesail;auto cancel=std::make_shared<std::atomic_bool>(false);
        auto result=checkEditorSql("SELECT sum(n) OVER(ORDER BY n ROWS UNBOUNDED PRECEDING EXCLUDE NO OTHERS) FROM t",DatabaseKind::PostgreSQL,{},{},cancel);
        QVERIFY(result.diagnostics.isEmpty());
        result=checkEditorSql("VACUUM (ANALYZE) t",DatabaseKind::PostgreSQL,{},{},cancel);
        QVERIFY(result.diagnostics.isEmpty());
        result=checkEditorSql("COPY t TO PROGRAM 'not-executed'",DatabaseKind::PostgreSQL,{},{},cancel);
        QVERIFY(!result.diagnostics.isEmpty());for(const auto& mark:result.diagnostics)QVERIFY(!mark.error);
        result=checkEditorSql("safak; as; SELECT FROM",DatabaseKind::MySQL,{},{},cancel);QCOMPARE(result.diagnostics.size(),3);for(const auto& mark:result.diagnostics)QVERIFY(mark.error);
        result=checkEditorSql("SHOW TABLES; SHOW ENGINE INNODB STATUS; CALL p(); COMMIT",DatabaseKind::MySQL,{},{},cancel);QCOMPARE(result.diagnostics.size(),1);QVERIFY(!result.diagnostics.front().error);
        result=checkEditorSql("SELECT 1 +",DatabaseKind::SQLite,{},{},cancel);QCOMPARE(result.diagnostics.size(),1);QVERIFY(result.diagnostics[0].error);QCOMPARE(result.diagnostics[0].begin,9);QCOMPARE(result.diagnostics[0].end,10);
        result=checkEditorSql("SELECT 'not closed",DatabaseKind::MySQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QVERIFY(result.diagnostics[0].error);
        QString broken=QString("SELECT '")+QChar(0xd800)+"'; SELECT FROM";result=checkEditorSql(broken,DatabaseKind::MySQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QCOMPARE(result.diagnostics[0].begin,broken.indexOf("FROM"));
        result=checkEditorSql("CREATE TABLE t(a int,a int)",DatabaseKind::PostgreSQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QVERIFY(result.diagnostics[0].error);
        result = checkEditorSql("CREATE TABLE t(a int, b int); ALTER TABLE t ADD COLUMN a int; "
                                "ALTER TABLE t RENAME COLUMN b TO a;",
                                DatabaseKind::HighGo, {}, {}, cancel);
        QCOMPARE(result.diagnostics.size(), 2);
        for (const auto &mark : result.diagnostics) {
            QVERIFY(mark.warning);
            QVERIFY(!mark.error);
            QVERIFY(!mark.metadata);
            QVERIFY(mark.message.contains("同名字段"));
        }
        QVERIFY(result.status.startsWith("2 处脚本警告"));
        const QString scalarBatch = "DECLARE @amount INT = 2; SELECT @amount += 3; SELECT @amount;";
        result = checkEditorSql(scalarBatch, DatabaseKind::SQLServer, {}, {}, cancel);
        QVERIFY(result.diagnostics.isEmpty());
        const auto outsideBatch = scalarBatch + "\nGO\nSELECT @amount;";
        result = checkEditorSql(outsideBatch, DatabaseKind::SQLServer, {}, {}, cancel);
        QCOMPARE(result.diagnostics.size(), 1);
        QVERIFY(result.diagnostics.front().error);
        QCOMPARE(outsideBatch.mid(result.diagnostics.front().begin,
                                 result.diagnostics.front().end - result.diagnostics.front().begin), QString("@amount"));
        result = checkEditorSql("SELECT @unknown;", DatabaseKind::SQLServer, {}, {}, cancel);
        QCOMPARE(result.diagnostics.size(), 1);
        QVERIFY(result.diagnostics.front().error);
        const QString anonymousPg = "SELECT 1; DO $$ DECLARE item record; BEGIN "
                                    "FOR item IN SELECT 1 AS id LOOP PERFORM item.missing; END LOOP; END $$;";
        result=checkEditorSql(anonymousPg,DatabaseKind::PostgreSQL,"owned","public",cancel);
        QCOMPARE(result.diagnostics.size(),1);
        QVERIFY(result.diagnostics.front().error);
        QCOMPARE(anonymousPg.mid(result.diagnostics.front().begin,
                                 result.diagnostics.front().end-result.diagnostics.front().begin),
                 QString("item.missing"));
        const QString anonymousOra = "<<outer_block>> DECLARE n NUMBER; BEGIN "
                                     "FOR item IN (SELECT 1 AS id FROM dual) LOOP n := item.missing; END LOOP; END;";
        result=checkEditorSql(anonymousOra,DatabaseKind::Oracle,"owned","OWNED",cancel);
        QCOMPARE(result.diagnostics.size(),1);
        QVERIFY(result.diagnostics.front().error);
        QCOMPARE(anonymousOra.mid(result.diagnostics.front().begin,
                                  result.diagnostics.front().end-result.diagnostics.front().begin),
                 QString("item.missing"));
        const QString dynamic = "PREPARE q FROM 'SELECT ''前😀缀'', FROM records';";
        result=checkEditorSql(dynamic,DatabaseKind::MySQL,"owned",{},cancel);
        QCOMPARE(result.diagnostics.size(),1);
        QVERIFY(!result.diagnostics.front().error);
        QVERIFY(result.status.contains("动态 SQL 提示"));
        QCOMPARE(result.diagnostics.front().begin,dynamic.lastIndexOf("FROM"));
        QCOMPARE(result.diagnostics.front().end,dynamic.lastIndexOf("FROM")+4);
        const QString fetch = "DECLARE CURSOR lines IS SELECT 1 AS line_qty FROM SYS.DUAL; "
            "line lines%ROWTYPE; BEGIN OPEN lines; FETCH lines INTO line.missing_qty; "
            "CLOSE lines; END;";
        result=checkEditorSql(fetch,DatabaseKind::Oracle,{}, {},cancel);
        QCOMPARE(result.diagnostics.size(),1);
        QVERIFY(result.diagnostics.front().error);
        QCOMPARE(result.diagnostics.front().begin,fetch.indexOf("missing_qty"));
        QCOMPARE(result.diagnostics.front().end,fetch.indexOf("missing_qty")+11);
        result=checkEditorSql(QString(1024*1024+1,'x'),DatabaseKind::SQLite,{},{},cancel);QVERIFY(result.status.contains("上限"));QVERIFY(result.diagnostics.isEmpty());
        cancel->store(true);result=checkEditorSql("SELECT 1",DatabaseKind::SQLite,{},{},cancel);QVERIFY(result.status.contains("未完成"));QVERIFY(result.diagnostics.isEmpty());
    }
    void editorDiagnosticContextAndStaleResultsAreSafe(){
        using namespace quesail;auto* editor=new SqlEditor;editor->setDiagnosticContext(DatabaseKind::PostgreSQL);editor->setPlainText("SELECT `id` FROM items");
        QTRY_VERIFY_WITH_TIMEOUT(!editor->diagnostics().isEmpty(),4000);QVERIFY(editor->diagnostics()[0].error);
        editor->setDiagnosticContext(DatabaseKind::MySQL);QVERIFY(editor->diagnostics().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(editor->diagnosticStatus().contains("未发现问题"),4000);
        editor->setPlainText("SELECT FROM");QTest::qWait(355);editor->setPlainText("SELECT 1");
        QTRY_VERIFY_WITH_TIMEOUT(editor->diagnosticStatus().contains("未发现问题"),4000);QVERIFY(editor->diagnostics().isEmpty());
        editor->setPlainText("SELECT FROM");QTest::qWait(355);delete editor;QTest::qWait(100);
    }
    void queryEditorChecksDoNotExecuteOrOpenConnections(){
        QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        QSignalSpy done(&window,&MainWindow::queryFinished);pane->editor->setPlainText("DELETE FROM never_created WHERE id=; SELECT FROM");
        QTRY_COMPARE_WITH_TIMEOUT(pane->editor->diagnostics().size(),2,4000);QCOMPARE(done.count(),0);QCOMPARE(pane->transactionState,quesail::TransactionState::Idle);QVERIFY(!pane->executing);
        QVERIFY(pane->findChild<QLabel*>("sqlCheckStatus")->text().contains("2 处"));
    }
    void unifiedAstCanBeViewedWithoutExecutingAndKeepsPreviousResults(){
        using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        QSignalSpy done(&window,&MainWindow::queryFinished);pane->editor->setPlainText("SELECT 17 AS saved_result");pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->model->index(0,0).data().toInt(),17);
        pane->editor->setPlainText("INSERT INTO ast_never_created(id) SELECT id FROM source_items WHERE EXISTS(SELECT 1 FROM other_items);UPDATE ast_never_created SET id=3;DELETE FROM ast_never_created");
        pane->parseAst->click();QVERIFY(pane->executing);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->model->index(0,0).data().toInt(),17);QCOMPARE(pane->resultTabs->currentWidget(),pane->astView);QVERIFY(pane->generatedSql->isReadOnly());pane->resultTabs->setCurrentWidget(pane->generatedSql->parentWidget());QVERIFY(pane->generatedSql->toPlainText().contains("INSERT INTO"));
        auto* tree=pane->findChild<QTreeView*>("queryAstTree");QVERIFY(tree);QCOMPARE(tree->model()->rowCount(),3);QVERIFY(tree->model()->index(0,0).data().toString().contains("INSERT"));
        QCOMPARE(pane->transactionState,TransactionState::Idle);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("仅解析 · 未执行"));
        auto* copy = pane->findChild<QToolButton*>("copyUnifiedAst");
        const auto* collapse = pane->findChild<QToolButton*>("collapseUnifiedAst");
        QVERIFY(copy && collapse && !copy->icon().isNull() && !collapse->icon().isNull());
        copy->click();auto json=QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8()).array();QCOMPARE(json.size(),3);QVERIFY(!json[0].toObject()["unifiedAst"].toObject()["queries"].toArray().isEmpty());
        pane->editor->setPlainText("SELECT FROM");pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QCOMPARE(tree->model()->rowCount(),1);QCOMPARE(pane->model->index(0,0).data().toInt(),17);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("本地未能解析"));
    }
    void astSelectionCanResetAndCloseWithAccessibilityActive(){
        using namespace quesail;QAccessible::setActive(true);QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());
        pane->editor->setPlainText("SELECT 1,(SELECT 2)");pane->editor->document()->setModified(false);QSignalSpy done(&window,&MainWindow::queryFinished);pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
        auto* tree=pane->findChild<QTreeView*>("queryAstTree");auto* interface=QAccessible::queryAccessibleInterface(tree);QVERIFY(interface);QVERIFY(interface->tableInterface());
        tree->expandAll();auto index=tree->model()->index(0,0);tree->setCurrentIndex(index);tree->selectionModel()->select(index,QItemSelectionModel::Select|QItemSelectionModel::Rows);QVERIFY(!tree->selectionModel()->selectedIndexes().isEmpty());
        auto selected=interface->tableInterface()->selectedCells();QVERIFY(!selected.isEmpty());for(auto* cell:selected){QVERIFY(cell);QVERIFY(cell->isValid());}
        pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(tree->selectionModel()->selectedIndexes().isEmpty());
        tree->setCurrentIndex(tree->model()->index(0,0));pane->astView->prepareForClose();QVERIFY(tree->selectionModel()->selectedIndexes().isEmpty());QVERIFY(interface->tableInterface()->selectedCells().isEmpty());
        QPointer<QueryPane> pending=pane;window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(pending.isNull());QCOMPARE(tabs->count(),0);
    }
    void standardCloseButtonsFollowMovedTabsAndLastTabCanClose(){
        QTemporaryDir dir;
        {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        QPointer<QWidget> first=tabs->widget(0);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);QPointer<QWidget> second=tabs->currentWidget();
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);QPointer<QWidget> third=tabs->currentWidget();
        QVERIFY(tabs->tabsClosable());tabs->tabBar()->moveTab(2,0);
        auto* button=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(tabs->indexOf(first),QTabBar::RightSide));QVERIFY(button);
        QTest::mouseClick(button,Qt::LeftButton);QTRY_VERIFY(first.isNull());QCOMPARE(tabs->count(),2);QVERIFY(second);QVERIFY(third);
        tabs->setCurrentWidget(second);window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(second.isNull());QCOMPARE(tabs->count(),1);
        button=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(0,QTabBar::RightSide));QVERIFY(button);QTest::mouseClick(button,Qt::LeftButton);QTRY_COMPARE(tabs->count(),0);QVERIFY(window.close());}
        MainWindow restored(withSqliteFixture(dir.path()));QVERIFY(restored.restoredSession());QCOMPARE(restored.findChild<QTabWidget*>("queryTabs")->count(),0);
        QVERIFY(restored.findChildren<QueryPane*>().isEmpty());
        QCOMPARE(restored.findChild<quesail::QueryService*>()->sessionCount(),0);restored.findChild<QToolButton*>("newQuery")->click();QCOMPARE(restored.findChild<QTabWidget*>("queryTabs")->count(),1);
    }
    void dirtySqlAndActiveTransactionCanCancelCloseThenRollback(){
        using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        auto* service=window.findChild<QueryService*>();auto profile=ProfileStore(dir.filePath("quesail.sqlite")).load().front();auto db=connectDatabase(profile);auto token=cancellation();db->execute("CREATE TABLE close_tx_owned(n INTEGER)",{},token);
        pane->editor->setPlainText("INSERT INTO close_tx_owned VALUES(19)");pane->editor->document()->setModified(true);
        QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceSaveSql");box && box->isVisible())box->button(QMessageBox::Cancel)->click();});prompts.start();
        window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(window.findChild<QLabel*>("queryTransactionStatus"));QTest::qWait(30);QCOMPARE(tabs->count(),1);QVERIFY(pane->dirty());prompts.stop();
        pane->editor->document()->setModified(false);pane->autoCommit->setChecked(false);QSignalSpy done(&window,&MainWindow::queryFinished);pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
        bool accept=false;QTimer transaction;transaction.setInterval(5);connect(&transaction,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceCloseTransaction");box && box->isVisible())box->button(accept?QMessageBox::Yes:QMessageBox::Cancel)->click();});transaction.start();
        window.findChild<QAction*>("menuCloseTab")->trigger();QTest::qWait(30);QCOMPARE(tabs->count(),1);QCOMPARE(pane->transactionState,TransactionState::Active);
        accept=true;window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_COMPARE(tabs->count(),0);QTRY_COMPARE(service->sessionCount(),0);
        QCOMPARE(db->execute("SELECT count(*) FROM close_tx_owned",{},token).rows[0][0].toInt(),0);
    }
    void runningQueryCanStopAndCloseWithoutFreezingOtherTabs(){
        QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* first=dynamic_cast<QueryPane*>(tabs->currentWidget());QPointer<QueryPane> pending=first;
        first->editor->setPlainText("WITH RECURSIVE n(x) AS(SELECT 1 UNION ALL SELECT x+1 FROM n WHERE x<1000000000) SELECT sum(x) FROM n");first->editor->document()->setModified(false);
        first->run->click();QVERIFY(first->executing);window.findChild<QToolButton*>("newQuery")->click();auto* other=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(other!=first);
        QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceStopAndClose");box && box->isVisible())box->button(QMessageBox::Yes)->click();});prompts.start();
        auto* close=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(tabs->indexOf(first),QTabBar::RightSide));QVERIFY(close);close->click();QTRY_VERIFY_WITH_TIMEOUT(pending.isNull(),3000);QCOMPARE(tabs->count(),1);QCOMPARE(tabs->currentWidget(),other);QVERIFY(other->run->isEnabled());
        other->editor->setPlainText("SELECT 31");QSignalSpy done(&window,&MainWindow::queryFinished);other->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(other->model->index(0,0).data().toInt(),31);
    }
    void connectionEditCanCloseRelatedDraftsOrReturnWithoutPartialClosure(){
        using namespace quesail;QTemporaryDir dir;ConnectionProfile p;p.id="owned-close-edit";p.name="Owned edit";p.database=quesail::test::sqliteFixture(dir.path());ProfileStore store(dir.filePath("quesail.sqlite"));store.save({p});MainWindow window(withSqliteFixture(dir.path()));window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(1);auto* tabs=window.findChild<QTabWidget*>("queryTabs");QPointer<QWidget> unrelated=tabs->widget(0);tree->setCurrentItem(root);window.findChild<QToolButton*>("newQuery")->click();auto* query=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(query);QPointer<QueryPane> target=query;
        query->editor->setPlainText("SELECT 'draft retained'");query->editor->document()->setModified(true);
        root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);tree->setCurrentItem(database);QVERIFY(window.findChild<QAction*>("menuNewTable")->isEnabled());window.findChild<QAction*>("menuNewTable")->trigger();auto* table=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(table);QPointer<TablePane> draft=table;table->name->setText("owned draft");QVERIFY(table->dirty());tree->setCurrentItem(root);
        int mode=0;bool sawPrompt=false,edited=false;QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{
            auto* active = QApplication::activeModalWidget();
            if (active && active->objectName()=="connectionCloseTabsPrompt") {
                sawPrompt=true;
                QCOMPARE(tabs->count(),3);
                auto* list = active->findChild<QListWidget*>("connectionCloseTabsList");
                QVERIFY(list && list->count()==2 && !list->item(0)->icon().isNull());
                QVERIFY(!active->findChild<QPushButton*>("handleConnectionTabsManually"));
                auto* buttons = active->findChild<QDialogButtonBox*>();
                (mode==0 ? buttons->button(QDialogButtonBox::Cancel) :
                           active->findChild<QPushButton*>("closeConnectionTabsAndEdit"))->click();
            } else if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(active)) {
                if(box->objectName()=="workspaceSaveSql")box->button(QMessageBox::Discard)->click();
                else if(box->objectName()=="workspaceDiscardChanges")box->button(mode==1?QMessageBox::Cancel:QMessageBox::Discard)->click();
                else box->reject();
            }else if(auto* dialog=window.findChild<QDialog*>("connectionDialog");dialog && dialog->isVisible()){edited=true;dialog->reject();}
        });prompts.start();
        window.findChild<QAction*>("menuEditConnection")->trigger();QVERIFY(sawPrompt);QCOMPARE(tabs->count(),3);QVERIFY(target);QVERIFY(draft);QVERIFY(!edited);
        mode=1;tree->setCurrentItem(root);window.findChild<QAction*>("menuEditConnection")->trigger();QCOMPARE(tabs->count(),3);QVERIFY(target);QVERIFY(draft);QVERIFY(target->dirty());QVERIFY(!edited);
        mode=2;tree->setCurrentItem(root);window.findChild<QAction*>("menuEditConnection")->trigger();QTRY_VERIFY_WITH_TIMEOUT(edited,3000);QTRY_COMPARE(tabs->count(),1);QCOMPARE(tabs->widget(0),unrelated.data());QTRY_VERIFY(target.isNull());QTRY_VERIFY(draft.isNull());QCOMPARE(store.load().size(),2);
    }
    void ordinarySelectHighlightsHoverWithoutChangingSelection() {
        QWidget host;
        quesail::ui::applyTheme(&host);
        quesail::ui::Select select(&host);
        select.setGeometry(20, 20, 150, 28);
        select.addItem("全部状态", 0);
        select.addItem("可用", 1);
        select.addItem("待配置", 2);
        select.addItem("当前构建不可用", 3);
        auto *model = qobject_cast<QStandardItemModel *>(select.model());
        QVERIFY(model);
        model->item(1)->setEnabled(false);
        host.resize(300, 240);
        host.show();
        host.activateWindow();
        select.setFocus();

        QSignalSpy chosen(&select, QOverload<int>::of(&QComboBox::activated));
        select.showPopup();
        auto *choices = select.view();
        auto *popup = choices->window();
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->objectName(), QString("selectPopup"));
        QVERIFY(popup->width() >= select.width());
        QVERIFY(popup->y() > select.mapToGlobal(QPoint(0, select.height())).y());

        const auto hover = model->index(2, 0);
        QTest::mouseMove(choices->viewport(), choices->visualRect(hover).center());
        QTRY_COMPARE(choices->currentIndex(), hover);
        QCOMPARE(select.currentData().toInt(), 0);
        QCOMPARE(chosen.count(), 0);
        const auto paint = popup->grab();
        const auto image = paint.toImage();
        const auto scale = paint.devicePixelRatio();
        const auto rowBackground = [&](int row) {
            const auto rect = choices->visualRect(model->index(row, 0));
            const auto point = choices->viewport()->mapTo(popup, QPoint(rect.x() + 8, rect.center().y()));
            return image.pixelColor(qRound(point.x() * scale), qRound(point.y() * scale));
        };
        QCOMPARE(rowBackground(0), QColor("#deedfc"));
        QCOMPARE(rowBackground(2), QColor("#edf3f8"));
        QCOMPARE(rowBackground(3), QColor(Qt::white));
        if (const auto path = qEnvironmentVariable("QUESAIL_SELECT_SCREENSHOT"); !path.isEmpty())
            QVERIFY(popup->grab().save(path));
        QTest::keyClick(choices, Qt::Key_Escape);
        QTRY_VERIFY(!popup->isVisible());
        QCOMPARE(select.currentData().toInt(), 0);

        QTest::mouseMove(&host, QPoint(230, 10));
        select.showPopup();
        choices->setCurrentIndex(model->index(0, 0));
        QTest::keyClick(choices, Qt::Key_Down);
        QCOMPARE(choices->currentIndex(), hover);
        QTest::keyClick(choices, Qt::Key_Return);
        QTRY_VERIFY(!popup->isVisible());
        QCOMPARE(select.currentData().toInt(), 2);
        QCOMPARE(chosen.count(), 1);

        select.setEditable(true);
        select.setEditText("自定义状态");
        select.showPopup();
        QTest::keyClick(choices, Qt::Key_Escape);
        QTRY_VERIFY(!popup->isVisible());
        QCOMPARE(select.currentText(), QString("自定义状态"));
    }

    void filteredSelectUsesOrdinarySelectRows() {
        QWidget window;
        quesail::ui::applyTheme(&window);
        quesail::ui::Select select(&window);
        select.setGeometry(18, 18, 240, 32);
        select.setEditable(true);
        select.setInsertPolicy(QComboBox::NoInsert);
        select.addItems({QString{}, "utf8mb4_unicode_ci", "utf8mb4_bin", "latin1_swedish_ci"});
        select.enableTextFilter();
        window.resize(320, 260);
        window.show();
        window.activateWindow();
        select.showPopup();
        auto* full = select.view();
        QTRY_VERIFY(full->isVisible());
        const int rowHeight = full->sizeHintForRow(1);
        select.hidePopup();
        auto* input = select.lineEdit();
        input->setFocus();
        QTest::keyClicks(input, "UNICODE");
        auto* filtered = select.completer()->popup();
        QTRY_VERIFY(filtered->isVisible());
        QCOMPARE(filtered->model()->rowCount(), 1);
        QCOMPARE(filtered->sizeHintForRow(0), rowHeight);
        QCOMPARE(filtered->model()->index(0, 0).data().toString(), QString("utf8mb4_unicode_ci"));
        const auto filteredImage = filtered->grab().toImage();
        QCOMPARE(filteredImage.pixelColor(0, 0).alpha(), 0);
        QCOMPARE(filteredImage.pixelColor(filteredImage.width() / 2, 0), QColor(quesail::ui::popupBorder));
        QCOMPARE(filteredImage.pixelColor(filteredImage.width() / 2, filteredImage.height() - 4),
                 QColor(quesail::ui::popupFill));
        QTest::mouseClick(filtered->viewport(), Qt::LeftButton, Qt::NoModifier,
                          filtered->visualRect(filtered->model()->index(0, 0)).center());
        QCOMPARE(select.currentText(), QString("utf8mb4_unicode_ci"));
    }

    void queryContextSelectFitsNamesAndResizesAnOpenList() {
        QWidget window;
        auto *layout = new QHBoxLayout(&window);
        layout->setAlignment(Qt::AlignTop);
        quesail::ui::applyTheme(&window);
        auto *combo = new quesail::ui::ContextSelect(&window);
        combo->setEditable(true);
        combo->setNamesCopyable(true);
        combo->setMinimumWidth(130);
        combo->setMaximumWidth(300);
        layout->addWidget(combo);
        layout->addStretch();
        window.resize(650, 250);
        window.show();

        combo->addItem("information_schema");
        const auto textWidth = combo->lineEdit()->fontMetrics().horizontalAdvance(combo->currentText());
        QTRY_VERIFY(combo->lineEdit()->contentsRect().width() > textWidth);
        int requests = 0;
        combo->opening = [&requests] { ++requests; };
        combo->showPopup();
        auto *list = combo->findChild<QListView*>("contextPickerList");
        auto *search = combo->findChild<QLineEdit*>("contextPickerSearch");
        QVERIFY(list && search);
        QTRY_VERIFY(list->isVisible());
        QVERIFY(search->hasFocus());
        auto* popup = list->window();
        QVERIFY(popup->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
        QCOMPARE(list->frameShape(), QFrame::NoFrame);
        const auto surface = popup->grab().toImage();
        QCOMPARE(surface.pixelColor(0, 0).alpha(), 0);
        QCOMPARE(surface.pixelColor(surface.width() / 2, 0), QColor(quesail::ui::popupBorder));
        QCOMPARE(surface.pixelColor(surface.width() / 2, surface.height() - 4), QColor(quesail::ui::popupFill));
        const int cachedHeight = list->viewport()->height();
        const QString longName = "customer_billing_archive_for_reporting_2026";
        {
            const QSignalBlocker block(combo);
            for (int i = 0; i < 30; ++i)
                combo->addItem(longName + QString::number(i), longName + QString::number(i));
        }
        combo->refreshDisplay();
        QTRY_VERIFY(list->viewport()->height() > cachedHeight);
        QTRY_VERIFY(list->verticalScrollBar()->maximum() > 0);
        QVERIFY(list->viewport()->width() > list->fontMetrics().horizontalAdvance(longName));
        QCOMPARE(combo->currentText(), QString("information_schema"));
        QCOMPARE(requests, 1);
        const int loadedHeight = list->viewport()->height();
        combo->hidePopup();
        combo->showPopup();
        QTRY_COMPARE(list->viewport()->height(), loadedHeight);
        QCOMPARE(requests, 2);
        QSignalSpy activated(combo, QOverload<int>::of(&QComboBox::activated));
        QTest::keyClicks(search, longName.toUpper() + "23");
        QCOMPARE(list->model()->rowCount(), 1);
        QCOMPARE(combo->currentText(), QString("information_schema"));
        const auto copyRow = list->visualRect(list->model()->index(0, 0));
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(copyRow.right() - 12, copyRow.center().y()));
        QCOMPARE(QApplication::clipboard()->text(), longName + "23");
        QCOMPARE(activated.count(), 0);
        QVERIFY(list->isVisible());
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(!list->isVisible());
        QCOMPARE(combo->currentText(), longName + "23");
        QCOMPARE(activated.count(), 1);

        combo->showPopup();
        QCOMPARE(search->text(), QString());
        search->setText("no_matching_database");
        QCOMPARE(list->model()->rowCount(), 0);
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(search->isVisible());
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(!search->isVisible());
        QCOMPARE(combo->currentText(), longName + "23");
        QCOMPARE(activated.count(), 1);
    }
    void typedContextAndItemsWithoutDataKeepTheirDatabaseNames(){
        using namespace quesail;QTemporaryDir dir;ConnectionProfile pg;pg.id="owned-typed-context";pg.name="Owned context";pg.driver=DatabaseKind::PostgreSQL;pg.database="initial";pg.credentialSource=CredentialSource::Passwordless;ProfileStore(QDir(dir.path()).filePath("quesail.sqlite")).save({pg});
        MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        pane->connection->setCurrentIndex(pane->connection->findData(pg.id));pane->editor->setPlainText("SELECT owned_draft");
        QCOMPARE(pane->databaseContext->insertPolicy(),QComboBox::NoInsert);QCOMPARE(pane->schemaContext->insertPolicy(),QComboBox::NoInsert);
        auto* edit=pane->databaseContext->lineEdit();edit->setFocus();edit->selectAll();QTest::keyClicks(edit,"typed_database");QTest::keyClick(edit,Qt::Key_Return);
        QCOMPARE(pane->database,QString("typed_database"));
        pane->databaseContext->addItem("legacy_inserted_database");auto index=pane->databaseContext->count()-1;pane->databaseContext->setCurrentIndex(index);QMetaObject::invokeMethod(pane->databaseContext,"activated",Qt::DirectConnection,Q_ARG(int,index));
        QCOMPARE(pane->database,QString("legacy_inserted_database"));QCOMPARE(pane->databaseContext->currentData().toString(),QString("legacy_inserted_database"));
        pane->schemaContext->addItem("legacy_inserted_schema");index=pane->schemaContext->count()-1;pane->schemaContext->setCurrentIndex(index);QMetaObject::invokeMethod(pane->schemaContext,"activated",Qt::DirectConnection,Q_ARG(int,index));
        QCOMPARE(pane->schema,QString("legacy_inserted_schema"));QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));
        QCOMPARE(pane->sessionState().value("database").toString(),QString("legacy_inserted_database"));QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);
    }
    void executingQueryDisplaysAnalysisAndKeepsUnsupportedSqlUsable(){
        QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();QSignalSpy done(&window,&MainWindow::queryFinished);
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
        pane->editor->setPlainText("WITH q AS (SELECT 41 AS n) SELECT CASE WHEN n=41 THEN n+1 ELSE 0 END AS answer FROM q");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
        QCOMPARE(pane->model->index(0,0).data().toInt(),42);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
        QVERIFY(pane->analysis->toPlainText().contains("2 个语句 / 子查询节点"));QVERIFY(pane->analysis->toPlainText().contains("执行成功"));
        QCOMPARE(pane->resultTabs->tabText(pane->resultTabs->indexOf(pane->analysis)),QString("SQL 分析"));
        auto* analysis=pane->analysis;pane->editor->setPlainText("SELECT sum(1) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO OTHERS) AS answer");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);
        QCOMPARE(pane->model->index(0,0).data().toInt(),1);QCOMPARE(pane->analysis,analysis);
        pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
        pane->editor->setPlainText("WITH RECURSIVE q(n) AS(SELECT 1 UNION ALL SELECT n+1 FROM q WHERE n<3) SELECT MAX(n) AS answer FROM q");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);
        QCOMPARE(pane->model->index(0,0).data().toInt(),3);QCOMPARE(pane->analysis,analysis);
        pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
        pane->editor->setPlainText("PRAGMA schema_version");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);
        pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("PRAGMA · 结构已识别 · 执行成功"));
        pane->editor->setPlainText("ANALYZE");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),5,3000);
        pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("ANALYZE · 结构已识别 · 执行成功"));
        pane->editor->setPlainText("EXPLAIN QUERY PLAN SELECT 42");
        QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),6,3000);
        pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("本地未能解析 · 执行成功"));
        pane->resultTabs->setCurrentWidget(analysis);QCOMPARE(pane->resultTabs->currentWidget(),analysis);
    }
    void queryEntrypointsCarryTreeContextAndSelectorsPreserveDrafts(){
        using namespace quesail;QTemporaryDir dir;ConnectionProfile pg;pg.id="owned-context-pg";pg.name="Owned PG";pg.driver=DatabaseKind::PostgreSQL;pg.database="initial_db";pg.credentialSource=CredentialSource::Passwordless;ProfileStore(QDir(dir.path()).filePath("quesail.sqlite")).save({pg});
        {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");QTreeWidgetItem* root=nullptr;for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==pg.id)root=tree->topLevelItem(i);QVERIFY(root);root->setData(0,Qt::UserRole+3,true);
        auto* selected=new QTreeWidgetItem(root,{"owned_column"});CatalogNode n;n.kind="column";n.database="owned_db";n.schema="Odd Schema";selected->setData(0,Qt::UserRole,pg.id);selected->setData(0,Qt::UserRole+2,QVariant::fromValue(n));tree->setCurrentItem(selected);
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        auto initialCount=tabs->count();
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);
        QCOMPARE(tabs->count(),initialCount+1);
        auto* newPane=dynamic_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(newPane);QCOMPARE(newPane->profileId,pg.id);QCOMPARE(newPane->database,QString("owned_db"));
        QCOMPARE(newPane->schema,QString("Odd Schema"));QVERIFY(newPane->schemaContext->isEnabled());
        auto *connections = newPane->connection;
        QCOMPARE(connections->currentData().toString(), pg.id);
        QCOMPARE(connections->itemIcon(connections->currentIndex()).pixmap(16, 16).toImage(),
                 quesail::ui::connectionListIcon(DatabaseKind::PostgreSQL).pixmap(16, 16).toImage());
        const auto demoIndex = connections->findData("sqlite-fixture");
        QVERIFY(demoIndex >= 0);
        QCOMPARE(connections->itemIcon(demoIndex).pixmap(16, 16).toImage(),
                 quesail::ui::connectionListIcon(DatabaseKind::SQLite).pixmap(16, 16).toImage());
        QTest::mouseClick(window.findChild<QToolButton*>("browse_queries"),Qt::LeftButton);
        QCOMPARE(tabs->count(),initialCount+2);
        auto* library=dynamic_cast<WorkspacePane*>(tabs->currentWidget());QVERIFY(library);
        QCOMPARE(library->objectName(),QString("queryLibrary"));QCOMPARE(library->profileId,pg.id);
        QCOMPARE(library->database,QString("owned_db"));QCOMPARE(library->sessionState()["schema"].toString(),QString("Odd Schema"));
        auto count=tabs->count();window.findChild<QAction*>("menuNewQuery")->trigger();QCOMPARE(tabs->count(),count+1);auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());pane->editor->setPlainText("SELECT owned_draft");pane->databaseContext->setEditText("other_db");QMetaObject::invokeMethod(pane->databaseContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->database,QString("other_db"));QVERIFY(pane->schema.isEmpty());pane->schemaContext->setEditText("other_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->schema,QString("other_schema"));
        const auto session=pane->sessionId;pane->transactionState=TransactionState::Active;QTimer cancelPrompt;cancelPrompt.setInterval(10);connect(&cancelPrompt,&QTimer::timeout,&window,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<quesail::ui::MessageDialog*>(widget);message && message->isVisible()){message->reject();}});cancelPrompt.start();pane->schemaContext->setEditText("cancelled_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->schema,QString("other_schema"));QCOMPARE(pane->schemaContext->currentText(),QString("other_schema"));QCOMPARE(pane->sessionId,session);pane->transactionState=TransactionState::Idle;cancelPrompt.stop();
        pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));QVERIFY(!pane->databaseContext->isEnabled());QVERIFY(!pane->schemaContext->isEnabled());QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));pane->connection->setCurrentIndex(pane->connection->findData(pg.id));QCOMPARE(pane->database,QString("initial_db"));QVERIFY(pane->schema.isEmpty());pane->schemaContext->setEditText("persisted_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);window.close();}
        MainWindow restored(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<QueryPane*>(restored.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->schema,QString("persisted_schema"));QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));QCOMPARE(restored.findChild<QueryService*>()->sessionCount(),0);
    }
    void databaseTreeAndToolbarShareQueriesAndSnippetGroups() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto store = localStorePath(directory.path());
        ConnectionProfile profile;
        profile.id = "unified-library";
        profile.name = "Unified Library";
        profile.driver = DatabaseKind::MySQL;
        profile.database = "owned_db";
        ProfileStore(store).save({profile});
        updateQuerySnippets(store, [&](auto& library) {
            library.groups.push_back({"reporting", profile.id, profile.database, {}, "报表"});
            library.snippets.push_back({"fragment", profile.id, profile.database, "reporting",
                                        "Shared", "Active users only", "WHERE active = 1", false});
        });
        const QDir files(queryLibraryDirectory(directory.path(), profile.id, profile.database, {}));
        QVERIFY(files.mkpath("."));
        const auto file = files.filePath("Shared.sql");
        writeScriptDocument({}, file, "SELECT 42");

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* navigation = window.findChild<NavigationPane*>("navigationPane");
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(navigation && tree && tabs);
        auto* connection = navigation->connectionItem(profile.id);
        QVERIFY(connection);
        CatalogNode catalog;
        catalog.kind = "database";
        catalog.name = catalog.database = profile.database;
        auto* database = new QTreeWidgetItem(connection, {profile.database});
        database->setData(0, Qt::UserRole, profile.id);
        database->setData(0, Qt::UserRole + 2, QVariant::fromValue(catalog));
        database->setData(0, Qt::UserRole + 3, true);
        connection->setData(0, Qt::UserRole + 3, true);
        navigation->setSnippetLibrary(loadQuerySnippets(store));
        auto* root = database->child(0);
        QVERIFY(root);
        QCOMPARE(root->text(0), QString("查询库"));
        QCOMPARE(root->childCount(), 2);
        QCOMPARE(root->child(0)->text(0), QString("报表"));
        QCOMPARE(root->child(1)->data(0, Qt::UserRole + 2).value<CatalogNode>().kind, QString("queryLibraryFile"));
        QCOMPARE(root->child(1)->text(0), QString("Shared"));

        tree->setCurrentItem(database);
        window.findChild<QToolButton*>("browse_queries")->click();
        auto* pane = tabs->currentWidget();
        QCOMPARE(pane->objectName(), QString("queryLibrary"));
        const auto tabCount = tabs->count();
        emit tree->itemDoubleClicked(root, 0);
        QCOMPARE(tabs->currentWidget(), pane);
        QCOMPARE(tabs->count(), tabCount);

        auto* grid = pane->findChild<QTableView*>("savedQueriesGrid");
        auto* type = pane->findChild<QComboBox*>("queryLibraryType");
        auto* groups = pane->findChild<QComboBox*>("queryLibraryGroup");
        auto* search = pane->findChild<QLineEdit*>("queryLibrarySearch");
        QVERIFY(grid && type && groups && search);
        QCOMPARE(grid->model()->rowCount(), 2);
        QCOMPARE(grid->model()->index(0, 0).data().toString(), QString("Shared"));
        QCOMPARE(grid->model()->index(1, 0).data().toString(), QString("Shared"));
        QCOMPARE(grid->model()->index(0, 1).data().toString(), QString("SQL 文件"));
        QCOMPARE(grid->model()->index(1, 1).data().toString(), QString("查询片段"));
        search->setText("Active users");
        QCOMPARE(grid->model()->rowCount(), 1);
        search->clear();

        type->setCurrentText("SQL 文件");
        QCOMPARE(grid->model()->rowCount(), 1);
        auto* move = pane->findChild<QToolButton*>("moveSavedQuery");
        QVERIFY(move && move->isEnabled());
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (auto* picker = dialog->findChild<QComboBox*>("moveQueryGroup")) {
                picker->setCurrentIndex(picker->findData("reporting"));
                dialog->accept();
            } else dialog->reject();
        });
        move->click();
        QCOMPARE(grid->model()->index(0, 2).data().toString(), QString("报表"));
        const auto stored = loadQuerySnippets(store);
        QCOMPARE(stored.files.size(), 1);
        QCOMPARE(stored.files.front().fileName, QString("Shared.sql"));
        QCOMPARE(stored.files.front().groupId, QString("reporting"));

        type->setCurrentIndex(0);
        groups->setCurrentIndex(groups->findData("reporting"));
        QCOMPARE(grid->model()->rowCount(), 2);
        QCOMPARE(readScriptDocument(file).text, QString("SELECT 42"));
        const auto expanded = expandStoredQuerySnippets(store, profile.id, profile.database,
                                                         "{{query: Shared}} {{snippet: Shared}}");
        QVERIFY(expanded.contains("SELECT 42"));
        QVERIFY(expanded.contains("WHERE active = 1"));

        const QString longSql = "SELECT 42 AS answer\nFROM example\nWHERE active = 1;\n" +
            QString("-- Preview sample\n").repeated(1000);
        writeScriptDocument(readScriptDocument(file), file, longSql);
        auto* card = pane->findChild<QFrame*>("querySqlPreview");
        QVERIFY(card);
        auto* sql = card->findChild<SqlReadOnlyView*>("querySqlPreviewEditor");
        auto* copy = card->findChild<QToolButton*>("copyQueryPreview");
        QVERIFY(sql && copy);
        const auto previewColumn = grid->model()->columnCount() - 1;
        const auto cell = grid->visualRect(grid->model()->index(0, previewColumn));
        QVERIFY(grid->viewport()->rect().contains(cell.center()));
        QTest::mouseMove(grid->viewport(), cell.center());
        QTRY_VERIFY(card->isVisible());
        QTRY_VERIFY(sql->toPlainText().startsWith("SELECT 42 AS answer"));
        QVERIFY(sql->toPlainText().size() < longSql.size());
        QVERIFY(!sql->document()->firstBlock().layout()->formats().isEmpty());
        QVERIFY(sql->isReadOnly());
        QTest::mouseMove(sql->viewport(), sql->viewport()->rect().center());
        QTest::qWait(320);
        QVERIFY(card->isVisible());
        QVERIFY(copy->isEnabled());
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(QApplication::clipboard()->text(), longSql);
        const auto preview = qEnvironmentVariable("QUESAIL_QUERY_LIBRARY_PREVIEW_PATH");
        if (!preview.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(window.grab().save(preview));
        }
        search->setText("Active users");
        QVERIFY(!card->isVisible());
        const auto snippetCell = grid->visualRect(grid->model()->index(0, previewColumn));
        QTest::mouseMove(grid->viewport(), QPoint(8, snippetCell.center().y()));
        QTest::mouseMove(grid->viewport(), snippetCell.center());
        QTRY_VERIFY(card->isVisible());
        QCOMPARE(sql->toPlainText(), QString("WHERE active = 1"));
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(QApplication::clipboard()->text(), QString("WHERE active = 1"));
        QCOMPARE(tabs->count(), tabCount);
        QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);

        updateQuerySnippets(store, [](auto &library) { library.groups.front().name = "Updated reports"; });
        auto *reporting = navigation->findCatalogItem(profile.id, [](const auto &node) {
            return node.kind == "snippetGroup" && node.key == "reporting";
        });
        QVERIFY(reporting);
        tree->setCurrentItem(reporting);
        reporting->setExpanded(true);
        navigation->expandCatalog(reporting, true);
        auto *refreshed = tree->currentItem();
        QVERIFY(refreshed && refreshed->isExpanded());
        QCOMPARE(refreshed->text(0), QString("Updated reports"));
    }

    void queryLibraryStoresSqlWithoutExecutingIt() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* query = dynamic_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(query);
        const QString sql = "SELECT 42 AS owned_query";
        query->editor->setPlainText(sql);
        QTimer::singleShot(0, &window, [&window] {
            for (auto* prompt : window.findChildren<QInputDialog*>()) {
                prompt->setTextValue("Owned saved query");
                prompt->accept();
            }
        });
        window.findChild<QAction*>("menuSaveQueryInLibrary")->trigger();
        QVERIFY(!query->script.path.isEmpty());
        QCOMPARE(quesail::readScriptDocument(query->script.path).text, sql);
        window.findChild<QToolButton*>("browse_queries")->click();
        auto* library = tabs->currentWidget();
        QCOMPARE(library->objectName(), QString("queryLibrary"));
        for (const auto* name : {"openSavedQuery", "newLibraryQuery", "importSavedQuery",
                                  "renameSavedQuery", "removeSavedQuery"}) {
            const auto* button = library->findChild<QToolButton*>(name);
            QVERIFY2(button && !button->icon().isNull(), name);
        }
        auto* grid = library->findChild<QTableView*>("savedQueriesGrid");
        QCOMPARE(grid->model()->rowCount(), 1);
        grid->setCurrentIndex(grid->model()->index(0, 0));
        library->findChild<QToolButton*>("openSavedQuery")->click();
        QCOMPARE(tabs->currentWidget(), query);
        tabs->setCurrentWidget(library);
        auto* create = library->findChild<QToolButton*>("newLibraryQuery");
        const auto workspaceCount = tabs->count();
        const QString newName = "Z New library statement";
        const auto savedPath = QFileInfo(query->script.path).absoluteDir().filePath(newName + ".sql");
        const QString newSql = "SELECT 7 AS n;\nSELECT 8 AS m;";
        bool cancelled = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = library->findChild<QDialog*>("newLibraryQueryDialog");
            if (!dialog) {
                if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject();
                return;
            }
            dialog->findChild<QLineEdit*>("newLibraryQueryName")->setText(newName);
            dialog->findChild<SqlEditor*>("newLibraryQuerySql")->setPlainText(newSql);
            cancelled = true;
            dialog->reject();
        });
        create->click();
        QVERIFY(cancelled);
        QCOMPARE(tabs->count(), workspaceCount);
        QCOMPARE(grid->model()->rowCount(), 1);
        QVERIFY(!QFileInfo::exists(savedPath));

        library->findChild<QLineEdit*>()->setText("Owned saved query");
        bool keptDraft = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = library->findChild<QDialog*>("newLibraryQueryDialog");
            if (!dialog) {
                if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject();
                return;
            }
            auto* name = dialog->findChild<QLineEdit*>("newLibraryQueryName");
            auto* editor = dialog->findChild<SqlEditor*>("newLibraryQuerySql");
            auto* save = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save);
            name->setText("Owned saved query");
            editor->setPlainText(newSql);
            save->click();
            keptDraft = dialog->isVisible() && editor->toPlainText() == newSql &&
                dialog->findChild<QLabel*>("newLibraryQueryError")->text().contains("同名");
            if (keptDraft) {
                name->setText(newName + ".sql");
                save->click();
            }
            if (dialog->isVisible()) dialog->reject();
        });
        create->click();
        QVERIFY(keptDraft);
        QCOMPARE(tabs->currentWidget(), library);
        QCOMPARE(tabs->count(), workspaceCount);
        QCOMPARE(grid->model()->rowCount(), 2);
        QCOMPARE(grid->currentIndex().siblingAtColumn(0).data().toString(), newName);
        QCOMPARE(quesail::readScriptDocument(savedPath).text, newSql);
        QCOMPARE(quesail::readScriptDocument(query->script.path).text, sql);
        library->findChild<QToolButton*>("openSavedQuery")->click();
        QCOMPARE(tabs->count(), workspaceCount + 1);
        auto* opened = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(opened);
        QTRY_COMPARE(opened->editor->toPlainText(), newSql);
        QCOMPARE(opened->profileId, query->profileId);
        QCOMPARE(window.findChild<quesail::QueryService*>()->sessionCount(), 0);
    }
    void automationWritesAnIndependentSQLiteCopy() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir root(dir.path());
        QVERIFY(root.mkdir("backups"));
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = window.findChild<QDialog*>("quickAutomationDialog");
            if (!dialog) return;
            dialog->findChild<QLineEdit*>("automationBackupFolder")->setText(root.filePath("backups"));
            for (auto* button : dialog->findChildren<QPushButton*>())
                if (button->text() == "保存并运行一次") { button->click(); return; }
            dialog->reject();
        });
        window.findChild<QToolButton*>("openAutomation")->click();
        QDir backups(root.filePath("backups"));
        QTRY_COMPARE_WITH_TIMEOUT(backups.entryList({"*.sqlite"}, QDir::Files).size(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(quesail::LocalStore(quesail::localStorePath(dir.path()))
            .document("quick-backup-schedule").value_or(QByteArray{}).contains("lastFinished"), 5000);
        quesail::ConnectionProfile copy;
        copy.database = backups.filePath(backups.entryList({"*.sqlite"}, QDir::Files).first());
        copy.readOnly = true;
        auto db = quesail::connectDatabase(copy);
        const auto check = db->execute("SELECT COUNT(*) FROM orders", {}, quesail::cancellation());
        QVERIFY2(check.error.isEmpty(), qPrintable(check.error));
        QVERIFY(check.rows.value(0).value(0).toLongLong() > 0);
    }
    void biUsesTheCurrentCachedQueryResult() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto* pane = dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
        QVERIFY(pane);
        pane->editor->setPlainText("SELECT 'owned item' AS category, 7 AS amount");
        QSignalSpy result(&window, &MainWindow::queryFinished);
        pane->run->click();
        QTRY_COMPARE_WITH_TIMEOUT(result.count(), 1, 3000);
        window.findChild<QToolButton*>("openBi")->click();
        auto* chart = window.findChild<QDialog*>("quickBiDialog");
        QVERIFY(chart && chart->isVisible());
        QCOMPARE(chart->findChild<QComboBox*>("biMetric")->currentText(), QString("amount"));
        QVERIFY(chart->findChild<QWidget*>("quickResultChart"));
        chart->close();
    }
    void quickEntryOpensAnUnloadedFolderUnlessTheUserSwitchesTabs() {
        for (const bool switchToQuery : {false, true}) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            MainWindow window(withSqliteFixture(dir.path()));
            window.show();
            auto* toolbar = window.findChild<quesail::ui::QuickEntryBar*>("globalToolbar");
            QVERIFY(toolbar);
            auto* tableButton = toolbar->findChild<QToolButton*>("browse_tables");
            auto* modelButton = toolbar->findChild<QToolButton*>("openModels");
            QVERIFY(tableButton && modelButton && modelButton->menu());
            const QList<QAction*> modelActions{
                window.findChild<QAction*>("menuNewErModel"),
                window.findChild<QAction*>("menuOpenErModel"),
                window.findChild<QAction*>("menuReverseErModel")};
            QCOMPARE(modelButton->menu()->actions(), modelActions);
            QCOMPARE(modelButton->menu()->objectName(), QString("toolbarPopup"));
            QVERIFY(!modelButton->icon().pixmap(24, 24).isNull());
            for (auto* action : modelActions)
                QVERIFY(action->isIconVisibleInMenu() && !action->icon().pixmap(16, 16).isNull());
            const auto* fileAction = window.findChild<QAction*>("menuOpenSql");
            QVERIFY(fileAction && fileAction->isIconVisibleInMenu() && !fileAction->icon().pixmap(16, 16).isNull());
            auto* tree = window.findChild<QTreeWidget*>("connectionTree");
            auto* tabs = window.findChild<QTabWidget*>("queryTabs");
            auto* root = tree->topLevelItem(0);
            root->setExpanded(true);
            QTRY_COMPARE(root->childCount(), 1);
            auto* database = root->child(0);
            QCOMPARE(database->childCount(), 0);
            tree->setCurrentItem(database);

            QVERIFY(!tableButton->property("categorySelected").toBool());
            QTest::mouseClick(tableButton, Qt::LeftButton);
            auto* query = tabs->currentWidget();
            if (switchToQuery) {
                QTest::mouseClick(window.findChild<QToolButton*>("browse_queries"), Qt::LeftButton);
                QVERIFY(tabs->currentWidget() != query);
                query = tabs->currentWidget();
            }
            QTRY_VERIFY(database->childCount() > 0);
            if (switchToQuery) {
                QCOMPARE(tabs->currentWidget(), query);
                QCOMPARE(tabs->count(), 2);
            } else {
                auto* objects = dynamic_cast<ObjectsPane*>(tabs->currentWidget());
                QVERIFY(objects);
                QCOMPARE(objects->folder.kind, QString("tables"));
                QCOMPARE(tree->currentItem()->parent(), database);
                QVERIFY(tableButton->property("categorySelected").toBool());
            }
        }
    }
    void restoringObjectTabsDoesNotOverwritePreviousTableDraftTitle(){
        QTemporaryDir dir;QStringList titles;
        {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* db=root->child(0);db->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(db->childCount(),5,3000);tree->setCurrentItem(db);window.findChild<QAction*>("menuNewTable")->trigger();auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(dynamic_cast<TablePane*>(tabs->currentWidget()));tabs->setTabText(tabs->currentIndex(),"owned table draft title");auto* folder=db->child(0);QMetaObject::invokeMethod(tree,"itemDoubleClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,folder),Q_ARG(int,0));QVERIFY(dynamic_cast<ObjectsPane*>(tabs->currentWidget()));QTRY_VERIFY_WITH_TIMEOUT(!window.findChild<quesail::QueryService*>()->busy(),3000);for(int i=0;i<tabs->count();++i)titles<<tabs->tabText(i);QVERIFY(window.close());}
        MainWindow restored(withSqliteFixture(dir.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");QCOMPARE(tabs->count(),titles.size());for(int i=0;i<tabs->count();++i)QCOMPARE(tabs->tabText(i),titles[i]);QVERIFY(dynamic_cast<TablePane*>(tabs->widget(1)));
    }
    void databaseErrorsRemainVisibleWithoutBlockingNewQuery() {
        QTemporaryDir dir;
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto* service = window.findChild<quesail::QueryService*>();
        quesail::QueryOutcome localError;
        localError.sessionId = QuerySessionController::createLocalResultSessionId();
        localError.result.error = "owned Redis workspace failure";
        service->completed(localError);
        QVERIFY(!window.findChild<QDialog*>("databaseErrorDialog"));

        quesail::QueryOutcome error;
        error.result.error = "owned catalog failure\nSQLSTATE: XX000\nHint: <plain text>";
        service->completed(error);
        auto* dialog = window.findChild<QDialog*>("databaseErrorDialog");
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!dialog->isModal());
        auto* details = dialog->findChild<QPlainTextEdit*>("databaseErrorDetails");
        QVERIFY(details && details->isVisible() && details->isReadOnly());
        QCOMPARE(details->toPlainText(), error.result.error);

        error.result.error = "new owned error detail\nsecond line";
        service->completed(error);
        QCOMPARE(window.findChildren<QDialog*>("databaseErrorDialog").size(), 1);
        QCOMPARE(details->toPlainText(), error.result.error);
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        const auto count = tabs->count();
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"), Qt::LeftButton);
        QCOMPARE(tabs->count(), count + 1);
        QVERIFY(dialog->isVisible());
        dialog->accept();
    }
    void rightClickMenusStartAfterMouseReleaseAndDoNotBlockOtherControls() {
        class ProbeTree : public quesail::ui::ObjectTree {
        public:
            bool inRelease = false;
        protected:
            void mouseReleaseEvent(QMouseEvent* event) override {
                inRelease = true;
                ObjectTree::mouseReleaseEvent(event);
                inRelease = false;
            }
        };
        QWidget window;
        QVBoxLayout layout(&window);
        ProbeTree tree;
        tree.setColumnCount(1);
        const auto* item = new QTreeWidgetItem(&tree,{"owned"});
        tree.setContextMenuPolicy(Qt::CustomContextMenu);
        QPushButton button("Query");
        layout.addWidget(&tree);
        layout.addWidget(&button);
        window.show();
        QSignalSpy clicked(&button,&QPushButton::clicked);
        int menus = 0;
        connect(&tree,&QWidget::customContextMenuRequested,&tree,[&](QPoint point) {
            QVERIFY(!tree.inRelease);
            QMenu menu;
            menu.addAction("owned");
            QTimer::singleShot(10,&menu,&QMenu::close);
            menu.exec(tree.viewport()->mapToGlobal(point));
            ++menus;
        });

        const auto row = tree.viewport()->mapTo(&window,tree.visualItemRect(item).center());
        for (int i = 0; i < 3; ++i) {
            QTest::mouseClick(window.windowHandle(),Qt::RightButton,Qt::NoModifier,row);
            QTRY_COMPARE(menus,i+1);
            QCoreApplication::processEvents();
            QCOMPARE(menus,i+1);
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                              button.mapTo(&window,button.rect().center()));
            QCOMPARE(clicked.count(),i+1);
        }
    }
    void objectGridRightClickQueuesOneContextMenu() {
        quesail::ui::ObjectGrid grid;
        QStandardItemModel model(1,1);
        grid.setModel(&model);
        grid.setContextMenuPolicy(Qt::CustomContextMenu);
        grid.show();
        const auto cell = grid.viewport()->mapTo(&grid,grid.visualRect(model.index(0,0)).center());
        QSignalSpy menuRequests(&grid,&QWidget::customContextMenuRequested);
        QTest::mouseClick(grid.windowHandle(),Qt::RightButton,Qt::NoModifier,cell);
        QTRY_COMPARE(menuRequests.size(),1);
        QCoreApplication::processEvents();
        QCOMPARE(menuRequests.size(),1);
    }
    void sqlLineCommandsRespectSelectionBoundaryUndoAndReadOnly(){
        SqlEditor editor;editor.setPlainText("SELECT 中文;\n  FROM owned;\nWHERE id=1;");auto cursor=editor.textCursor();cursor.setPosition(0);cursor.setPosition(QString("SELECT 中文;\n  FROM owned;\n").size(),QTextCursor::KeepAnchor);editor.setTextCursor(cursor);
        QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("    SELECT 中文;\n      FROM owned;\nWHERE id=1;"));editor.undo();QCOMPARE(editor.toPlainText(),QString("SELECT 中文;\n  FROM owned;\nWHERE id=1;"));
        cursor.setPosition(0);cursor.setPosition(QString("SELECT 中文;\n  FROM owned;\n").size(),QTextCursor::KeepAnchor);editor.setTextCursor(cursor);editor.toggleLineComment();QCOMPARE(editor.toPlainText(),QString("-- SELECT 中文;\n  -- FROM owned;\nWHERE id=1;"));editor.toggleLineComment();QCOMPARE(editor.toPlainText(),QString("SELECT 中文;\n  FROM owned;\nWHERE id=1;"));editor.undo();QVERIFY(editor.toPlainText().startsWith("-- SELECT"));editor.undo();QVERIFY(editor.toPlainText().startsWith("SELECT"));
        editor.setPlainText("\tfirst\n  second\n\nthird");cursor=editor.textCursor();cursor.setPosition(16);cursor.setPosition(0,QTextCursor::KeepAnchor);editor.setTextCursor(cursor);editor.indentLines(true);QCOMPARE(editor.toPlainText(),QString("first\nsecond\n\nthird"));QVERIFY(editor.textCursor().position()<editor.textCursor().anchor());editor.undo();QCOMPARE(editor.toPlainText(),QString("\tfirst\n  second\n\nthird"));
        editor.setPlainText("    SELECT 1");cursor=editor.textCursor();cursor.setPosition(7);editor.setTextCursor(cursor);QTest::keyClick(&editor,Qt::Key_Backtab);QCOMPARE(editor.toPlainText(),QString("SELECT 1"));QCOMPARE(editor.textCursor().position(),3);editor.undo();
        editor.setReadOnly(true);const auto original=editor.toPlainText();QTest::keyClick(&editor,Qt::Key_Tab);QTest::keyClick(&editor,Qt::Key_Backtab);editor.indentLines();editor.toggleLineComment();QCOMPARE(editor.toPlainText(),original);
    }
    void sqlGoToLineUsesDocumentBoundsWithoutEditing(){
        SqlEditor editor;editor.show();editor.setPlainText("SELECT 1;\nSELECT 2;\nSELECT 3;");bool checked=false;QTimer::singleShot(20,&editor,[&]{auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());QVERIFY(dialog);QCOMPARE(dialog->intMaximum(),3);dialog->setIntValue(3);checked=true;dialog->accept();});editor.goToLine();QVERIFY(checked);QCOMPARE(editor.textCursor().blockNumber(),2);QCOMPARE(editor.textCursor().positionInBlock(),0);QCOMPARE(editor.toPlainText(),QString("SELECT 1;\nSELECT 2;\nSELECT 3;"));
    }
    void sqlFindReplaceWrapsHonorsIdentifiersAndUndoesAsOneEdit(){
        SqlEditor editor;editor.show();editor.setPlainText("foo Foo foo_bar $foo foo$\nfoo");editor.moveCursor(QTextCursor::Start);editor.showFind(true);
        auto* find=editor.findChild<QLineEdit*>("sqlFindText");auto* replacement=editor.findChild<QLineEdit*>("sqlReplaceText");auto* whole=editor.findChild<QCheckBox*>("sqlFindWord");QVERIFY(find && replacement && whole);
        find->setText("foo");whole->setChecked(true);QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectionStart(),0);QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectedText(),QString("Foo"));QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectionStart(),26);QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectionStart(),0);QVERIFY(editor.findNext(true));QCOMPARE(editor.textCursor().selectionStart(),26);
        replacement->setText("\\1$literal");editor.replaceAll();QCOMPARE(editor.toPlainText(),QString("\\1$literal \\1$literal foo_bar $foo foo$\n\\1$literal"));editor.undo();QCOMPARE(editor.toPlainText(),QString("foo Foo foo_bar $foo foo$\nfoo"));
        editor.findChild<QCheckBox*>("sqlFindCase")->setChecked(true);editor.moveCursor(QTextCursor::Start);editor.findNext();replacement->setText("done");editor.replaceCurrent();QVERIFY(editor.toPlainText().startsWith("done Foo"));editor.undo();QVERIFY(editor.toPlainText().startsWith("foo Foo"));
        editor.setReadOnly(true);editor.replaceAll();QVERIFY(editor.toPlainText().startsWith("foo Foo"));editor.hide();QVERIFY(!editor.findChild<QDialog*>("sqlFindDialog")->isVisible());
    }
    void sqlReplaceAllRefusesOversizedChangesWithoutPartialEdits(){
        SqlEditor editor;editor.show();editor.setPlainText(QString("z ").repeated(100001));editor.showFind(true);auto* find=editor.findChild<QLineEdit*>("sqlFindText");auto* replacement=editor.findChild<QLineEdit*>("sqlReplaceText");find->setText("z");replacement->setText("x");const auto original=editor.toPlainText();editor.replaceAll();QCOMPARE(editor.toPlainText(),original);QVERIFY(editor.findChild<QLabel*>("sqlFindStatus")->text().contains("100000"));
        editor.setPlainText(QString("z ").repeated(100));replacement->setText(QString(65536,QChar('x')));const auto small=editor.toPlainText();editor.replaceAll();QCOMPARE(editor.toPlainText(),small);QVERIFY(editor.findChild<QLabel*>("sqlFindStatus")->text().contains("4 MiB"));
        replacement->clear();editor.replaceAll();QCOMPARE(editor.toPlainText(),QString(100,QChar(' ')));editor.undo();QCOMPARE(editor.toPlainText(),small);
    }
    void findMenuTargetsCurrentSqlTabAndHidesOnTabChange(){
        QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* original=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(original);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* current=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(current && current!=original);current->editor->setPlainText("SELECT owned_token");current->editor->moveCursor(QTextCursor::Start);window.findChild<QAction*>("menuFindSql")->trigger();auto* dialog=current->editor->findChild<QDialog*>("sqlFindDialog");QVERIFY(dialog && dialog->isVisible());QVERIFY(!original->editor->findChild<QDialog*>("sqlFindDialog"));dialog->findChild<QLineEdit*>("sqlFindText")->setText("owned_token");current->editor->findNext();QCOMPARE(current->editor->textCursor().selectedText(),QString("owned_token"));tabs->setCurrentWidget(original);QVERIFY(!dialog->isVisible());
    }
    void resultCellInspectionWaitsForMouseRelease() {
        QWidget window;
        QVBoxLayout layout(&window);
        quesail::ui::ObjectGrid grid;
        layout.addWidget(&grid);
        ResultModel model;
        quesail::QueryResult result;
        result.columns = {"owned"};
        result.rows = {{1}};
        model.setResult(result);
        grid.setModel(&model);
        quesail::ui::configureResultGrid(&grid);
        window.show();
        checkDialogAfterMouseRelease(grid.viewport(),grid.visualRect(model.index(0,0)).center(),
                                     "resultCellDialog");
    }

    void resultGridsInspectJsonAndCopyEmptyNullBinaryAndHeaders(){
        quesail::ui::ObjectGrid grid;ResultModel model;grid.setModel(&model);quesail::ui::configureResultGrid(&grid);quesail::QueryResult result;result.columns={"first","second"};result.columnTypes={"TEXT","BLOB"};result.rows={{QString(""),QVariant{}},{QString("a\tb"),QByteArray::fromHex("00ff")}};model.setResult(result);grid.selectAll();
        QCOMPARE(quesail::ui::resultSelectionText(&grid),QString("\tNULL\n\"a\tb\"\t00ff"));QCOMPARE(quesail::ui::resultSelectionText(&grid,true),QString("first\tsecond\n\tNULL\n\"a\tb\"\t00ff"));QCOMPARE(model.headerData(0,Qt::Horizontal,Qt::DisplayRole).toString(),QString("first\nTEXT"));
        grid.horizontalHeader()->moveSection(0,1);QCOMPARE(quesail::ui::resultSelectionText(&grid,true),QString("second\tfirst\nNULL\t\n00ff\t\"a\tb\""));grid.horizontalHeader()->moveSection(0,1);
        result.rows={{QString("{\"owned\": 1}"),QVariant{}}};model.setResult(result);grid.show();bool inspected=false;
        QTimer::singleShot(20,&grid,[&]{auto* dialog=grid.findChild<QDialog*>("resultCellDialog");if(!dialog)return;auto* text=dialog->findChild<QPlainTextEdit*>("resultCellText");QVERIFY(text && text->isReadOnly());QVERIFY(dialog->findChild<QPlainTextEdit*>("resultCellJson")->toPlainText().contains("owned"));inspected=true;dialog->reject();});
        grid.doubleClicked(model.index(0,0));QVERIFY(inspected);
        grid.setCurrentIndex(model.index(0,0));bool contextOpened=false;QTimer::singleShot(20,&grid,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;QStringList labels;for(auto* action:menu->actions())labels<<action->text();QVERIFY(labels.contains("复制并包含列名"));contextOpened=true;menu->close();});QTest::keyClick(&grid,Qt::Key_F10,Qt::ShiftModifier);QVERIFY(contextOpened);
        result.columns={"bounded"};result.columnTypes.clear();result.rows.clear();for(int i=0;i<10001;++i)result.rows<<QVector<QVariant>{i};model.setResult(result);grid.selectAll();QVERIFY_THROWS_EXCEPTION(std::runtime_error,quesail::ui::resultSelectionText(&grid));
    }

    void queryResultFiltersAndSortsLocalRows() {
        using Op = ResultModel::FilterOperator;
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        pane.show();
        auto* filter = pane.findChild<QToolButton*>("queryResultFilter");
        auto* sort = pane.findChild<QToolButton*>("queryResultSort");
        auto* count = pane.findChild<QLabel*>("queryFilteredResultCount");
        QVERIFY(filter && sort && count);
        QVERIFY(!filter->isEnabled());
        const auto huge = std::numeric_limits<quint64>::max();
        quesail::QueryResult result;
        result.columns = {"id", "name", "name"};
        result.columnTypes = {"INT", "TEXT", "TEXT"};
        result.rows = {{QVariant::fromValue(huge), "group", "delta"},
                       {9.5, "group", "BETA"},
                       {qulonglong(9007199254740993ULL), "OTHER", "gamma"},
                       {9.5, "Group", "alpha"},
                       {-10, "group", "epsilon"},
                       {9007199254740992.0, "other", "gamma"},
                       {QVariant{}, "group", "null id"}};
        pane.model->setResult(result);
        QVERIFY(filter->isEnabled() && sort->isEnabled());
        pane.table->horizontalHeader()->sectionClicked(0);
        QCOMPARE(pane.model->displayedResult().rows.value(0).value(0).toInt(), -10);
        QCOMPARE(pane.model->displayedResult().rows.value(4).value(0).toULongLong(), 9007199254740993ULL);
        QCOMPARE(pane.model->displayedResult().rows.value(5).value(0).toULongLong(), huge);
        QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());
        pane.table->horizontalHeader()->sectionClicked(0);
        QCOMPARE(pane.model->displayedResult().rows.front().value(0).toULongLong(), huge);
        QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());
        pane.model->setSortColumn(0, Qt::AscendingOrder);
        pane.model->setSortColumn(2, Qt::AscendingOrder, true);
        QCOMPARE(pane.model->displayedResult().rows[1][2].toString(), QString("alpha"));

        bool applied = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("queryResultFilterDialog");
            if (!dialog) return;
            auto* columns = dialog->findChild<QComboBox*>("queryResultFilterColumn");
            auto* operation = dialog->findChild<QComboBox*>("queryResultFilterOperator");
            auto* value = dialog->findChild<QLineEdit*>("queryResultFilterValue");
            auto* apply = dialog->findChild<QPushButton*>("applyQueryResultFilter");
            if (!columns || !operation || !value || !apply) {
                dialog->reject();
                return;
            }
            QVERIFY(columns->itemText(1) != columns->itemText(2));
            columns->setCurrentIndex(1);
            operation->setCurrentIndex(operation->findData(int(Op::Equals)));
            value->setText("GROUP");
            applied = true;
            apply->click();
        });
        filter->click();
        QVERIFY(applied);
        QCOMPARE(pane.model->rowCount(), 5);
        QCOMPARE(pane.model->result().rows.size(), 7);
        QVERIFY(count->text().contains("5 / 7"));
        pane.table->selectAll();
        QVERIFY(!quesail::ui::resultSelectionText(pane.table, true).contains("gamma"));
        QCOMPARE(pane.model->displayedResult().rows[1][2].toString(), QString("alpha"));
        QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());

        pane.model->setFilter(ResultModel::Filter{0, Op::IsNull, {}});
        QCOMPARE(pane.model->rowCount(), 1);
        QVERIFY(pane.model->displayedResult().rows.front().value(0).isNull());
        bool cleared = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("queryResultFilterDialog");
            if (!dialog) return;
            if (auto* clear = dialog->findChild<QPushButton*>("clearQueryResultFilter")) {
                cleared = true;
                clear->click();
            } else dialog->reject();
        });
        filter->click();
        QVERIFY(cleared);
        QCOMPARE(pane.model->rowCount(), 7);
        QCOMPARE(pane.model->sortColumns().size(), 2);
        pane.model->setFilter(ResultModel::Filter{2, Op::StartsWith, "nobody"});
        QCOMPARE(pane.model->rowCount(), 0);
        pane.model->setResult(result);
        QCOMPARE(pane.model->displayedResult().rows, result.rows);
        QVERIFY(!pane.table->horizontalHeader()->isSortIndicatorShown());
    }

    void queryResultColumnToolsRespectHiddenFieldsAndResultShape() {
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        pane.show();
        auto* columns = pane.findChild<QToolButton*>("queryResultColumns");
        auto* jump = pane.findChild<QToolButton*>("queryResultColumnJump");
        QVERIFY(columns && jump);
        QVERIFY(!columns->isEnabled());
        quesail::QueryResult result;
        result.columns = {"id", "details", "details"};
        result.rows = {{1, QString("left"), QString("right")}};
        pane.model->setResult(result);
        QVERIFY(columns->isEnabled());

        bool edited = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("resultColumnVisibilityDialog");
            if (!dialog)
                return;
            auto* list = dialog->findChild<QTreeWidget*>("resultColumnList");
            if (list && list->topLevelItemCount() == 3) {
                list->topLevelItem(1)->setCheckState(0, Qt::Unchecked);
                edited = true;
            }
            dialog->accept();
        });
        columns->click();
        QVERIFY(edited);
        QVERIFY(pane.table->isColumnHidden(1));
        pane.table->selectAll();
        QCOMPARE(quesail::ui::resultSelectionText(pane.table, true), QString("id\tdetails\n1\tright"));
        pane.model->setResult(result);
        QVERIFY(pane.table->isColumnHidden(1));

        bool located = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("resultColumnJumpDialog");
            if (!dialog)
                return;
            auto* search = dialog->findChild<QLineEdit*>("resultColumnSearch");
            auto* list = dialog->findChild<QTreeWidget*>("resultColumnList");
            if (search && list && list->topLevelItemCount() == 3) {
                search->setText("DETAIL");
                located = list->topLevelItem(0)->isHidden();
                list->setCurrentItem(list->topLevelItem(1));
            }
            dialog->accept();
        });
        jump->click();
        QVERIFY(located);
        QVERIFY(!pane.table->isColumnHidden(1));
        QCOMPARE(pane.table->currentIndex().column(), 1);
        pane.table->setColumnHidden(1, true);
        result.columns[1] = "changed_result";
        pane.model->setResult(result);
        QVERIFY(!pane.table->isColumnHidden(1));
        pane.resultTabs->setCurrentWidget(pane.messages);
        QVERIFY(!jump->isEnabled());
    }
    void oracleUserDialogMasksPasswordAndValidatesConfirmationWithoutConnecting(){
        quesail::QueryService service;quesail::ConnectionProfile p;p.driver=quesail::DatabaseKind::Oracle;p.database="owned_pdb";
        NamespaceDialog dialog(p,quesail::NamespaceKind::Schema,service);auto password="N9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);
        dialog.findChild<QLineEdit*>("namespaceName")->setText("OWNED_UI_USER");auto* input=dialog.findChild<QLineEdit*>("namespacePassword");input->setText(password);QCOMPARE(input->echoMode(),QLineEdit::Password);
        auto* preview=dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");QVERIFY(preview->toPlainText().contains("不一致"));auto* ok=dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(!ok->isEnabled());
        dialog.findChild<QLineEdit*>("namespaceConfirmPassword")->setText(password);QVERIFY(ok->isEnabled());QVERIFY(preview->toPlainText().contains("<password>"));QVERIFY(!preview->toPlainText().contains(password));QVERIFY(!service.busy());
        // No event loop here: the deferred options request is cancelled with the dialog.
    }
    void sqlFileDocumentsSaveAndRestoreDraftsWithoutOverwritingExternalChanges(){
        QTemporaryDir directory;const auto path=directory.filePath("owned.sql");quesail::ScriptDocument empty;auto script=quesail::writeScriptDocument(empty,path,"SELECT 71;\n");
        {
            MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);pane->setScriptDocument(script);QVERIFY(!pane->dirty());pane->editor->setPlainText("SELECT 73;\n");QVERIFY(pane->dirty());QVERIFY(pane->saveSqlFile());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 73;\n"));
            pane->editor->setPlainText("SELECT 79;\n");QFile external(path);QVERIFY(external.open(QIODevice::WriteOnly|QIODevice::Truncate));external.write("SELECT 83;\n");external.close();QTimer::singleShot(20,&window,[]{auto* dialog=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget());if(dialog)dialog->button(QMessageBox::Cancel)->click();});QVERIFY(!pane->saveSqlFile());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 83;\n"));QVERIFY(pane->dirty());window.close();
        }
        MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->script.path,QFileInfo(path).canonicalFilePath());QCOMPARE(pane->editor->toPlainText(),QString("SELECT 79;\n"));QVERIFY(pane->dirty());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 83;\n"));QCOMPARE(restored.findChild<QTreeWidget*>("connectionTree")->topLevelItem(0)->childCount(),0);
    }
    void largeSqlFilesLoadHighlightEditAndRestore() {
        QTemporaryDir directory;
        const auto path = directory.filePath("large.sql");
        const QByteArray row = "INSERT INTO owned VALUES (123, '" + QByteArray(152, 'a') + "');\n";
        const int sizeMiB = qBound(8, qEnvironmentVariableIntValue("QUESAIL_TEST_LARGE_SQL_MIB"), 120);
        const int rows = sizeMiB * 1024 * 1024 / row.size();
        const QByteArray longLine = "INSERT INTO owned VALUES ('" + QByteArray(550000, 'x') + "');\n";
        const QByteArray tail = "SELECT unique_marker;\n";
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(row.repeated(rows)), qint64(row.size()) * rows);
            QCOMPARE(file.write(longLine), qint64(longLine.size()));
            QCOMPARE(file.write(tail), qint64(tail.size()));
        }
        const int length = row.size() * rows + longLine.size() + tail.size();
        QString canonicalPath;
        {
            MainWindow window(withSqliteFixture(directory.path()));
            window.show();
            auto *tabs = window.findChild<QTabWidget *>("queryTabs");
            auto *pane = dynamic_cast<QueryPane *>(tabs->currentWidget());
            QVERIFY(pane);
            auto *editor = pane->editor;
            pane->editor->applyPreferences(12, 4, true);
            qint64 lastTick = 0, longestTickMs = 0, firstTextMs = -1;
            QElapsedTimer duration;
            QTimer heartbeat;
            heartbeat.setInterval(10);
            connect(&heartbeat, &QTimer::timeout, pane, [&] {
                const auto now = duration.elapsed();
                longestTickMs = qMax(longestTickMs, now - lastTick);
                lastTick = now;
                if (firstTextMs < 0 && !editor->document()->isEmpty())
                    firstTextMs = now;
            });
            duration.start();
            heartbeat.start();
            pane->openScriptFile(path);
            QVERIFY(!pane->scriptReady());
            QVERIFY(editor->isReadOnly());
            QVERIFY(pane->findChild<QLabel *>("sqlScriptPolicy")->isVisible());
            QTRY_VERIFY_WITH_TIMEOUT(pane->scriptReady(), 25000);
            longestTickMs = qMax(longestTickMs, duration.elapsed() - lastTick);
            const auto openMs = duration.restart();
            heartbeat.stop();
            QVERIFY(firstTextMs >= 0);
            QVERIFY(firstTextMs < openMs);
            qInfo() << "First text ms" << firstTextMs << "longest GUI heartbeat ms" << longestTickMs;
            if (qEnvironmentVariableIsSet("QUESAIL_TEST_LARGE_SQL_MIB"))
                qInfo().noquote() << quesail::operationLogSnapshot().text;
            canonicalPath = pane->script.path;
            QCOMPARE(editor->document()->characterCount(), length + 1);
            QCOMPARE(editor->document()->documentMargin(), qreal(0));
            QVERIFY(editor->largeDocument());
            QVERIFY(!editor->isReadOnly());
            QVERIFY(!pane->dirty());
            QVERIFY(!pane->run->isEnabled());
            QVERIFY(!pane->parseAst->isEnabled());
            QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::NoWrap);
            QVERIFY(pane->findChild<QLabel *>("sqlScriptPolicy")->text().contains("快速高亮"));
            QTRY_VERIFY(!editor->document()->firstBlock().layout()->formats().isEmpty());
            for (int i = 1; i <= 15; ++i) {
                editor->verticalScrollBar()->setValue(editor->verticalScrollBar()->maximum() * i / 16);
                editor->viewport()->grab();
            }
            const auto scrollMs = duration.restart();
            QTextCursor cursor(editor->document()->findBlockByNumber(rows + 1));
            editor->setTextCursor(cursor);
            editor->ensureCursorVisible();
            QTRY_VERIFY(!cursor.block().layout()->formats().isEmpty());
            QVERIFY(editor->document()->firstBlock().layout()->formats().isEmpty());
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            editor->setTextCursor(cursor);
            QVERIFY(pane->run->isEnabled());
            QVERIFY(pane->parseAst->isEnabled());
            editor->showCompletion();
            QVERIFY(!editor->findChild<QTreeView *>("sqlCompletionPopup")->isVisible());
            editor->insertPlainText("SELECT edited_marker;");
            QVERIFY(pane->dirty());
            editor->undo();
            QCOMPARE(cursor.block().text(), QString("SELECT unique_marker;"));
            QVERIFY(!pane->dirty());
            editor->showFind(true);
            editor->findChild<QLineEdit *>("sqlFindText")->setText("unique_marker");
            editor->findChild<QLineEdit *>("sqlReplaceText")->setText("saved_marker");
            QVERIFY(editor->findNext(true));
            editor->replaceCurrent();
            QCOMPARE(cursor.block().text(), QString("SELECT saved_marker;"));
            const auto editMs = duration.restart();
            QVERIFY(pane->saveSqlFile());
            QCOMPARE(QFileInfo(path).size(), qint64(length - 1));
            const auto saveMs = duration.restart();
            editor->findChild<QDialog *>("sqlFindDialog")->hide();
            cursor.setPosition(cursor.block().position());
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            editor->setTextCursor(cursor);
            editor->insertPlainText("SELECT unsaved_draft_marker;");
            const auto session = pane->sessionState();
            QVERIFY(session["externalSql"].toBool());
            QVERIFY(!session.contains("sql"));
            QVERIFY(window.close());
            qInfo() << "Large SQL" << length << "bytes"
                    << "open ms" << openMs << "15 scroll jumps ms" << scrollMs
                    << "edit and find ms" << editMs << "save ms" << saveMs
                    << "save workspace ms" << duration.elapsed();
        }
        MainWindow restored(withSqliteFixture(directory.path()));
        restored.show();
        auto *pane = dynamic_cast<QueryPane *>(restored.findChild<QTabWidget *>("queryTabs")->currentWidget());
        QVERIFY(pane);
        QTRY_VERIFY_WITH_TIMEOUT(pane->scriptReady(), 25000);
        QCOMPARE(pane->script.path, canonicalPath);
        QVERIFY(pane->dirty());
        QCOMPARE(pane->editor->document()->findBlockByNumber(rows + 1).text(),
                 QString("SELECT unsaved_draft_marker;"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.seek(file.size() - 25));
        QVERIFY(file.readAll().endsWith("SELECT saved_marker;\n"));
    }

    void sqlOutlineSelectsAndCopiesOriginalUnicodeSql() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1250, 760);
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *query = dynamic_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(query);
        query->editor->setDiagnosticContext(quesail::DatabaseKind::MySQL);
        query->editor->setPlainText(QString::fromUtf8(
            "-- 中文 😀\nCREATE TABLE owned (id INT);\n"
            "DELIMITER $$\nCREATE PROCEDURE owned_p(IN p INT) BEGIN\n"
            "IF p > 0 THEN SELECT '实际;' AS note; ELSE SELECT 0; END IF;\n"
            "END$$\nDELIMITER ;\nDROP TABLE owned;"));
        auto *toggle = query->findChild<QToolButton *>("toggleSqlOutline");
        auto *tree = query->findChild<QTreeWidget *>("sqlOutlineTree");
        QVERIFY(toggle && tree);
        QVERIFY(!tree->isVisible());
        toggle->click();
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 3, 4500);
        QVERIFY(tree->isEnabled());
        tree->expandAll();
        QTreeWidgetItemIterator cursor(tree);
        while (*cursor && !(*cursor)->text(0).startsWith("SELECT '实际;'")) ++cursor;
        auto *node = *cursor;
        QVERIFY(node);
        tree->scrollToItem(node);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualItemRect(node).center());
        QCOMPARE(query->editor->textCursor().selectedText(), QString("SELECT '实际;' AS note;"));
        QCOMPARE(query->editor->textCursor().position(), query->editor->textCursor().selectionStart());
        bool copied = false;
        QTimer::singleShot(20, tree, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            auto *action = menu->findChild<QAction *>("sqlOutlineCopy");
            if (action) {
                action->trigger();
                copied = true;
            }
            menu->close();
        });
        QVERIFY(QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                          Q_ARG(QPoint, tree->visualItemRect(node).center())));
        QVERIFY(copied);
        QCOMPARE(QApplication::clipboard()->text(), QString("SELECT '实际;' AS note;"));
        query->editor->setPlainText("DROP TABLE next_table;");
        QVERIFY(!tree->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() == 1, 4500);
        QCOMPARE(tree->topLevelItem(0)->text(0), QString("DROP TABLE next_table"));
        QCOMPARE(query->sessionState()["outlineOpen"].toBool(), true);

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        quesail::CatalogNode object;
        object.kind = "function";
        object.name = object.object = "owned_f";
        SourcePane source(profile, object, true);
        source.resize(900, 600);
        source.show();
        quesail::SourceDefinition definition;
        definition.node = object;
        definition.exists = true;
        definition.sql = "CREATE FUNCTION owned_f() RETURNS INT AS $$BEGIN RETURN 5; END;$$ LANGUAGE plpgsql;";
        source.acceptDefinition(definition);
        auto *sourceTree = source.findChild<QTreeWidget *>("sqlOutlineTree");
        QVERIFY(sourceTree && sourceTree->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(sourceTree->topLevelItemCount(), 1, 4500);
        QVERIFY(sourceTree->topLevelItem(0)->text(0).contains("owned_f"));
        definition.sql.replace("owned_f", "reloaded_f");
        source.acceptDefinition(definition);
        QTRY_VERIFY_WITH_TIMEOUT(sourceTree->topLevelItemCount() == 1 &&
            sourceTree->topLevelItem(0)->text(0).contains("reloaded_f"), 4500);
    }

    void oversizedSqlShowsReadOnlyPrefix() {
        QTemporaryDir directory;
        const auto path = directory.filePath("oversized.sql");
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray prefix = QByteArray("SELECT 1;\n").repeated(4096);
            QCOMPARE(file.write(prefix), qint64(prefix.size()));
            QVERIFY(file.resize(qint64(quesail::editableScriptBytes) + 1));
        }
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        pane.show();
        pane.openScriptFile(path);
        auto *policy = pane.findChild<QLabel *>("sqlScriptPolicy");
        QTRY_VERIFY_WITH_TIMEOUT(policy->text().contains("128 MiB"), 5000);
        QVERIFY(policy->text().contains("仅预览文件开头"));
        QCOMPARE(pane.editor->document()->firstBlock().text(), QString("SELECT 1;"));
        QVERIFY(pane.editor->isReadOnly());
        QVERIFY(!pane.scriptReady());
        QVERIFY(!pane.run->isEnabled());
        QVERIFY(!pane.saveSqlFile());
        QCOMPARE(QFileInfo(path).size(), qint64(quesail::editableScriptBytes) + 1);
    }

    void graphResultsAppearOnlyForGraphColumns_data() {
        QTest::addColumn<quesail::DatabaseKind>("driver");
        QTest::newRow("Cypher") << quesail::DatabaseKind::Neo4j;
        QTest::newRow("nGQL") << quesail::DatabaseKind::NebulaGraph;
    }

    void graphResultsAppearOnlyForGraphColumns() {
        QFETCH(quesail::DatabaseKind,driver);
        QueryPane pane({},quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(driver,false);
        quesail::QueryResult rows;
        rows.columns={"path"};
        rows.columnTypes={"PATH"};
        rows.rows={{QString(R"({"kind":"path","nodes":[{"kind":"node","id":"a","labels":["House"]},{"kind":"node","id":"b","labels":["House"]}],"relationships":[{"kind":"relationship","id":"r","source":"a","target":"b","type":"NEXT"}]})")}};
        quesail::QueryOutcome outcome;
        outcome.results << rows;
        pane.applyOutcome(outcome,{},nullptr);
        auto *view=pane.findChild<QGraphicsView*>("neo4jGraphView");
        QVERIFY(view && view->scene());
        QVERIFY(view->scene()->items().size()>=6);
        rows.columns={"number"};
        rows.columnTypes={"INTEGER"};
        rows.rows={{42}};
        outcome.results={rows};
        pane.applyOutcome(outcome,{},nullptr);
        QVERIFY(!pane.findChild<QGraphicsView*>("neo4jGraphView"));
    }

    void informationalDiagnosticsUseDistinctHighContrastMarking() {
      SqlEditor editor;editor.resize(900,400);editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);editor.setPlainText("SHOW ENGINE INNODB STATUS");editor.show();
      QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(),4000);QVERIFY(!editor.diagnostics()[0].error);QVERIFY(!editor.diagnostics()[0].metadata);
      const auto hasVisibleNote = [&editor] {
        const auto selections = editor.extraSelections();
        return std::any_of(selections.begin(), selections.end(), [](const auto &mark) {
          return mark.format.underlineStyle() == QTextCharFormat::DotLine;
        });
      };
      QTRY_VERIFY_WITH_TIMEOUT(hasVisibleNote(), 4000);
      for (const auto &mark : editor.extraSelections()) {
        if (mark.format.underlineStyle() != QTextCharFormat::DotLine)
          continue;
        QCOMPARE(mark.format.underlineColor(), QColor("#a56309"));
        QCOMPARE(mark.format.background().color(), QColor("#fff4d6"));
      }
      const auto image = qEnvironmentVariable("QUESAIL_TEST_NOTE_SCREENSHOT");
      if (!image.isEmpty())
        QVERIFY(editor.grab().save(image));
    }
    void estimatedPlanModesShowRealRequestAndFlatNumericRows() {
      quesail::QueryResult raw;raw.columns={"plan"};raw.rows={{QString(R"P([{"Plan":{"Node Type":"Nested Loop","Plan Rows":20,"Total Cost":42,"Plans":[{"Node Type":"Seq Scan","Relation Name":"a","Plan Rows":100,"Filter":"customer_id > 1"},{"Node Type":"Index Scan","Relation Name":"b","Plan Rows":2,"Index Name":"b_idx"}]}}])P")}};
      auto plan=quesail::decodeEstimatedPlan(quesail::DatabaseKind::PostgreSQL,raw);QVERIFY(plan.complete);
      plan.request.issued=plan.request.received=true;plan.request.connectionName="owned server";plan.request.database="owned";plan.request.serverVersion="PostgreSQL 15";plan.request.commands={"EXPLAIN (FORMAT JSON, ANALYZE FALSE) SELECT * FROM a"};
      EstimatedPlanView view;view.resize(1200,600);view.setPlan(plan);view.show();
      for (const auto* name : {"copyEstimatedPlan", "exportEstimatedPlan", "exportRawEstimatedPlan",
                                "planTreeMode", "planTableMode", "planRawMode", "planRequestMode",
                                "expandEstimatedPlan", "collapseEstimatedPlan", "estimatedPlanToggleDetails"}) {
        const auto* button = view.findChild<QToolButton*>(name);
        QVERIFY2(button && !button->icon().isNull(), name);
      }
      auto *source=view.findChild<QLabel*>("estimatedPlanSource");QVERIFY(source->text().contains("已收到响应"));QVERIFY(source->text().contains("owned server"));QCOMPARE(source->textFormat(),Qt::PlainText);
      view.findChild<QToolButton*>("planTableMode")->click();auto *table=view.findChild<QTableView*>("estimatedPlanTable");QVERIFY(table && table->isVisible());QCOMPARE(table->model()->rowCount(),3);const auto image=qEnvironmentVariable("QUESAIL_TEST_PLAN_SCREENSHOT");if(!image.isEmpty())QVERIFY(view.grab().save(image));
      QCOMPARE(table->model()->headerData(0,Qt::Horizontal).toString(),QString("算子"));
      QCOMPARE(table->model()->headerData(2,Qt::Horizontal).toString(),QString("估计行数"));
      auto *details=view.findChild<QPlainTextEdit*>("estimatedPlanDetails");auto *toggle=view.findChild<QToolButton*>("estimatedPlanToggleDetails");QVERIFY(details && details->isHidden());QVERIFY(toggle && !toggle->isChecked());
      toggle->click();QVERIFY(details->isVisible());toggle->click();QVERIFY(details->isHidden());
      table->sortByColumn(2,Qt::AscendingOrder);QCOMPARE(table->model()->index(0,1).data().toString(),QString("b"));
      auto *search=view.findChild<QLineEdit*>("estimatedPlanSearch");search->setText("CUSTOMER_ID");QCOMPARE(table->model()->rowCount(),1);table->setCurrentIndex(table->model()->index(0,3));QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanDetails")->toPlainText().contains("customer_id"));
      view.findChild<QToolButton*>("planRawMode")->click();QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanRaw")->isVisible());QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanRaw")->toPlainText().contains("Node Type"));QVERIFY(!search->isEnabled());
      view.findChild<QToolButton*>("planRequestMode")->click();auto *request=view.findChild<QPlainTextEdit*>("estimatedPlanRequest");QVERIFY(request->isVisible());QVERIFY(request->toPlainText().contains("ANALYZE FALSE"));
      plan.request={};view.setPlan(plan);QVERIFY(source->text().contains("未附在线请求"));QVERIFY(!request->toPlainText().contains("实际交给驱动"));
      view.setPlan({});QCOMPARE(table->model()->rowCount(),0);QVERIFY(request->toPlainText().contains("没有在线计划"));
    }
    void estimatedPlanSearchFindsConditionsPreservesAncestorsAndSortsNumbers(){
        quesail::QueryResult raw;raw.columns={"plan"};raw.rows={{QString(R"PLAN([{"Plan":{"Node Type":"Nested Loop","Plans":[{"Node Type":"Seq Scan","Relation Name":"a","Plan Rows":100,"Filter":"customer_id > 1"},{"Node Type":"Index Scan","Relation Name":"b","Plan Rows":2,"Index Name":"b_idx"}]}}])PLAN")}};
        auto plan=quesail::decodeEstimatedPlan(quesail::DatabaseKind::PostgreSQL,raw);QVERIFY(plan.complete);
        EstimatedPlanView view;view.setPlan(plan);view.show();auto *search=view.findChild<QLineEdit*>("estimatedPlanSearch");auto *tree=view.findChild<QTreeView*>("estimatedPlanTree");QVERIFY(search && tree);
        auto root=tree->model()->index(0,0);QCOMPARE(tree->model()->rowCount(root),2);
        search->setText("CUSTOMER_ID");root=tree->model()->index(0,0);QCOMPARE(tree->model()->rowCount(root),1);
        tree->setCurrentIndex(tree->model()->index(0,0,root));QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanDetails")->toPlainText().contains("customer_id"));
        search->setText("absent_marker");QCOMPARE(tree->model()->rowCount(),0);search->clear();
        tree->sortByColumn(2,Qt::AscendingOrder);root=tree->model()->index(0,0);QCOMPARE(tree->model()->index(0,1,root).data().toString(),QString("b / b_idx"));
        search->setText("b_idx");view.setPlan({});QVERIFY(search->text().isEmpty());QCOMPARE(tree->model()->rowCount(),0);
    }
    void explainButtonUsesPlanResultsWithoutExecutingSubmittedDelete() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        QSignalSpy done(&window, &MainWindow::queryFinished);
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane);
        auto *request = pane->planView->findChild<QPlainTextEdit *>("estimatedPlanRequest");
        QVERIFY(request);
        const QString first = "SELECT '订单';\n";
        const QString second = "DELETE FROM orders\nWHERE id=1";
        pane->editor->setPlainText(first + second);
        auto cursor = pane->editor->textCursor();
        cursor.setPosition(first.size());
        pane->editor->setTextCursor(cursor);
        QTest::mouseClick(pane->explain, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 3000);
        QCOMPARE(pane->resultTabs->tabText(0), QString("执行计划"));
        QVERIFY(pane->model->rowCount() > 0);
        QVERIFY(request->toPlainText().contains(QRegularExpression("EXPLAIN QUERY PLAN\\s+DELETE")));
        QCOMPARE(pane->resultTabs->currentWidget(), static_cast<QWidget *>(pane->planView));
        QVERIFY(pane->planView->findChild<QTreeView *>("estimatedPlanTree")->model()->rowCount() > 0);

        pane->editor->setPlainText(second + ";\n" + first);
        cursor = pane->editor->textCursor();
        cursor.setPosition(second.size());
        cursor.setPosition(0, QTextCursor::KeepAnchor);
        pane->editor->setTextCursor(cursor);
        auto *explainAction = window.findChild<QAction *>("menuExplainSql");
        QVERIFY(explainAction);
        explainAction->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 2, 3000);
        QVERIFY(request->toPlainText().contains("DELETE FROM orders\nWHERE id=1"));
        QVERIFY(!request->toPlainText().contains("订单"));

        pane->editor->setPlainText("SELECT count(*) FROM orders");
        QTest::mouseClick(pane->run, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 3, 3000);
        QCOMPARE(pane->model->index(0, 0).data().toInt(), 100000);
    }
    void queryTabsExecuteConcurrentlyRouteResultsAndStopOnlyTheirOwnWork(){
        QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();QSignalSpy finished(&window,&MainWindow::queryFinished);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* first=tabs->currentWidget();first->findChild<SqlEditor*>("sqlEditor")->setPlainText("WITH RECURSIVE t(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM t WHERE x<1000000000) SELECT sum(x) FROM t");QTest::mouseClick(first->findChild<QToolButton*>("runQuery"),Qt::LeftButton);QVERIFY(first->findChild<QToolButton*>("stopQuery")->isEnabled());QVERIFY(!first->findChild<QToolButton*>("runStatement")->isEnabled());
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* second=tabs->currentWidget();QVERIFY(first!=second);auto* run=second->findChild<QToolButton*>("runQuery");QVERIFY(run->isEnabled());second->findChild<SqlEditor*>("sqlEditor")->setPlainText("SELECT 47 AS owned_result");QTest::mouseClick(run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(finished.count(),1,3000);auto* grid=second->findChild<QTableView*>("resultTable");QCOMPARE(grid->model()->index(0,0).data().toInt(),47);QVERIFY(first->findChild<QToolButton*>("stopQuery")->isEnabled());
        tabs->setCurrentWidget(first);QTest::mouseClick(first->findChild<QToolButton*>("stopQuery"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(finished.count(),2,3000);QVERIFY(first->findChild<QPlainTextEdit*>("queryMessages")->toPlainText().contains("停止"));QCOMPARE(grid->model()->index(0,0).data().toInt(),47);QVERIFY(second->findChild<QToolButton*>("runQuery")->isEnabled());
    }
    void objectBrowserFiltersOpensDesignsAndRestoresWithoutConnecting(){
        QTemporaryDir directory;
        {
            MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* connection=tree->topLevelItem(0);connection->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(connection->childCount(),1,3000);
            auto* database=connection->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);
            QMetaObject::invokeMethod(tree,"itemDoubleClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,folder),Q_ARG(int,0));
            auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<ObjectsPane*>(tabs->currentWidget());QVERIFY(pane);auto* list=pane->findChild<QTableView*>("objectList");QTRY_COMPARE(list->model()->rowCount(),2);
            auto* filter=pane->findChild<QLineEdit*>("objectListFilter");filter->setText("orders");QCOMPARE(list->model()->rowCount(),1);list->setCurrentIndex(list->model()->index(0,2));QCOMPARE(pane->selectedNode().object,QString("orders"));
            QTest::mouseClick(pane->findChild<QToolButton*>("designBrowserObject"),Qt::LeftButton);auto* design=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(design);QTRY_VERIFY_WITH_TIMEOUT(design->isLoaded(),3000);
            tabs->setCurrentWidget(pane);QTest::mouseClick(pane->findChild<QToolButton*>("openBrowserObject"),Qt::LeftButton);auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(),3000);
            tabs->setCurrentWidget(pane);bool generated=false;QTimer::singleShot(30,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->menu() && action->text()=="生成 SQL"){for(auto* sql:action->menu()->actions())if(sql->text()=="SELECT"){sql->trigger();generated=true;break;}}menu->close();});
            pane->contextRequested(pane->selectedNode(),QPoint(100,100));QVERIFY(generated);QTRY_VERIFY_WITH_TIMEOUT(tabs->currentWidget()->findChild<SqlEditor*>("sqlEditor")!=nullptr,3000);auto* draft=tabs->currentWidget()->findChild<SqlEditor*>("sqlEditor");QVERIFY(draft->toPlainText().contains("orders"));auto* result=tabs->currentWidget()->findChild<QTableView*>("resultTable");if(result)QCOMPARE(result->model()->rowCount(),0);
            tabs->setCurrentWidget(pane);window.close();
        }
        MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<ObjectsPane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->folder.kind,QString("tables"));QCOMPARE(pane->findChild<QTableView*>("objectList")->model()->rowCount(),0);QCOMPARE(restored.findChild<QTreeWidget*>("connectionTree")->topLevelItem(0)->childCount(),0);
    }
    void objectBrowserConnectionSwitchClearsSelectionAndLoadsTarget() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVector<ConnectionProfile> fixtures;
        for (const auto& suffix : {QString("FIRST"), QString("SECOND")}) {
            ConnectionProfile profile;
            profile.id = "owned-" + suffix;
            profile.name = "Fixture " + suffix;
            profile.driver = DatabaseKind::SQLite;
            profile.database = directory.filePath(suffix + ".sqlite");
            QFile fixture(profile.database);
            QVERIFY(fixture.open(QIODevice::WriteOnly));
            fixture.close();
            const auto result = connectDatabase(profile)->execute("CREATE TABLE " + suffix + "_ITEM (id INTEGER)",
                                                                    {}, cancellation());
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            fixtures << profile;
        }
        ProfileStore(localStorePath(directory.path())).save(fixtures);
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        QTreeWidgetItem* first = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            if (tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == fixtures.front().id)
                first = tree->topLevelItem(i);
        QVERIFY(first);
        first->setExpanded(true);
        QTRY_VERIFY(first->childCount() > 0);
        auto* database = first->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount() > 0);
        auto* tables = database->child(0);
        QVERIFY(QMetaObject::invokeMethod(tree, "itemDoubleClicked", Qt::DirectConnection,
                                          Q_ARG(QTreeWidgetItem*, tables), Q_ARG(int, 0)));
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* browser = qobject_cast<ObjectsPane*>(tabs->currentWidget());
        QVERIFY(browser);
        auto* list = browser->findChild<QTableView*>("objectList");
        QTRY_COMPARE(list->model()->rowCount(), 1);
        QCOMPARE(list->model()->index(0, 0).data().toString(), QString("FIRST_ITEM"));
        list->setCurrentIndex(list->model()->index(0, 0));
        QCOMPARE(browser->selectedNode().object, QString("FIRST_ITEM"));
        auto* connection = browser->findChild<QComboBox*>("objectConnection");
        QVERIFY(connection);
        const int target = connection->findData(fixtures.back().id);
        QVERIFY(target >= 0);
        connection->setCurrentIndex(target);
        QVERIFY(QMetaObject::invokeMethod(connection, "activated", Q_ARG(int, target)));
        QCOMPARE(browser->profileId, fixtures.back().id);
        QVERIFY(browser->selectedNode().object.isEmpty());
        QVERIFY(!browser->findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
        QTRY_COMPARE(list->model()->rowCount(), 1);
        QCOMPARE(list->model()->index(0, 0).data().toString(), QString("SECOND_ITEM"));
        QCOMPARE(tabs->currentWidget(), browser);
        QCOMPARE(browser->sessionState()["profileId"].toString(), fixtures.back().id);
    }
    void metadataControllerScopesSnapshotsAndClearsRemovedProfiles() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = localStorePath(directory.path());
        QVector<ConnectionProfile> profiles;
        {
            MetadataStore store(path);
            for (const auto &name : {QString("first"), QString("second")}) {
                ConnectionProfile profile;
                profile.id = profile.name = name;
                profile.database = directory.filePath(name + ".sqlite");
                profiles << profile;

                MetadataSnapshot snapshot;
                snapshot.key = metadataKey(profile, profile.database, {});
                snapshot.profileId = profile.id;
                snapshot.identity = metadataIdentity(profile);
                snapshot.database = profile.database;
                snapshot.driver = profile.driver;
                snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
                store.replace(snapshot);
            }
        }

        QueryService service;
        QTabWidget tabs;
        MetadataController metadata(service, tabs, profiles, path, false);
        auto *pane = new QueryPane(profiles, WorkspaceTabKind::Query);
        tabs.addTab(pane, "Query");
        pane->database = "main";
        pane->profileId = profiles[0].id;
        metadata.updateContext(*pane);
        pane->profileId = profiles[1].id;
        metadata.updateContext(*pane);

        QTRY_VERIFY(metadata.snapshot(profiles[0], "main", {}));
        QTRY_VERIFY(metadata.snapshot(profiles[1], "main", {}));
        QCOMPARE(metadata.snapshot(profiles[1], "main", {})->database, profiles[1].database);

        metadata.removeProfile(profiles[0].id);
        QVERIFY(!metadata.snapshot(profiles[0], "main", {}));
        QVERIFY(metadata.snapshot(profiles[1], "main", {}));
        QCOMPARE(service.sessionCount(), 0);
    }
    void queryTabsOwnTransactionsAndShowMultipleResults(){
        QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* editor=window.findChild<SqlEditor*>();QVERIFY(editor);editor->setPlainText("SELECT 1 AS first; SELECT 2 AS second;");QSignalSpy done(&window,&MainWindow::queryFinished);window.runCurrent();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);auto* results=window.findChild<QTabWidget*>("resultTabs");QCOMPARE(results->count(),7);QCOMPARE(results->tabText(1),QString("结果 2"));auto* second=qobject_cast<QTableView*>(results->widget(1));QVERIFY(second);QVERIFY(!second->model());results->setCurrentIndex(1);QVERIFY(second->model());QCOMPARE(second->model()->index(0,0).data(Qt::UserRole).toInt(),2);
        auto* begin=window.findChild<QToolButton*>("beginTransaction");auto* rollback=window.findChild<QToolButton*>("rollbackTransaction");QVERIFY(begin->isEnabled());begin->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(rollback->isEnabled());QCOMPARE(results->count(),7);QVERIFY(!begin->isEnabled());rollback->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(!rollback->isEnabled());QCOMPARE(results->count(),7);QVERIFY(begin->isEnabled());
        auto* current=window.findChild<QToolButton*>("runStatement");editor->setPlainText("SELECT 3; SELECT 4;");auto cursor=editor->textCursor();cursor.setPosition(14);editor->setTextCursor(cursor);current->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);auto* first=window.findChild<QTableView*>("resultTable");QCOMPARE(first->model()->index(0,0).data(Qt::UserRole).toInt(),4);
    }
    void objectListSourceEditorKeepsWorkspaceTabsInteractive() {
        using namespace quesail;
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        window.activateWindow();
        ConnectionProfile profile;
        profile.database=QDir(directory.path()).filePath("sqlite-fixture.db");
        auto db=connectDatabase(profile);
        const auto token=cancellation();
        const auto created=db->execute("CREATE VIEW owned_editor_view AS SELECT 1 AS id",{},token);
        QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        auto* service=window.findChild<quesail::QueryService*>();
        auto* root=tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_VERIFY(root->childCount()>0);
        auto* database=root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount()>0);
        QTreeWidgetItem* views=nullptr;
        for(int i=0;i<database->childCount();++i) {
            auto* item=database->child(i);
            if(item->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=item;
        }
        QVERIFY(views);
        views->setExpanded(true);
        QTRY_VERIFY(views->childCount()>0 && !service->busy());
        tree->setCurrentItem(views);
        window.findChild<QToolButton*>("browse_views")->click();
        auto* browser=tabs->currentWidget();
        auto* list=browser->findChild<QTableView*>("objectList");
        QVERIFY(list);
        QModelIndex view;
        for(int i=0;i<list->model()->rowCount();++i) {
            auto index=list->model()->index(i,0);
            if(index.data().toString()=="owned_editor_view")view=index;
        }
        QVERIFY(view.isValid());
        const auto point=list->visualRect(view).center();
        QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QTRY_VERIFY(browser->findChild<QToolButton*>("openBrowserObject")->isEnabled() && !service->busy());
        QSignalSpy doubleClicked(list,&QTableView::doubleClicked);
        QTest::mouseDClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QCOMPARE(doubleClicked.count(),1);
        QCOMPARE(tabs->currentWidget(),browser);
        QTest::mouseRelease(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QTRY_VERIFY(dynamic_cast<DataPane*>(tabs->currentWidget()) && !service->busy());

        const auto clickTab=[&](QWidget* target) {
            auto* tabBar=tabs->tabBar();
            const auto rect=tabBar->tabRect(tabs->indexOf(target));
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                              tabBar->mapTo(&window,QPoint(rect.left()+15,rect.center().y())));
        };
        clickTab(browser);
        QCOMPARE(tabs->currentWidget(),browser);
        auto* design=browser->findChild<QToolButton*>("designBrowserObject");
        QVERIFY(design->isEnabled());
        QTest::mouseClick(design,Qt::LeftButton);
        QTRY_VERIFY(dynamic_cast<SourcePane*>(tabs->currentWidget()));
        QPointer<SourcePane> pane=static_cast<SourcePane*>(tabs->currentWidget());
        QTRY_VERIFY(pane && pane->loaded && !service->busy());
        clickTab(browser);
        QCOMPARE(tabs->currentWidget(),browser);
        clickTab(pane);
        QCOMPARE(tabs->currentWidget(),pane.data());

        const auto dropped=db->execute("DROP VIEW owned_editor_view",{},token);
        QVERIFY2(dropped.error.isEmpty(),qPrintable(dropped.error));
        QSignalSpy finished(service,&quesail::QueryService::sourceDesignCompleted);
        pane->reload->click();
        QVERIFY(pane->loading);
        QTRY_COMPARE(finished.count(),1);
        QVERIFY(!QApplication::activeModalWidget());
        const auto* popUp=window.findChild<QDialog*>("databaseErrorDialog");
        QVERIFY(!popUp || !popUp->isVisible());
        QVERIFY(!pane->message->text().isEmpty());
        QVERIFY(pane->reload->isEnabled());

        pane->reload->click();
        QVERIFY(pane->loading);
        emit tabs->tabCloseRequested(tabs->indexOf(pane));
        QTRY_VERIFY(pane.isNull());
        QTRY_VERIFY(!service->busy());
        clickTab(browser);
        QCOMPARE(tabs->currentWidget(),browser);
    }
    void existingQuotedViewNamesRemainExact() {
        quesail::ConnectionProfile p;p.driver=quesail::DatabaseKind::SQLite;
        quesail::CatalogNode n;n.kind="view";n.schema="main";n.object=n.name=" view name ";
        SourcePane pane(p,n,true);quesail::SourceDefinition d;d.node=n;d.exists=true;
        d.sql="CREATE VIEW \" view name \" AS SELECT 1 AS id";pane.acceptDefinition(d);
        QCOMPARE(pane.desiredNode().object,n.object);
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.desiredNode().object,n.object);
    }
    void viewEditorsAndBrowserRespectCapabilities() {
        using namespace quesail;
        for(auto kind:{DatabaseKind::SQLite,DatabaseKind::MySQL,DatabaseKind::PostgreSQL,
                       DatabaseKind::H2,DatabaseKind::Db2,DatabaseKind::Dameng,
                       DatabaseKind::DuckDb,DatabaseKind::OpenGauss,DatabaseKind::Kingbase,
                       DatabaseKind::GreatSql,DatabaseKind::PolarDbXStandard,DatabaseKind::Cloudberry,
                       DatabaseKind::IvorySql,DatabaseKind::MogDb,DatabaseKind::ClickHouse,
                       DatabaseKind::Doris,DatabaseKind::StarRocks,DatabaseKind::SelectDb,
                       DatabaseKind::Trino,DatabaseKind::PrestoSql,DatabaseKind::Databend}) {
            ConnectionProfile p;p.id="owned-view-controls";p.driver=kind;p.database="owned";
            CatalogNode n;n.kind="view";n.schema="app";n.name=n.object="owned_view";
            SourcePane pane(p,n,false);QVERIFY(pane.save->isEnabled());QVERIFY(!pane.query->isEnabled());
            pane.name->setText("changed_view");QVERIFY(pane.editor->toPlainText().contains("changed_view"));
            auto d=pane.baseline;d.node=pane.desiredNode();d.exists=true;d.sql=pane.editor->toPlainText();
            pane.acceptDefinition(d);QVERIFY(pane.query->isEnabled());QVERIFY(pane.run->isEnabled());
            pane.editor->appendPlainText("-- unsaved draft");QVERIFY(!pane.run->isEnabled());QVERIFY(pane.query->isEnabled());
            SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
            QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
            restored.setBusy(true);QVERIFY(!restored.query->isEnabled());restored.setBusy(false);
            CatalogNode folder=n;folder.kind="views";folder.object.clear();folder.name="视图";
            ObjectsPane browser;browser.setContext(p,folder);browser.setNodes({d.node},true);
            auto* list=browser.findChild<QTableView*>("objectList");list->setCurrentIndex(list->model()->index(0,0));
            QVERIFY(browser.findChild<QToolButton*>("newBrowserObject")->isEnabled());
            QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
            QVERIFY(browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
            p.readOnly=true;browser.setContext(p,folder);browser.setNodes({d.node},true);
            list->setCurrentIndex(list->model()->index(0,0));
            QVERIFY(!browser.findChild<QToolButton*>("newBrowserObject")->isEnabled());
            QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
            QVERIFY(!browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
        }
    }
    void viewNavigationCreatesSavesQueriesAndRefreshes() {
        using namespace quesail;QTemporaryDir own;MainWindow window(withSqliteFixture(own.path()));window.resize(1200,800);window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);
        root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
        auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);
        QTreeWidgetItem* views=nullptr;
        for(int i=0;i<database->childCount();++i)
            if(database->child(i)->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=database->child(i);
        QVERIFY(views);tree->setCurrentItem(views);bool invoked=false;
        QTimer::singleShot(30,&window,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            for(auto* action:menu->actions())if(action->text()=="新建视图"){action->trigger();invoked=true;break;}
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(views).center()));
        QVERIFY(invoked);auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);
        pane->name->setText("queried_view_owned");pane->save->click();
        QTRY_VERIFY_WITH_TIMEOUT(pane->baseline.exists,5000);QVERIFY(!pane->dirty());
        QTRY_COMPARE_WITH_TIMEOUT(views->childCount(),1,5000);
        if(!qEnvironmentVariableIsEmpty("QUESAIL_VIEW_UI_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_VIEW_UI_SCREENSHOT")));
        QTRY_VERIFY_WITH_TIMEOUT(pane->query->isEnabled(),5000);pane->query->click();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* query=qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(query);QVERIFY(query->editor->toPlainText().contains("\"main\".\"queried_view_owned\""));
        QSignalSpy done(&window,&MainWindow::queryFinished);query->run->click();
        QTRY_VERIFY_WITH_TIMEOUT(done.count()>0,5000);
        auto* grid=query->findChild<QTableView*>("resultTable");QVERIFY(grid);
        QCOMPARE(grid->model()->index(0,0).data().toInt(),1);
        tabs->setCurrentWidget(pane);QTRY_VERIFY(pane->run->isEnabled());pane->run->click();
        auto* data=qobject_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY(data->isLoaded());
        QCOMPARE(data->cachedRows().rows[0][0].toInt(),1);
        QSignalSpy filtered(data,&DataPane::operationFinished);
        data->openSavedView({{"filterColumn",0},{"filter",int(DataFilter::Equal)},{"value",1},{"sortColumn",0}});
        QTRY_COMPARE(filtered.count(),1);QCOMPARE(data->cachedRows().rows.size(),1);
        tabs->setCurrentWidget(pane);auto sql=pane->editor->toPlainText();sql.replace("SELECT 1 AS id","SELECT 8 AS id");
        pane->editor->setPlainText(sql);QTRY_VERIFY(pane->save->isEnabled());pane->save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!pane->dirty(),5000);QTRY_VERIFY_WITH_TIMEOUT(pane->query->isEnabled(),5000);
        QVERIFY(!data->isLoaded());data->requestRefresh();QTRY_VERIFY(data->isLoaded());
        QCOMPARE(data->cachedRows().rows.size(),1);QCOMPARE(data->cachedRows().rows[0][0].toInt(),8);
        QCOMPARE(data->findChild<QComboBox*>("dataFilterColumn")->currentData().toInt(),-1);
        QCOMPARE(data->findChild<QComboBox*>("dataSortColumn")->currentData().toInt(),-1);
        ConnectionProfile p;p.database=QDir(own.path()).filePath("sqlite-fixture.db");auto db=connectDatabase(p);
        QCOMPARE(db->execute("SELECT id FROM queried_view_owned",{},cancellation()).rows[0][0].toInt(),8);
        // A refresh requested during a different catalog read must remain queued.
        auto* service=window.findChild<QueryService*>();QVERIFY(service);
        QTRY_VERIFY(!service->busy());
        QVERIFY(db->execute("CREATE VIEW extra_view_owned AS SELECT 9 AS id",{},cancellation()).error.isEmpty());
        p.id=pane->profileId;const auto folder=views->data(0,Qt::UserRole+2).value<CatalogNode>();
        QVERIFY(service->catalog(p,folder,"unrelated-view-catalog-owned",true));QVERIFY(service->catalogBusy());
        auto* navigation=window.findChild<NavigationPane*>();QVERIFY(navigation);
        navigation->refreshFolder(pane->profileId,pane->baseline.node,"views");
        QTRY_COMPARE_WITH_TIMEOUT(views->childCount(),2,5000);
    }
    void viewDefinitionEditorSavesAndRestoresItsDraft(){
        using namespace quesail;QTemporaryDir own;{MainWindow window(withSqliteFixture(own.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);QTreeWidgetItem* views=nullptr;for(int i=0;i<database->childCount();++i)if(database->child(i)->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=database->child(i);QVERIFY(views);tree->setCurrentItem(views);bool invoked=false;QTimer::singleShot(40,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->text()=="新建视图"){action->trigger();invoked=true;break;}menu->close();});QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(views).center()));QVERIFY(invoked);auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);pane->name->setText("view_ui_owned");QVERIFY(pane->editor->toPlainText().contains("view_ui_owned"));QSignalSpy done(&window,&MainWindow::queryFinished);pane->save->click();QTRY_VERIFY_WITH_TIMEOUT(pane->baseline.exists,3000);QVERIFY(pane->loaded);auto definition=pane->editor->toPlainText();definition.replace("SELECT 1 AS id","SELECT 3 AS id");pane->editor->setPlainText(definition);QVERIFY(pane->dirty());QTest::qWait(50);QTRY_VERIFY(pane->reload->isEnabled());window.close();QVERIFY(!window.isVisible());}
        MainWindow restored(withSqliteFixture(own.path()));auto* pane=restored.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);QVERIFY(pane->dirty());QVERIFY(pane->editor->toPlainText().contains("SELECT 3 AS id"));ConnectionProfile p;p.database=QDir(own.path()).filePath("sqlite-fixture.db");auto db=connectDatabase(p);QCOMPARE(db->execute("SELECT id FROM view_ui_owned",{},cancellation()).rows[0][0].toInt(),1);
    }
    void runRealQueryAndOpenTable() {
        QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
        auto *initialEditor = window.findChild<SqlEditor*>("sqlEditor");
        QVERIFY(initialEditor);
        initialEditor->setPlainText("SELECT * FROM orders ORDER BY id LIMIT 100;");
        auto* run = window.findChild<QToolButton*>("runQuery"); QVERIFY(run);
        QSignalSpy finished(&window, &MainWindow::queryFinished);
        QTest::mouseClick(run, Qt::LeftButton);
        QVERIFY(!run->isEnabled()); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        auto* table = window.findChild<QTableView*>("resultTable"); QVERIFY(table);
        QCOMPARE(table->model()->rowCount(), 100); QCOMPARE(table->model()->columnCount(), 6); QVERIFY(run->isEnabled());
        auto* tree = window.findChild<QTreeWidget*>("connectionTree"); QVERIFY(tree); QCOMPARE(tree->topLevelItemCount(), 1);
        auto* root=tree->topLevelItem(0); QCOMPARE(root->childCount(),0);
        root->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
        auto* database=root->child(0); QCOMPARE(database->text(0),QString("main"));
        database->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);
        auto* tables=database->child(0); tables->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(),2,3000);
        auto* orders=tables->child(1); QCOMPARE(orders->text(0),QString("orders"));
        orders->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(orders->childCount(),5,3000);
        auto* columns=orders->child(0); columns->setExpanded(true); QTRY_VERIFY_WITH_TIMEOUT(columns->childCount()>0,3000);
        QVERIFY(columns->child(0)->text(0).startsWith("id INTEGER"));
        QVERIFY(columns->childCount() > 1);
        // Column artwork is drawn in the branch gutter, with no item decoration.
        QVERIFY(columns->child(0)->icon(0).isNull());
        QVERIFY(columns->child(1)->icon(0).isNull());
        const auto primary = columns->child(0)->data(0, Qt::UserRole+2).value<quesail::CatalogNode>();
        const auto regular = columns->child(1)->data(0, Qt::UserRole+2).value<quesail::CatalogNode>();
        QVERIFY(primary.tableProperties.value("primaryKeyColumn").toBool());
        QVERIFY(!regular.tableProperties.value("primaryKeyColumn").toBool());
        if(!qEnvironmentVariableIsEmpty("QUESAIL_UI_SCREENSHOT")) QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_UI_SCREENSHOT")));
        auto* tabs = window.findChild<QTabWidget*>("queryTabs"); QVERIFY(tabs);
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"), Qt::LeftButton); QCOMPARE(tabs->count(), 2);
        run=tabs->currentWidget()->findChild<QToolButton*>("runQuery");
        auto* editor = tabs->currentWidget()->findChild<SqlEditor*>(); QVERIFY(editor); editor->setPlainText("SELECT NULL AS n, 'hello' AS greeting");
        QTest::mouseClick(run, Qt::LeftButton); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 3000);
        auto* second = tabs->currentWidget()->findChild<QTableView*>(); QCOMPARE(second->model()->index(0, 0).data().toString(), QString("NULL"));
        QCOMPARE(second->model()->index(0, 1).data().toString(), QString("hello"));
        editor->setPlainText("select 1 from orders where id = 1");
        QTest::mouseClick(tabs->currentWidget()->findChild<QToolButton*>("formatQuery"), Qt::LeftButton); QTRY_VERIFY(editor->toPlainText().contains('\n'));
        editor->setPlainText("SELECT * FROM not_a_table"); QTest::mouseClick(run, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 3, 3000);
        auto* messages = tabs->currentWidget()->findChild<QPlainTextEdit*>("queryMessages"); QVERIFY(messages->toPlainText().contains("执行失败"));
        auto* error=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(error);QVERIFY(error->isVisible());QVERIFY(error->findChild<QPlainTextEdit*>("databaseErrorDetails")->toPlainText().contains("not_a_table"));
        auto* copy=error->findChild<QPushButton*>("copyDatabaseError");QVERIFY(copy);copy->click();
        QTRY_VERIFY(QApplication::clipboard()->text().contains("not_a_table"));
    }
    void groupsCanBeCreatedRenamedAndMoved() {
        QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
        auto* create=window.findChild<QAction*>("menuNewGroup"); QVERIFY(create);
        QTimer::singleShot(30,&window,[] {
            if (auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) { dialog->setTextValue("Development"); dialog->accept(); }
        });
        create->trigger();
        quesail::ProfileStore store(directory.filePath("quesail.sqlite"));
        auto saved=store.loadWorkspace(); QCOMPARE(saved.groups.size(),1); QCOMPARE(saved.groups[0].name,QString("Development"));
        auto* tree=window.findChild<QTreeWidget*>("connectionTree"); QCOMPARE(tree->topLevelItemCount(),2);
        auto* profile=tree->topLevelItem(1); tree->setCurrentItem(profile);
        bool moved=false;
        QTimer::singleShot(30,&window,[&] {
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget()); if(!menu) return;
            for(auto* action:menu->findChildren<QMenu*>()) if(action->title()=="移动到分组") {
                for(auto* target:action->actions()) if(target->text()=="Development") { target->trigger(); moved=true; break; }
                break;
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(profile).center()));
        QVERIFY(moved); saved=store.loadWorkspace(); QCOMPARE(saved.connections[0].groupId,saved.groups[0].id);
        QCOMPARE(tree->topLevelItemCount(),1); auto* group=tree->topLevelItem(0); QCOMPARE(group->childCount(),1); tree->setCurrentItem(group);
        bool renamed=false;
        QTimer::singleShot(30,&window,[&] {
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget()); if(!menu) return;
            for(auto* action:menu->actions()) if(action->text()=="重命名分组") {
                QTimer::singleShot(30,&window,[&] {
                    if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {dialog->setTextValue("Production");dialog->accept();renamed=true;}
                }); action->trigger();break;
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(group).center()));
        QTRY_VERIFY(renamed); QCOMPARE(store.loadWorkspace().groups[0].name,QString("Production"));
        MainWindow restored(withSqliteFixture(directory.path())); auto* restoredTree=restored.findChild<QTreeWidget*>("connectionTree");
        QCOMPARE(restoredTree->topLevelItemCount(),1); QCOMPARE(restoredTree->topLevelItem(0)->text(0),QString("Production")); QCOMPARE(restoredTree->topLevelItem(0)->childCount(),1);

        bool deleted = false;
        QTimer::singleShot(30, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto *action : menu->actions()) {
                if (action->text() != "删除分组（保留连接）") continue;
                action->trigger();
                deleted = true;
                break;
            }
            menu->close();
        });
        group = tree->topLevelItem(0);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(group).center()));
        QVERIFY(deleted);
        saved = store.loadWorkspace();
        QVERIFY(saved.groups.isEmpty());
        QCOMPARE(saved.connections.size(), 1);
        QVERIFY(saved.connections[0].groupId.isEmpty());
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0)->text(0), saved.connections[0].name);
    }

    void navigationDragSortsGroupsAndMovesConnections() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ProfileStore store(localStorePath(directory.path()));
        WorkspaceProfiles workspace;
        workspace.groups = {{"g1", "Group 1"}, {"g2", "Group 2"}};
        auto add = [&](const QString &id, const QString &group) {
            ConnectionProfile profile;
            profile.id = profile.name = id;
            profile.groupId = group;
            profile.database = directory.filePath(id + ".sqlite");
            workspace.connections.push_back(profile);
        };
        add("a", "g1");
        add("x", {});
        add("other", "g2");
        add("b", "g1");
        add("y", {});
        store.saveWorkspace(workspace);

        const auto profileOrder = [](const WorkspaceProfiles &state, const QString &group) {
            QStringList ids;
            for (const auto &profile : state.connections)
                if (profile.groupId == group)
                    ids << profile.id;
            return ids;
        };

        {
            MainWindow window(withSqliteFixture(directory.path()));
            window.show();
            auto *tree = window.findChild<QTreeWidget *>("connectionTree");
            QVERIFY(tree);
            QCOMPARE(tree->topLevelItemCount(), 5);
            auto *group1 = tree->topLevelItem(0);
            auto *group2 = tree->topLevelItem(1);
            auto *demo = tree->topLevelItem(2);
            auto *x = tree->topLevelItem(3);
            auto *y = tree->topLevelItem(4);
            auto *a = group1->child(0);
            auto *b = group1->child(1);
            QVERIFY(a && b);
            const auto drag = [&](QTreeWidgetItem *source, QTreeWidgetItem *target, bool after) {
                tree->setCurrentItem(source);
                auto *view = static_cast<quesail::ui::ObjectTree *>(tree);
                std::unique_ptr<QMimeData> data(tree->model()->mimeData({view->indexFromItem(source)}));
                if (!data)
                    return false;
                QPoint point(100, tree->viewport()->height() - 30);
                if (target) {
                    const auto rect = tree->visualItemRect(target);
                    point = {rect.center().x(), after ? rect.bottom() - 1 : rect.top() + 1};
                }
                QDragEnterEvent enter(point, Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(tree->viewport(), &enter);
                if (!enter.isAccepted())
                    return false;
                QDragMoveEvent move(point, Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(tree->viewport(), &move);
                QDropEvent drop(QPointF(point), Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(tree->viewport(), &drop);
                return move.isAccepted() && drop.isAccepted();
            };

            QVERIFY(!drag(group2, x, true));
            QVERIFY(drag(group1, group2, true));
            QCOMPARE(tree->topLevelItem(0), group2);
            QCOMPARE(tree->topLevelItem(1), group1);
            QVERIFY(group1->isExpanded());
            QVERIFY(drag(b, a, false));
            QCOMPARE(group1->child(0), b);

            demo->setExpanded(true);
            QTRY_VERIFY(demo->childCount() > 0);
            auto *database = demo->child(0);
            auto *view = static_cast<quesail::ui::ObjectTree *>(tree);
            const QPersistentModelIndex databaseIndex(view->indexFromItem(database));
            QVERIFY(!drag(database, x, false));
            QVERIFY(drag(y, demo, false));
            QCOMPARE(tree->topLevelItem(0), group2);
            QCOMPARE(tree->topLevelItem(1), group1);
            QCOMPARE(tree->topLevelItem(2), y);
            QCOMPARE(tree->topLevelItem(3), demo);
            QVERIFY(demo->isExpanded());
            QCOMPARE(view->itemFromIndex(databaseIndex), database);
            QCOMPARE(tree->currentItem(), y);

            auto *other = group2->child(0);
            QVERIFY(drag(b, other, false));
            QCOMPARE(group1->childCount(), 1);
            QCOMPARE(group2->child(0), b);
            QCOMPARE(group2->child(1), other);

            group2->setExpanded(false);
            QVERIFY(drag(demo, group2, false));
            QVERIFY(group2->isExpanded());
            QVERIFY(demo->isExpanded());
            QCOMPARE(demo->child(0), database);
            QCOMPARE(group2->child(2), demo);

            QVERIFY(drag(b, y, false));
            QCOMPARE(tree->topLevelItem(2), b);
            QVERIFY(drag(demo, nullptr, true));
            QCOMPARE(tree->topLevelItem(5), demo);
            QVERIFY(demo->isExpanded());
            QCOMPARE(demo->child(0), database);
        }

        const auto saved = store.loadWorkspace();
        QCOMPARE(saved.groups[0].id, QString("g2"));
        QCOMPARE(saved.groups[1].id, QString("g1"));
        QCOMPARE(profileOrder(saved, {}), (QStringList{"b", "y", "x", "sqlite-fixture"}));
        QCOMPARE(profileOrder(saved, "g1"), (QStringList{"a"}));
        QCOMPARE(profileOrder(saved, "g2"), (QStringList{"other"}));

        MainWindow restored(withSqliteFixture(directory.path()));
        auto *tree = restored.findChild<QTreeWidget *>("connectionTree");
        QCOMPARE(tree->topLevelItem(0)->text(0), QString("Group 2"));
        QCOMPARE(tree->topLevelItem(1)->child(0)->text(0), QString("a"));
        QCOMPARE(tree->topLevelItem(2)->text(0), QString("b"));
    }


    void tableMenusRenameKeepDataContextAndRequireTypedDropConfirmation() {
        QTemporaryDir directory;quesail::ConnectionProfile p;p.database=quesail::test::sqliteFixture(directory.path());auto db=quesail::connectDatabase(p);db->execute("CREATE TABLE ui_actions(id INTEGER PRIMARY KEY,label TEXT)",{},quesail::cancellation());db->execute("INSERT INTO ui_actions VALUES(1,'owned')",{},quesail::cancellation());
        MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),3,3000);auto* object=folder->child(2);QCOMPARE(object->text(0),QString("ui_actions"));tree->scrollToItem(object);QSignalSpy loaded(&window,&MainWindow::queryFinished);tree->itemDoubleClicked(object,0);QTRY_COMPARE_WITH_TIMEOUT(loaded.count(),1,3000);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QVERIFY(data->isLoaded());
        bool renamed=false;
        QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="重命名"){QTimer::singleShot(20,&window,[&]{auto* dialog=window.findChild<TableTaskDialog*>("tableTaskDialog");if(!dialog)return;dialog->findChild<QLineEdit*>("taskTargetName")->setText("ui_renamed");dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();renamed=true;});a->trigger();break;}menu->close();});
        QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(object).center());QTRY_VERIFY(renamed);QCOMPARE(data->tabTitle(), QString("ui_renamed · 数据"));QCOMPARE(tabs->tabText(tabs->indexOf(data)), data->tabTitle());QVERIFY(!data->isLoaded());QTRY_COMPARE_WITH_TIMEOUT(folder->child(2)->text(0),QString("ui_renamed"),3000);auto *refresh = data->findChild<QToolButton *>("refreshData");QVERIFY(refresh);QTRY_VERIFY_WITH_TIMEOUT(refresh->isEnabled(),3000);QTest::mouseClick(refresh,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(loaded.count(),2,3000);QVERIFY(data->isLoaded());QCOMPARE(data->cachedRows().rows.size(),1);
        // Refreshing tables must not change the database's open/close state.
        bool hasClose=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="关闭数据库")hasClose=true;menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(database).center());QTRY_VERIFY(hasClose);
        object=folder->child(2);QCOMPARE(object->text(0),QString("ui_renamed"));tree->scrollToItem(object);bool confirmed=false;
        QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="删除表"){QTimer::singleShot(20,&window,[&]{auto* dialog=window.findChild<TableTaskDialog*>("tableTaskDialog");if(!dialog)return;auto* ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(!ok->isEnabled());dialog->findChild<QLineEdit*>("taskConfirmName")->setText("ui_renamed");QVERIFY(ok->isEnabled());ok->click();confirmed=true;});a->trigger();break;}menu->close();});
        QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(object).center());QTRY_VERIFY(confirmed);QVERIFY(!db->tables().contains("ui_renamed"));QCOMPARE(tabs->count(),1);
    }
    void tableGroupingAndFilteredViewConfigurationsPersistLocally() {
        QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),2,3000);auto* customers=folder->child(0);tree->scrollToItem(customers);
        QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="管理组"){QTimer::singleShot(20,&window,[]{if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){dialog->setTextValue("Owned group");dialog->accept();}});a->menu()->actions()[0]->trigger();break;}menu->close();});
        QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_COMPARE(folder->child(0)->text(0),QString("Owned group"));auto* group=folder->child(0);QCOMPARE(group->childCount(),1);
        QCOMPARE(group->data(0, Qt::AccessibleDescriptionRole).toString(), QString("1"));
        QCOMPARE(folder->data(0, Qt::AccessibleDescriptionRole).toString(), QString("2"));
        customers=group->child(0);QCOMPARE(customers->text(0),QString("customers"));group->setExpanded(true);tree->scrollToItem(customers);
        tree->itemDoubleClicked(customers,0);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(),3000);
        auto *column = data->findChild<QComboBox *>("dataFilterColumn");auto *operation = data->findChild<QComboBox *>("dataFilterOperator");column->setCurrentIndex(column->findData(0));operation->setCurrentIndex(operation->findData(int(quesail::DataFilter::Equal)));data->findChild<QLineEdit *>("dataFilterValue")->setText("1");QTest::mouseClick(data->findChild<QToolButton *>("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(data->cachedRows().rows.size(),1,3000);
        bool saved=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="通过配置文件打开表"){for(auto* child:a->menu()->actions())if(child->text()=="保存当前筛选为配置"){QTimer::singleShot(20,&window,[]{if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){dialog->setTextValue("Only customer 1");dialog->accept();}});child->trigger();saved=true;break;}break;}menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_VERIFY(saved);
        quesail::LocalStore settings(quesail::localStorePath(directory.path()));auto stored=settings.document("table-views");QVERIFY(stored);auto bytes=*stored;QVERIFY(bytes.contains("Owned group"));QVERIFY(bytes.contains("Only customer 1"));QVERIFY(!bytes.contains("password"));
        bool opened=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="通过配置文件打开表"){for(auto* child:a->menu()->actions())if(child->text()=="Only customer 1"){child->trigger();opened=true;break;}break;}menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_VERIFY(opened);auto* restored=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(restored!=data);QTRY_VERIFY_WITH_TIMEOUT(restored->isLoaded(),3000);QCOMPARE(restored->viewSettings()["filter"].toInt(), int(quesail::DataFilter::Equal));QCOMPARE(restored->cachedRows().rows.size(),1);

        bool deleted = false;
        QTimer::singleShot(20, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto *action : menu->actions()) {
                if (action->text() != "删除组（保留表）") continue;
                action->trigger();
                deleted = true;
                break;
            }
            menu->close();
        });
        QTest::mouseClick(tree->viewport(), Qt::RightButton, Qt::NoModifier,
                          tree->visualItemRect(group).center());
        QTRY_VERIFY(deleted);
        const auto afterDelete = settings.document("table-views");
        QVERIFY(afterDelete);
        QVERIFY(!afterDelete->contains("Owned group"));
        QVERIFY(afterDelete->contains("Only customer 1"));
        QCOMPARE(folder->child(0)->text(0), QString("customers"));
        QCOMPARE(restored->cachedRows().rows.size(), 1);
    }
    void navigationMultiSelectStaysInsideOneDirectory() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database=quesail::test::sqliteFixture(directory.path());
        auto db=connectDatabase(profile);
        auto token=cancellation();
        for (const auto* name : {"choose_a","choose_b","choose_c"})
            QVERIFY(db->execute(QString("CREATE TABLE %1(id INTEGER)").arg(name),{},token).error.isEmpty());
        QVERIFY(db->execute("CREATE VIEW choose_other AS SELECT 1",{},token).error.isEmpty());
        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1100,900);
        window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        QVERIFY(tree);
        auto* connection=tree->topLevelItem(0);
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(),1);
        auto* database=connection->child(0);
        database->setExpanded(true);
        QTRY_COMPARE(database->childCount(),5);
        auto* tables=database->child(0);
        auto* views=database->child(1);
        tables->setExpanded(true);
        views->setExpanded(true);
        QTRY_VERIFY(views->childCount()>0);
        const auto pick=[&](QTreeWidgetItem* parent,const QString& name) -> QTreeWidgetItem* {
            for (int i=0;i<parent->childCount();++i)
                if (parent->child(i)->text(0)==name) return parent->child(i);
            return nullptr;
        };
        QTRY_VERIFY(pick(tables,"choose_c") && pick(views,"choose_other"));
        auto* a=pick(tables,"choose_a");
        auto* b=pick(tables,"choose_b");
        auto* c=pick(tables,"choose_c");
        auto* other=pick(views,"choose_other");
        const auto click=[&](QTreeWidgetItem* item, Qt::KeyboardModifiers modifiers) {
            tree->scrollToItem(item);
            QTest::mouseClick(tree->viewport(),Qt::LeftButton,modifiers,tree->visualItemRect(item).center());
        };
        click(a,Qt::NoModifier);
        click(c,Qt::ControlModifier);
        QCOMPARE(tree->selectedItems().size(),2);
        const auto selectedNames=[&] {
            QStringList names;
            for (auto* selected : tree->selectedItems()) names << selected->text(0);
            names.sort();
            return names;
        };
        QCOMPARE(selectedNames(), QStringList({"choose_a","choose_c"}));
        click(other,Qt::ControlModifier);
        QCOMPARE(selectedNames(), QStringList({"choose_a","choose_c"}));
        click(a,Qt::NoModifier);
        click(c,Qt::ShiftModifier);
        QCOMPARE(selectedNames(), QStringList({"choose_a","choose_b","choose_c"}));
        click(other,Qt::ShiftModifier);
        QCOMPARE(selectedNames(), QStringList({"choose_a","choose_b","choose_c"}));

        bool batchMenu = false;
        QTimer::singleShot(40,&window,[&] {
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            auto* generate=menu->findChild<QMenu*>("contextGenerateBatchSql");
            batchMenu=generate && menu->findChild<QMenu*>("contextExportBatchSql") &&
                menu->findChild<QAction*>("contextBatchDrop");
            if (batchMenu)
                for (auto* action : generate->actions())
                    if (action->text()=="SELECT") { action->trigger(); break; }
            menu->close();
        });
        tree->scrollToItem(b);
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                  Q_ARG(QPoint,tree->visualItemRect(b).center()));
        QVERIFY(batchMenu);
        QCOMPARE(tree->selectedItems().size(),3);
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(tabs);
        QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
                    qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("choose_c"));
        const auto draft=qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText();
        QVERIFY(draft.contains("choose_a") && draft.contains("choose_b"));
    }

    void tableNavigationUsesFocusedPreviewAndStructure() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile fixture;
        fixture.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(fixture);
        const auto cancel = cancellation();
        QVERIFY(db->execute("CREATE TABLE preview_owned(id INTEGER PRIMARY KEY)", {}, cancel).error.isEmpty());
        QVERIFY(db->execute("WITH RECURSIVE ids(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM ids WHERE n<103) "
                            "INSERT INTO preview_owned SELECT n FROM ids", {}, cancel).error.isEmpty());
        db.reset();

        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1100, 760);
        window.show();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* navigation = window.findChild<NavigationPane*>();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        QVERIFY(tree && navigation && tabs);
        auto* query = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(query && query->resultTabs->isTabVisible(query->resultTabs->indexOf(query->messages)));
        auto* connection = navigation->connectionItem("sqlite-fixture");
        QVERIFY(connection);
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto* database = connection->child(0);
        database->setExpanded(true);
        const auto tablesFolder = [&] {
            return navigation->findCatalogItem("sqlite-fixture", [](const CatalogNode& node) {
                return node.kind == "tables";
            });
        };
        QTRY_VERIFY(tablesFolder());
        tablesFolder()->setExpanded(true);
        const auto target = [&] {
            return navigation->findCatalogItem("sqlite-fixture", [](const CatalogNode& node) {
                return node.kind == "table" && node.object == "preview_owned";
            });
        };
        QTRY_VERIFY(target());
        const auto invokeMenu = [&](const QString& label, bool ddl = false) {
            auto* table = target();
            if (!table) return false;
            tree->setCurrentItem(table);
            bool invoked = false;
            QTimer::singleShot(30, &window, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu) return;
                auto* commands = ddl ? menu->findChild<QMenu*>("contextGenerateSql") : menu;
                if (!commands) { menu->close(); return; }
                for (auto* action : commands->actions())
                    if (action->text() == label && action->isEnabled()) {
                        invoked = true;
                        action->trigger();
                        break;
                    }
                menu->close();
            });
            tree->scrollToItem(table);
            QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                      Q_ARG(QPoint, tree->visualItemRect(table).center()));
            return invoked;
        };
        const auto visibleResultPages = [](const QueryPane& pane) {
            int visible = 0;
            for (int i = 0; i < pane.resultTabs->count(); ++i)
                visible += pane.resultTabs->isTabVisible(i);
            return visible;
        };

        QVERIFY(invokeMenu("CREATE",true));
        QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
            qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("CREATE TABLE"));
        QVERIFY(invokeMenu("DROP",true));
        QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
            qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("DROP TABLE"));
        db = connectDatabase(fixture);
        QCOMPARE(db->execute("SELECT count(*) FROM preview_owned",{},cancel).rows.value(0).value(0).toInt(),103);
        db.reset();

        QVERIFY(invokeMenu("打开表"));
        auto* data = qobject_cast<DataPane*>(tabs->currentWidget());
        QVERIFY(data);
        QTRY_VERIFY(data->isLoaded());
        QCOMPARE(data->tableNode().object, QString("preview_owned"));

        QVERIFY(invokeMenu("打开表（快速）"));
        auto* preview = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(preview && preview->kind == WorkspaceTabKind::Preview);
        QTRY_COMPARE(preview->model->rowCount(), 100);
        QCOMPARE(visibleResultPages(*preview), 1);
        QVERIFY(preview->resultTabs->tabBar()->isHidden());
        QVERIFY(preview->editor->isReadOnly());
        QVERIFY(preview->findChild<QWidget*>("queryViewToolbar")->isHidden());
        QVERIFY(preview->findChild<QToolButton*>("queryResultFilter")->isVisible());
        QVERIFY(preview->exportButton->isVisible());

        QVERIFY(invokeMenu("查看定义 / 结构"));
        auto* definition = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(definition && definition->kind == WorkspaceTabKind::Definition);
        const auto source = [&] {
            return definition->resultTabs->currentWidget()->findChild<SqlReadOnlyView*>("returnedDefinitionSql");
        };
        QTRY_VERIFY(source());
        QVERIFY(source()->toPlainText().contains("CREATE TABLE preview_owned"));
        QCOMPARE(visibleResultPages(*definition), 1);
        QVERIFY(definition->resultTabs->tabBar()->isHidden());
        QVERIFY(definition->exportButton->isHidden());

        QueryOutcome columns;
        columns.result.columns = {"column_name", "data_type"};
        columns.result.rows = {{"id", "INTEGER"}};
        columns.results = {columns.result};
        definition->applyOutcome(columns, "1 行", nullptr);
        QCOMPARE(definition->resultTabs->currentWidget(), static_cast<QWidget *>(definition->table));
        QCOMPARE(visibleResultPages(*definition), 1);
        QueryOutcome failure;
        failure.result.error = "目录权限不足";
        definition->applyOutcome(failure, QueryPane::resultSummary(failure.result), nullptr);
        QVERIFY(definition->summary->text().contains(failure.result.error));
        QVERIFY(!definition->resultTabs->isTabVisible(definition->resultTabs->indexOf(definition->messages)));
    }

    void navigationObjectPropertiesAndConfirmedDropUseTheSelectedView() {
        using namespace quesail;
        QTemporaryDir directory;
        auto token = cancellation();
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        QVERIFY(db->execute("CREATE VIEW object_properties_owned AS SELECT 93 AS number", {}, token).error.isEmpty());
        QVERIFY(db->execute("CREATE VIEW object_preserved_owned AS SELECT 95 AS number", {}, token).error.isEmpty());
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        QVERIFY(tree);
        auto* connection = tree->topLevelItem(0);
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto* database = connection->child(0);
        database->setExpanded(true);
        QTRY_COMPARE(database->childCount(), 5);
        auto viewFolder = database->child(1);
        QCOMPARE(viewFolder->data(0, Qt::UserRole + 2).value<CatalogNode>().kind, QString("views"));
        viewFolder->setExpanded(true);
        const auto findTarget = [&]() -> QTreeWidgetItem* {
            for (int i = 0; i < viewFolder->childCount(); ++i)
                if (viewFolder->child(i)->text(0) == "object_properties_owned") return viewFolder->child(i);
            return nullptr;
        };
        QTRY_VERIFY(findTarget());
        const auto invokeMenu = [&](const QString& id) {
            bool invoked = false;
            QTimer::singleShot(40, &window, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu) return;
                if (auto* action = menu->findChild<QAction*>(id); action && action->isEnabled()) {
                    invoked = true;
                    action->trigger();
                }
                menu->close();
            });
            QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                      Q_ARG(QPoint, tree->visualItemRect(findTarget()).center()));
            return invoked;
        };
        QVERIFY(invokeMenu("contextObjectProperties"));
        auto* properties = window.findChild<QDialog*>("objectPropertiesDialog");
        QVERIFY(properties);
        auto* sql = properties->findChild<QPlainTextEdit*>("objectPropertiesSql");
        QVERIFY(sql);
        QTRY_VERIFY(sql->toPlainText().contains("SELECT 93"));
        const auto* model = properties->findChild<QTableView*>("objectPropertiesGrid")->model();
        QCOMPARE(model->index(0, 1).data().toString(), QString("object_properties_owned"));
        QVERIFY(!window.findChild<SourcePane*>());
        properties->close();
        QSignalSpy modified(&window, &MainWindow::queryFinished);
        bool correctPreview = false;
        QTimer confirmation;
        confirmation.setInterval(10);
        connect(&confirmation, &QTimer::timeout, &window, [&] {
            auto* dialog = window.findChild<QDialog*>("sourceDropDialog");
            if (!dialog || !dialog->isVisible()) return;
            confirmation.stop();
            auto* name = dialog->findChild<QLineEdit*>("confirmObjectDrop");
            auto* drop = dialog->findChild<QPushButton*>("executeObjectDrop");
            auto* preview = dialog->findChild<QPlainTextEdit*>("dropObjectSqlPreview");
            correctPreview = name && drop && !drop->isEnabled() && preview &&
                preview->toPlainText().contains("DROP VIEW") && preview->toPlainText().contains("object_properties_owned");
            if (!correctPreview) { dialog->reject(); return; }
            name->setText("object_properties_owned");
            drop->click();
        });
        confirmation.start();
        QVERIFY(invokeMenu("contextDropObject"));
        QVERIFY(correctPreview);
        QTRY_COMPARE(modified.size(), 1);
        QVERIFY(db->execute("SELECT name FROM sqlite_schema WHERE name='object_properties_owned'", {}, token).rows.isEmpty());
        QCOMPARE(db->execute("SELECT number FROM object_preserved_owned", {}, token).rows.front().front().toInt(), 95);
        QTRY_VERIFY(!findTarget());
    }

    void queryParameterDialogValidatesExecutesAndCancels() {
        using namespace quesail;
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
        QVERIFY(pane);
        pane->editor->setPlainText("SELECT CAST(:id AS INTEGER) AS result, :id AS repeated, ':skip' AS literal");
        QSignalSpy completed(&window, &MainWindow::queryFinished);
        const auto intercept = [&](std::function<void(QDialog*)> action) {
            auto* timer = new QTimer(&window);
            timer->setInterval(10);
            connect(timer, &QTimer::timeout, &window, [&, timer, action] {
                auto* dialog = window.findChild<QDialog*>("queryParameterDialog");
                if (!dialog || !dialog->isVisible()) return;
                timer->stop();
                timer->deleteLater();
                action(dialog);
            });
            timer->start();
        };
        bool validated = false;
        intercept([&](QDialog* dialog) {
            const auto values = dialog->findChildren<QLineEdit*>("queryParameterValue");
            const auto types = dialog->findChildren<QComboBox*>("queryParameterType");
            auto* run = dialog->findChild<QPushButton*>("confirmQueryParameterBindings");
            if (values.size() != 1 || types.size() != 1 || !run ||
                types.front()->currentData().toInt() != int(QueryParameterType::Integer)) {
                dialog->reject();
                return;
            }
            values.front()->setText("invalid");
            run->click();
            validated = dialog->isVisible() && !dialog->findChild<QLabel*>("queryParameterInputError")->text().isEmpty();
            values.front()->setText("42");
            run->click();
        });
        window.runCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(validated, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 5000);
        QCOMPARE(pane->model->result().rows.size(), 1);
        QCOMPARE(pane->model->result().rows.front().value(0).toInt(), 42);
        QCOMPARE(pane->model->result().rows.front().value(1).toInt(), 42);
        bool cancelled = false;
        intercept([&](QDialog* dialog) {
            cancelled = true;
            dialog->reject();
        });
        window.runCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(cancelled, 5000);
        QCOMPARE(completed.size(), 1);
    }

    void taskCenterRestoresGenerationAndTracksExportFile() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute("CREATE TABLE queued_generation(id INTEGER PRIMARY KEY, label TEXT)", {}, token).error.isEmpty());
        QMainWindow window;
        BackgroundTasks tasks(&window);
        quesail::ui::TaskCenter center(tasks, *window.statusBar(), window);
        window.show();
        QueryService service;
        const auto gate = cancellation();
        const auto blocker = tasks.submit({"等待测试", {}, QFileInfo(profile.database).canonicalFilePath(), {}},
            [gate](const TaskContext& task) {
                while (!gate->load() && !task.cancel->load()) QThread::msleep(4);
                return TaskResult{};
            });
        QVERIFY(!blocker.isEmpty());

        TableTask request;
        request.action = TableAction::GenerateData;
        request.node.kind = "table";
        request.node.schema = "main";
        request.node.object = "queued_generation";
        request.maxRows = 25;
        TableTaskDialog generation(profile, request, service, &window);
        QString generationId;
        connect(&generation, &TableTaskDialog::backgroundStarted, &window, [&](const QString& id) {
            generationId = id;
            center.rememberDialog(id, generation);
        });
        generation.show();
        auto* buttons = generation.findChild<QDialogButtonBox*>();
        auto* okay = buttons->button(QDialogButtonBox::Ok);
        QTRY_VERIFY(okay->isEnabled());
        okay->click();
        QVERIFY(!generationId.isEmpty());
        QCOMPARE(tasks.info(generationId)->state, TaskState::Queued);
        QVERIFY(!service.busy());
        QVERIFY(generation.findChild<QWidget*>("tableTaskProgress")->isVisible());
        generation.close();
        QVERIFY(!generation.isVisible());
        QCOMPARE(tasks.info(generationId)->state, TaskState::Queued);
        auto* taskCenter = window.findChild<QPushButton*>("taskCenterButton");
        QVERIFY(taskCenter && !taskCenter->icon().isNull());
        taskCenter->click();
        auto* list = window.findChild<QTableView*>("backgroundTaskList");
        QVERIFY(list->isVisible());
        list->selectRow(0);
        auto* restore = window.findChild<QPushButton*>("restoreTaskWindow");
        QVERIFY(restore->isEnabled());
        restore->click();
        QVERIFY(generation.isVisible());
        QCOMPARE(generation.findChild<QLineEdit*>("generationSize")->text(), QString("25"));
        buttons->button(QDialogButtonBox::Cancel)->click();
        QVERIFY(!generation.isVisible());
        gate->store(true);
        QTRY_COMPARE(tasks.info(generationId)->state, TaskState::Succeeded);
        QCOMPARE(tasks.info(generationId)->progress.done, qint64(25));
        QCOMPARE(db->execute("SELECT count(*) FROM queued_generation", {}, token).rows[0][0].toInt(), 25);

        request.action = TableAction::ExportCsv;
        request.path = directory.filePath("generated.csv");
        TableTaskDialog exporter(profile, request, service, &window);
        QString exportId;
        connect(&exporter, &TableTaskDialog::backgroundStarted, &window,
                [&](const QString& id) { exportId = id; });
        exporter.show();
        exporter.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        QVERIFY(!exportId.isEmpty());
        QTRY_COMPARE(tasks.info(exportId)->state, TaskState::Succeeded);
        QCOMPARE(tasks.info(exportId)->artifacts, QStringList{request.path});
        QFile exported(request.path);
        QVERIFY(exported.open(QIODevice::ReadOnly));
        QCOMPARE(exported.readAll().count('\n'), 26);
        list->selectRow(0);
        QVERIFY(window.findChild<QPushButton*>("openTaskFile")->isEnabled());
        QVERIFY(window.findChild<QPushButton*>("openTaskFolder")->isEnabled());
    }

    void dataGenerationAndReportsHaveWorkingNativeControls() {
        using namespace quesail;QTemporaryDir directory;ConnectionProfile p;p.database=quesail::test::sqliteFixture(directory.path());auto db=connectDatabase(p);db->execute("CREATE TABLE ui_generated(id INTEGER PRIMARY KEY,title TEXT UNIQUE NOT NULL,n INTEGER NOT NULL)",{},cancellation());QueryService service;TableTask task;task.node.kind="table";task.node.schema="main";task.node.object="ui_generated";task.action=TableAction::GenerateData;task.maxRows=3;
        TableTaskDialog dialog(p, task, service);
        dialog.show();
        auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        QTRY_VERIFY_WITH_TIMEOUT(ok->isEnabled(), 3000);
        auto* grid = dialog.findChild<QTableView*>("generationRules");
        QCOMPARE(grid->model()->rowCount(), 3);
        auto* size = dialog.findChild<QLineEdit*>("generationSize");
        auto* estimate = dialog.findChild<QPushButton*>("estimateGeneration");
        auto* message = dialog.findChild<QLabel*>("taskMessage");
        QVERIFY(size && estimate && message);
        size->setText("100,000,000,000,000");
        estimate->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("此规模仅估算"), 3000);
        QCOMPARE(db->execute("SELECT count(*) FROM ui_generated", {}, cancellation()).rows[0][0].toInt(), 0);
        size->setText("3");
        ok->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog.succeeded(), 3000);
        QCOMPARE(db->execute("SELECT count(*) FROM ui_generated", {}, cancellation()).rows[0][0].toInt(), 3);
        dialog.reject();
        task.action=TableAction::ReverseModel;auto model=runTableTask(p,task,cancellation());QVERIFY(model.applied);auto* report=new TableReportDialog(task,model);quesail::ui::applyTheme(report);report->show();auto* view=report->findChild<QGraphicsView*>("tableModelView");QVERIFY(view);QVERIFY(view->scene()->items().size()>=4);
        if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_MODEL_SCREENSHOT"))QVERIFY(report->grab().save(qEnvironmentVariable("QUESAIL_TABLE_MODEL_SCREENSHOT")));report->close();
        task.action=TableAction::BuildBI;task.dimension="title";auto result=runTableTask(p,task,cancellation());QVERIFY(result.applied);auto* chart=new TableReportDialog(task,result);quesail::ui::applyTheme(chart);chart->show();QVERIFY(chart->findChild<QWidget*>("distributionChart"));if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_BI_SCREENSHOT"))QVERIFY(chart->grab().save(qEnvironmentVariable("QUESAIL_TABLE_BI_SCREENSHOT")));chart->close();
    }
    void dataGenerationConfigurationsRoundTripWithoutWritingRows() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        QVERIFY(db->execute("CREATE TABLE preset_source(title TEXT NOT NULL, age INTEGER NOT NULL)",
                            {}, cancel).error.isEmpty());
        QVERIFY(db->execute("CREATE TABLE preset_target(age INTEGER NOT NULL, extra TEXT NOT NULL)",
                            {}, cancel).error.isEmpty());
        QueryService service;
        const auto storePath = localStorePath(directory.path());
        TableTask request;
        request.action = TableAction::GenerateData;
        request.node.kind = "table";
        request.node.schema = "main";
        request.node.object = "preset_source";

        const auto enterPreset = [&](TableTaskDialog& dialog, const char* id, bool naming) {
            auto* button = dialog.findChild<QPushButton*>(id);
            QVERIFY(button && button->isEnabled());
            QTimer answer;
            connect(&answer, &QTimer::timeout, &dialog, [&] {
                if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                    if (naming) prompt->setTextValue("Age distribution");
                    prompt->accept();
                }
            });
            answer.start(20);
            button->click();
        };
        const auto pickFile = [&](TableTaskDialog& dialog, const char* id, const QString& path) {
            auto* button = dialog.findChild<QPushButton*>(id);
            QVERIFY(button && button->isEnabled());
            QTimer answer;
            int attempts = 0;
            connect(&answer, &QTimer::timeout, &dialog, [&] {
                auto* picker = dialog.findChild<QFileDialog*>();
                if (!picker || !picker->isVisible()) return;
                if (++attempts > 80) { picker->reject(); return; }
                if (auto* name = picker->findChild<QLineEdit*>("fileNameEdit")) {
                    name->setText(path);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                }
            });
            answer.start(20);
            button->click();
        };
        const auto seed = QString("18446744073709551614");
        QJsonObject expectedRules;
        {
            TableTaskDialog dialog(profile, request, service, nullptr, storePath);
            dialog.show();
            QTRY_VERIFY(dialog.findChild<QPushButton*>("saveGenerationConfiguration")->isEnabled());
            dialog.findChild<QComboBox*>("generationSizeMode")->setCurrentIndex(1);
            dialog.findChild<QLineEdit*>("generationSize")->setText("1.5 TiB");
            dialog.findChild<QLineEdit*>("generationSeed")->setText(seed);
            auto* rules = dialog.findChild<QTableView*>("generationRules")->model();
            QCOMPARE(rules->rowCount(), 2);
            QVERIFY(rules->setData(rules->index(0, 3), "[A-Z]{3}-[0-9]{4}"));
            QVERIFY(rules->setData(rules->index(1, 3), "18..65"));
            QVERIFY(rules->setData(rules->index(1, 4), "偏低"));
            expectedRules = dialog.task().generationRules;
            enterPreset(dialog, "saveGenerationConfiguration", true);
            QVERIFY(dialog.findChild<QLabel*>("taskMessage")->text().contains("已保存"));
        }

        const auto configPath = directory.filePath("generation.json");
        {
            TableTaskDialog reopened(profile, request, service, nullptr, storePath);
            reopened.show();
            QTRY_VERIFY(reopened.findChild<QPushButton*>("selectGenerationConfiguration")->isEnabled());
            enterPreset(reopened, "selectGenerationConfiguration", false);
            QCOMPARE(reopened.findChild<QComboBox*>("generationSizeMode")->currentIndex(), 1);
            QCOMPARE(reopened.findChild<QLineEdit*>("generationSize")->text(), QString("1.5 TiB"));
            QCOMPARE(reopened.findChild<QLineEdit*>("generationSeed")->text(), seed);
            QCOMPARE(reopened.task().generationRules, expectedRules);
            pickFile(reopened, "exportGenerationConfiguration", configPath);
            QFile exported(configPath);
            QVERIFY(exported.open(QIODevice::ReadOnly));
            const auto json = QJsonDocument::fromJson(exported.readAll()).object();
            QCOMPARE(json.value("format").toString(), QString("quesail-data-generation"));
            QCOMPARE(json.value("seed").toString(), seed);
            QCOMPARE(json.value("rules").toObject(), expectedRules);
            QCOMPARE(json.size(), 6);
        }

        request.node.object = "preset_target";
        TableTaskDialog destination(profile, request, service, nullptr, storePath);
        destination.show();
        QTRY_VERIFY(destination.findChild<QPushButton*>("importGenerationConfiguration")->isEnabled());
        const auto defaultExtra = destination.task().generationRules.value("extra");
        pickFile(destination, "importGenerationConfiguration", configPath);
        QCOMPARE(destination.task().generation.size, QString("1.5 TiB"));
        QCOMPARE(destination.task().generationRules.value("age"), expectedRules.value("age"));
        QCOMPARE(destination.task().generationRules.value("extra"), defaultExtra);
        QVERIFY(!destination.task().generationRules.contains("title"));
        QVERIFY(destination.findChild<QLabel*>("taskMessage")->text().contains("1 条与当前表不匹配"));
        for (const auto& table : {"preset_source", "preset_target"})
            QCOMPARE(db->execute(QString("SELECT count(*) FROM ") + table, {}, cancel).rows[0][0].toInt(), 0);
    }
    void namespaceDialogCreatesFileAndConnectionAndKeepsFailureDraft() {
        QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);tree->setCurrentItem(root);
        bool requested=false,created=false;
        QTimer::singleShot(20,&window,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            auto* create=menu->findChild<QAction*>("contextNewDatabase");if(!create){menu->close();return;}requested=true;
            QTimer::singleShot(20,&window,[&]{
                auto* dialog=window.findChild<NamespaceDialog*>("namespaceDialog");if(!dialog)return;
                dialog->findChild<QLineEdit*>("namespaceName")->setText("Owned database");dialog->findChild<QLineEdit*>("namespaceFile")->setText(directory.filePath("created.db"));
                auto* preview=dialog->findChild<QPlainTextEdit*>("namespaceSqlPreview");QVERIFY(preview->toPlainText().contains("created.db"));
                QVERIFY(preview->isVisible());
                if (!qEnvironmentVariableIsEmpty("QUESAIL_NAMESPACE_SCREENSHOT"))
                    QVERIFY(dialog->grab().save(qEnvironmentVariable("QUESAIL_NAMESPACE_SCREENSHOT")));
                auto* ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(ok->isEnabled());ok->click();created=true;
            });
            create->trigger();menu->close();
        });
        QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(root).center());QTRY_VERIFY(requested);QTRY_VERIFY(created);
        quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profiles=store.load();auto found=std::find_if(profiles.begin(),profiles.end(),[](const auto& p){return p.name=="Owned database";});QVERIFY(found!=profiles.end());QCOMPARE(found->database,directory.filePath("created.db"));auto db=quesail::connectDatabase(*found);QVERIFY(db->tables().isEmpty());QCOMPARE(tree->topLevelItemCount(),2);
        quesail::QueryService service;quesail::ConnectionProfile p;NamespaceDialog failure(p,quesail::NamespaceKind::Database,service,&window);failure.findChild<QLineEdit*>("namespaceName")->setText("Existing");failure.findChild<QLineEdit*>("namespaceFile")->setText(found->database);failure.show();
        QTimer dismiss;connect(&dismiss,&QTimer::timeout,&failure,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->accept();});dismiss.start(20);
        failure.accept();QTRY_VERIFY_WITH_TIMEOUT(!service.busy(),3000);QVERIFY(failure.isVisible());QCOMPARE(failure.findChild<QLineEdit*>("namespaceName")->text(),QString("Existing"));QVERIFY(failure.findChild<QLabel*>("namespaceMessage")->text().contains("已存在"));
    }
    void firebirdNamespaceDialogPreviewsTheServerPathAndCharset() {
        quesail::QueryService service;
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::Firebird;
        profile.name = "Firebird fixture";
        profile.database = "/var/lib/firebird/data/current.fdb";
        NamespaceDialog dialog(profile,quesail::NamespaceKind::Database,service);
        dialog.show();
        auto* name = dialog.findChild<QLineEdit*>("namespaceName");
        auto* charset = dialog.findChild<QComboBox*>("namespaceCharset");
        auto* preview = dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");
        auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        QVERIFY(name && charset && preview && ok);
        QCOMPARE(charset->currentText(),QString("UTF8"));
        name->setText("relative/new.fdb");
        QVERIFY(!ok->isEnabled());
        name->setText("/var/lib/firebird/data/security5.fdb");
        QVERIFY(!ok->isEnabled());
        name->setText("/var/lib/firebird/data/new database.fdb");
        charset->setEditText("WIN1252");
        QVERIFY(ok->isEnabled());
        QVERIFY(preview->toPlainText().contains("CREATE DATABASE '/var/lib/firebird/data/new database.fdb'"));
        QVERIFY(preview->toPlainText().contains("DEFAULT CHARACTER SET WIN1252"));
        QVERIFY(!service.busy());
    }

    void namespaceDialogFiltersMySqlOptionsAndPreviewsSqlBelowForm() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_MYSQL_UI_PORT");
        if (port <= 0 || port > 65535)
            QSKIP("Set QUESAIL_TEST_MYSQL_UI_PORT to a disposable loopback MySQL instance");
        quesail::ConnectionProfile profile;
        profile.name = "本机 MySQL 测试";
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root";
        profile.tls = false;
        profile.credentialSource = quesail::CredentialSource::Passwordless;
        quesail::QueryService service;
        NamespaceDialog dialog(profile, quesail::NamespaceKind::Database, service);
        auto* name = dialog.findChild<QLineEdit*>("namespaceName");
        auto* charset = dialog.findChild<QComboBox*>("namespaceCharset");
        auto* collation = dialog.findChild<QComboBox*>("namespaceCollation");
        auto* preview = dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");
        auto* create = dialog.findChild<QPushButton*>("executeNamespaceCreate");
        dialog.show();
        QVERIFY(preview->isVisible() && preview->isReadOnly());
        QVERIFY(preview->mapTo(&dialog, QPoint{}).y() >
                collation->mapTo(&dialog, QPoint{}).y() + collation->height());
        QVERIFY(!create->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(charset->findText("utf8mb4") > 0, 5000);
        name->setText("workbench_dev");

        auto selectMatch = [](QComboBox* combo, const QString& query, const QString& expected) {
            auto* input = combo->lineEdit();
            auto* popup = combo->completer()->popup();
            input->setFocus();
            QTest::keyClicks(input, query);
            QTRY_VERIFY(popup->isVisible());
            QCOMPARE(popup->model()->rowCount(), 1);
            const auto match = popup->model()->index(0, 0);
            QCOMPARE(match.data().toString(), expected);
            QTest::mouseClick(popup->viewport(), Qt::LeftButton, Qt::NoModifier,
                              popup->visualRect(match).center());
            QCOMPARE(combo->currentText(), expected);
        };
        selectMatch(charset, "8MB4", "utf8mb4");
        QCOMPARE(collation->findText("latin1_swedish_ci"), -1);
        selectMatch(collation, "UNICODE_CI", "utf8mb4_unicode_ci");
        QCOMPARE(preview->toPlainText(),
                 QString("CREATE DATABASE `workbench_dev` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"));
        QVERIFY(create->isEnabled());
        if (!qEnvironmentVariableIsEmpty("QUESAIL_MYSQL_NAMESPACE_SCREENSHOT"))
            QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_MYSQL_NAMESPACE_SCREENSHOT")));

        charset->setEditText("LAT");
        QCOMPARE(collation->currentText(), QString("utf8mb4_unicode_ci"));
        charset->setEditText("LATIN1");
        QCOMPARE(collation->currentText(), QString("utf8mb4_unicode_ci"));
        QVERIFY(QMetaObject::invokeMethod(charset->lineEdit(), "editingFinished"));
        QVERIFY(collation->currentText().isEmpty());
        QVERIFY(collation->findText("latin1_swedish_ci") > 0);
        QCOMPARE(collation->findText("utf8mb4_unicode_ci"), -1);
        QVERIFY(!preview->toPlainText().contains("COLLATE"));
        charset->setCurrentIndex(0);
        QVERIFY(collation->findText("utf8mb4_unicode_ci") > 0);
        QCOMPARE(preview->toPlainText(), QString("CREATE DATABASE `workbench_dev`;"));
    }
    void namespaceMenusFollowDriverAndSeparateGroups() {
        QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);
        auto inspect=[&](QTreeWidgetItem* item,const QStringList& expected,bool enabled){
            bool checked=false;tree->scrollToItem(item);
            QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;QStringList labels;for(auto* a:menu->actions())labels<< (a->isSeparator()?"---":a->text());const auto* create=menu->findChild<QAction*>("contextNewSchema");const auto* drop=menu->findChild<QAction*>("contextDropNamespace");const auto* cascade=menu->findChild<QAction*>("contextCascadeDrop");const auto screenshot=qEnvironmentVariable("QUESAIL_MENU_SCREENSHOT");const bool captured=item!=root || screenshot.isEmpty() || menu->grab().save(screenshot);checked=true;menu->close();QCOMPARE(labels,expected);if(create)QCOMPARE(create->isEnabled(),enabled);if(drop)QCOMPARE(drop->isEnabled(),enabled);if(cascade)QCOMPARE(cascade->isEnabled(),enabled);QVERIFY(captured);});
            tree->setCurrentItem(item);QTest::keyClick(tree,Qt::Key_F10,Qt::ShiftModifier);QVERIFY(checked);
        };
        inspect(root,{"打开连接","---","编辑连接","新建连接","删除连接","复制连接","重命名","导出连接","---","新建数据库","新建查询","执行 SQL 文件","用户与权限","在连接中查找","---","管理组","---","刷新"},true);
        // Catalog fixtures only; never connect these profiles to any server.
        quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profiles=store.load();quesail::ConnectionProfile pg;pg.id="pg-menu-fixture";pg.name="PG fixture";pg.driver=quesail::DatabaseKind::PostgreSQL;pg.database="owned";pg.readOnly=true;profiles<<pg;store.save(profiles);
        MainWindow pgWindow(withSqliteFixture(directory.path()));pgWindow.show();tree=pgWindow.findChild<QTreeWidget*>("connectionTree");auto* parent=tree->topLevelItem(1);
        quesail::CatalogNode node;node.kind="database";node.name=node.database="owned";auto* database=new QTreeWidgetItem(parent,{node.name});database->setData(0,Qt::UserRole,pg.id);database->setData(0,Qt::UserRole+2,QVariant::fromValue(node));
        // Mark the parent loaded before expanding to avoid fixture network access.
        parent->setData(0,Qt::UserRole+3,true);parent->setExpanded(true);
        inspect(database,{"打开数据库","---","编辑数据库","新建数据库","新建 Schema","级联删除数据库","属性","---","新建查询","---","命令列","执行 SQL 文件","转储 SQL 文件","数据库字典","逆向到 ER 图","在数据库中查找","---","清空所有表数据","删除所有表","---","生成 SQL","刷新","复制名称"},false);
        node.kind="schema";node.name=node.schema="draft";database->setData(0,Qt::UserRole+2,QVariant::fromValue(node));
        inspect(database,{"打开 Schema","---","新建数据库","新建 Schema","删除 Schema","级联删除Schema","属性","---","新建查询","新建表","新建对象","---","命令列","执行 SQL 文件","转储 SQL 文件","数据库字典","逆向到 ER 图","在 Schema 中查找","---","清空所有表数据","删除所有表","---","生成 SQL","刷新","复制名称"},false);
    }
    void bulkTableMenusRequireExactConfirmation() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* navigation=window.findChild<NavigationPane*>("navigationPane");
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        auto* root=tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_VERIFY(root->childCount()>0);
        auto* database=root->child(0);
        for (const auto& name:{QString("contextClearAllTables"),QString("contextDropAllTables")}) {
            QMenu menu;
            navigation->populateContextMenu(&menu,database);
            auto* action=menu.findChild<QAction*>(name);
            QVERIFY(action && action->isEnabled());
            bool checked=false;
            QTimer respond;
            connect(&respond,&QTimer::timeout,&window,[&]{
                auto* dialog=window.findChild<QDialog*>("bulkTableConfirmation");
                if (!dialog || !dialog->isVisible()) return;
                const auto close=qScopeGuard([&]{dialog->reject();});
                auto* input=dialog->findChild<QLineEdit*>("bulkTableConfirmName");
                auto* execute=dialog->findChild<QPushButton*>("executeBulkTablePlan");
                auto* method=dialog->findChild<QComboBox*>("bulkTableMethod");
                QVERIFY(input && execute && method);
                QVERIFY(!execute->isEnabled());
                QCOMPARE(method->currentText(),QString("DELETE（默认）"));
                input->setText("wrong");
                QVERIFY(!execute->isEnabled());
                input->setText("main");
                QVERIFY(execute->isEnabled());
                checked=true;
            });
            respond.start(10);
            action->trigger();
            QTRY_VERIFY(checked);
        }
    }
    void databaseSearchControlsFollowConnectionKind() {
        QTemporaryDir directory;
        quesail::ConnectionProfile demo;
        demo.id = "sqlite-fixture";
        demo.name = "SQLite test fixture";
        demo.database = quesail::test::sqliteFixture(directory.path());
        demo.driver = quesail::DatabaseKind::SQLite;
        QVector<quesail::ConnectionProfile> profiles{demo};
        for (auto kind : {quesail::DatabaseKind::MySQL, quesail::DatabaseKind::PostgreSQL,
                          quesail::DatabaseKind::Oracle, quesail::DatabaseKind::Redis, quesail::DatabaseKind::MongoDb}) {
            quesail::ConnectionProfile fixture;
            fixture.id = fixture.name = quesail::databaseKindKey(kind);
            fixture.driver = kind;
            fixture.database = "owned";
            profiles << fixture;
        }
        quesail::ProfileStore(quesail::localStorePath(directory.path())).save(profiles);
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* navigation = window.findChild<NavigationPane*>("navigationPane");
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* root = tree->topLevelItem(0);
        QVERIFY(root);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        QMenu menu;
        navigation->populateContextMenu(&menu, root->child(0));
        auto* search = menu.findChild<QAction*>("contextDatabaseSearch");
        QVERIFY(search && search->isEnabled());
        search->trigger();
        QTRY_VERIFY(window.findChild<QWidget*>("databaseSearchScope"));
        auto* searchConnection = window.findChild<QComboBox*>("databaseSearchConnection");
        auto* databaseControl = window.findChild<QComboBox*>("databaseSearchDatabase");
        auto* schemaControl = window.findChild<QComboBox*>("databaseSearchSchema");
        auto* scope = window.findChild<QWidget*>("databaseSearchScope");
        auto* kindChooser = window.findChild<QWidget*>("databaseSearchKinds");
        QVERIFY(searchConnection && databaseControl && schemaControl && scope && kindChooser);
        const auto selectConnection = [searchConnection](const QString& id) {
            const auto index = searchConnection->findData(id);
            QVERIFY2(index >= 0, qPrintable(id));
            searchConnection->setCurrentIndex(index);
        };
        selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::MySQL));
        QVERIFY(databaseControl->isVisible() && schemaControl->isHidden());
        QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_event"));
        selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(databaseControl->isVisible() && schemaControl->isVisible());
        selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::Oracle));
        QVERIFY(databaseControl->isHidden() && schemaControl->isVisible());
        QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_package"));
        selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::Redis));
        QVERIFY(databaseControl->isVisible() && schemaControl->isHidden());
        QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_definitions"));
        QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_comments"));
        auto* redisData = scope->findChild<QCheckBox*>("databaseSearchScope_data");
        QTRY_VERIFY(redisData && redisData->isVisible() && !redisData->isChecked());
        auto* namespaceHint = window.findChild<QLabel*>("databaseSearchCriteriaHint");
        QVERIFY(namespaceHint && namespaceHint->text().contains("连接下的数据库"));
        const auto hintHeight = namespaceHint->height();
        databaseControl->setCurrentText("5");
        QVERIFY(namespaceHint->text().isEmpty());
        QCOMPARE(namespaceHint->height(), hintHeight);
        QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_redisKey"));
        selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::MongoDb));
        QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_definitions"));
        selectConnection(demo.id);
        QVERIFY(databaseControl->isHidden() && schemaControl->isHidden());
        auto* allKinds = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_all");
        auto* table = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_table");
        auto* trigger = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_trigger");
        auto* field = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_column");
        auto* fieldWarning = kindChooser->findChild<QLabel*>("databaseSearchKinds_column_warning");
        QVERIFY(allKinds && table && trigger && field && fieldWarning);
        QTRY_VERIFY(allKinds->isVisible() && table->isVisible() && trigger->isVisible());
        QVERIFY(!allKinds->isChecked() && table->isChecked() && trigger->isChecked() && !field->isChecked());
        allKinds->click();
        QVERIFY(field->isChecked());
        QVERIFY(fieldWarning->isVisible() && fieldWarning->toolTip().contains("可能较慢"));
        QVERIFY(fieldWarning->x() - field->geometry().right() >= 12);
        allKinds->click();
        QVERIFY(!table->isChecked() && !trigger->isChecked() && !field->isChecked());
        QVERIFY(fieldWarning->isHidden());
        table->click();
        QVERIFY(table->isChecked() && !trigger->isChecked());

        auto* split = window.findChild<QSplitter*>("databaseSearchSplit");
        auto* toggle = window.findChild<QToolButton*>("toggleDatabaseSearchCriteria");
        auto* criteria = window.findChild<QScrollArea*>("databaseSearchCriteria");
        QVERIFY(split && toggle && criteria);
        const auto initialWidth = split->sizes().front();
        auto* handle = split->handle(1);
        const auto center = handle->rect().center();
        QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(handle, center + QPoint(65, 0));
        QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(split->sizes().front() > initialWidth);
        const auto adjustedWidth = split->sizes().front();
        toggle->click();
        QVERIFY(criteria->isHidden());
        QTRY_VERIFY(!handle->isVisible());
        toggle->click();
        QTRY_VERIFY(criteria->isVisible() && handle->isVisible());
        QTRY_COMPARE(split->sizes().front(), adjustedWidth);
        QVERIFY(table->isChecked() && !trigger->isChecked());
    }

    void restoredDatabaseSearchReloadsNamespacesAndLayout() {
        const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_SEARCH_POSTGRES_PORT");
        if (port <= 0) QSKIP("Requires a temporary PostgreSQL cluster with database quesail_search_restore.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = quesail::localStorePath(directory.path());
        quesail::ConnectionProfile profile;
        profile.id = "owned-search-postgres";
        profile.name = "Search restore fixture";
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "postgres";
        profile.database = "postgres";
        profile.tls = false;
        profile.credentialSource = quesail::CredentialSource::Passwordless;
        quesail::ProfileStore(path).save({profile});
        const QJsonObject pane{{"kind", "databaseSearch"}, {"profileId", profile.id},
            {"database", "quesail_search_restore"}, {"schema", "public"},
            {"criteriaWidth", 410}, {"criteriaCollapsed", true}};
        quesail::LocalStore(path).putDocument("workspace-session",
            QJsonDocument(QJsonObject{{"active", 0}, {"queries", QJsonArray{pane}}}).toJson());

        MainWindow restored(withSqliteFixture(directory.path()));
        restored.show();
        auto* criteria = restored.findChild<QScrollArea*>("databaseSearchCriteria");
        auto* toggle = restored.findChild<QToolButton*>("toggleDatabaseSearchCriteria");
        auto* split = restored.findChild<QSplitter*>("databaseSearchSplit");
        auto* database = restored.findChild<QComboBox*>("databaseSearchDatabase");
        auto* schema = restored.findChild<QComboBox*>("databaseSearchSchema");
        auto* status = restored.findChild<QLabel*>("databaseSearchNamespaceStatus");
        auto* excludeSystem = restored.findChild<QCheckBox*>("databaseSearchExcludeSystemObjects");
        auto* field = restored.findChild<QCheckBox*>("databaseSearchKinds_column");
        auto* term = restored.findChild<QLineEdit*>("databaseSearchTerm");
        auto* search = restored.findChild<QToolButton*>("runDatabaseSearch");
        auto* results = restored.findChild<QTableView*>("databaseSearchResults");
        QVERIFY(criteria && toggle && split && database && schema && status && excludeSystem && field && term && search && results);
        QVERIFY(criteria->isHidden());
        QVERIFY(excludeSystem->isChecked());
        auto* tree = restored.findChild<QTreeWidget*>("connectionTree");
        QVERIFY(tree);
        for (int row = 0; row < tree->topLevelItemCount(); ++row)
            QVERIFY(!tree->topLevelItem(row)->isExpanded());
        QTRY_VERIFY2_WITH_TIMEOUT(database->findText("quesail_search_restore") >= 0,
                                 qPrintable(status->text() + " " + status->toolTip()), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(schema->findText("owned_live_schema") >= 0, 8000);
        QCOMPARE(database->currentText(), QString("quesail_search_restore"));
        QCOMPARE(schema->currentText(), QString("public"));
        toggle->click();
        QTRY_COMPARE(split->sizes().front(), 410);

        auto* refresh = restored.findChild<QToolButton*>("refreshDatabaseSearchNamespaces");
        auto* conditions = criteria->findChild<QFrame*>("connectionSection");
        QVERIFY(refresh && conditions);
        QTRY_VERIFY(refresh->isEnabled());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        const auto conditionsGeometry = conditions->geometry();
        const auto viewportSize = criteria->viewport()->size();
        QSignalSpy databaseReset(database->model(), &QAbstractItemModel::modelReset);
        QSignalSpy schemaReset(schema->model(), &QAbstractItemModel::modelReset);
        schema->lineEdit()->setSelection(1, 3);
        refresh->click();
        QVERIFY(!refresh->isEnabled());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QCOMPARE(conditions->geometry(), conditionsGeometry);
        QCOMPARE(criteria->viewport()->size(), viewportSize);
        QTRY_VERIFY(refresh->isEnabled());
        QCOMPARE(databaseReset.count(), 0);
        QCOMPARE(schemaReset.count(), 0);
        QCOMPARE(schema->lineEdit()->selectedText(), QString("ubl"));

        auto fixture = profile;
        fixture.database = "quesail_search_restore";
        const auto newSchema = QString("refresh_%1").arg(QUuid::createUuid().toString(QUuid::Id128));
        auto db = quesail::connectDatabase(fixture);
        const auto created = db->execute("CREATE SCHEMA " + newSchema, {}, quesail::cancellation());
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        refresh->click();
        QTRY_VERIFY(refresh->isEnabled());
        QVERIFY(schema->findText(newSchema) >= 0);
        QCOMPARE(databaseReset.count(), 0);
        QCOMPARE(schemaReset.count(), 1);
        QCOMPARE(database->currentText(), QString("quesail_search_restore"));
        QCOMPARE(schema->currentText(), QString("public"));
        QCOMPARE(schema->lineEdit()->selectedText(), QString("ubl"));
        QCOMPARE(conditions->geometry(), conditionsGeometry);
        QCOMPARE(criteria->viewport()->size(), viewportSize);
        QCOMPARE(split->sizes().front(), 410);

        const auto table = newSchema + ".owned_fields";
        const auto exec = [&](const QString& sql) {
            return db->execute(sql, {}, quesail::cancellation()).error;
        };
        QCOMPARE(exec("CREATE TABLE " + table + " (sample_field integer)"), QString{});
        QCOMPARE(exec("COMMENT ON COLUMN " + table + ".sample_field IS 'column_comment_marker'"), QString{});
        schema->setEditText(newSchema);
        term->setText("column_comment_marker");
        search->click();
        QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
        QCOMPARE(results->model()->rowCount(), 0);
        field->click();
        search->click();
        QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
        QCOMPARE(results->model()->rowCount(), 1);
        QCOMPARE(results->model()->index(0, 0).data().toString(), table + ".sample_field");
        QCOMPARE(results->model()->index(0, 2).data().toString(), QString("字段"));
        QCOMPARE(results->model()->index(0, 5).data().toString(), QString("注释"));
        field->click();

        database->setCurrentIndex(database->findText("postgres"));
        QVERIFY(QMetaObject::invokeMethod(database, "activated", Q_ARG(int, database->currentIndex())));
        QTRY_VERIFY_WITH_TIMEOUT(schema->findText("public") >= 0, 8000);
        QCOMPARE(schema->findText("owned_live_schema"), -1);

        schema->setEditText({});
        term->setText("pg_class");
        auto* searchStatus = restored.findChild<QLabel*>("databaseSearchStatus");
        QVERIFY(searchStatus);
        search->click();
        QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
        QCOMPARE(results->model()->rowCount(), 0);
        excludeSystem->click();
        QVERIFY(!excludeSystem->isChecked());
        search->click();
        QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
        const auto hit = results->model()->match(results->model()->index(0, 0), Qt::DisplayRole,
                                                QString("pg_catalog.pg_class"), 1, Qt::MatchExactly);
        QVERIFY2(!hit.isEmpty(), qPrintable(searchStatus->text()));
        QCOMPARE(hit.front().siblingAtColumn(4).data().toString(), QString("pg_catalog"));
    }

    void databaseMenuRunsConsoleWithCompletion() {
        QTemporaryDir directory;
        ApplicationSettings settings;
        settings.databaseConsole = {15, 17, 2, 2, 50};
        saveApplicationSettings(quesail::localStorePath(directory.path()), settings);
        quesail::ConnectionProfile fixture;
        fixture.driver = quesail::DatabaseKind::SQLite;
        fixture.database = quesail::test::sqliteFixture(directory.path());
        auto db = quesail::connectDatabase(fixture);
        const auto view = db->execute("CREATE VIEW console_order_view AS SELECT customer_id FROM orders",
                                      {}, quesail::cancellation());
        QVERIFY2(view.error.isEmpty(), qPrintable(view.error));
        db.reset();
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        auto *database = root->child(0);

        const auto invoke = [&](const QString& name) {
            QMenu menu;
            navigation->populateContextMenu(&menu, database);
            auto *action = menu.findChild<QAction *>(name);
            if (!action || !action->isEnabled()) return false;
            action->trigger();
            return true;
        };
        QVERIFY(invoke("contextDatabaseConsole"));
        QTRY_VERIFY(window.findChild<QPlainTextEdit *>("databaseConsoleInput"));
        auto *command = window.findChild<SqlEditor *>("databaseConsoleInput");
        QVERIFY(command);
        auto* service = window.findChild<quesail::QueryService*>();
        QVERIFY(service);
        const auto profile = quesail::ProfileStore(quesail::localStorePath(directory.path())).load().front();
        quesail::CatalogNode connectionNode;
        connectionNode.kind = "connection";
        if (!service->isConnected(profile.id))
            QVERIFY(service->catalog(profile, connectionNode, "owned-console-metadata"));
        QTRY_VERIFY(service->isConnected(profile.id));
        auto *output = window.findChild<QTextEdit *>("databaseConsoleOutput");
        auto* split = window.findChild<QSplitter *>("databaseConsoleSplit");
        QVERIFY(split && output);
        QCOMPARE(split->orientation(), Qt::Vertical);
        QCOMPARE(command->font().pointSize(), 15);
        QCOMPARE(output->font().pointSize(), 17);
        QCOMPARE(output->lineWrapMode(), QTextEdit::NoWrap);
        QCOMPARE(output->document()->maximumBlockCount(), 50);
        QVERIFY(!window.findChild<QLabel *>("databaseConsolePrompt"));
        QVERIFY(window.findChild<QLabel *>("databaseConsoleContext"));
        QTRY_VERIFY(split->sizes().value(0) > split->sizes().value(1));
        const auto beforeDrag = split->sizes();
        auto* handle = split->handle(1);
        const auto center = handle->rect().center();
        QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, center);
        QTest::mouseMove(handle, center - QPoint(0, 55));
        QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(split->sizes()[1] > beforeDrag[1]);

        QSignalSpy consoleFinished(&window, &MainWindow::queryFinished);
        auto* console = window.findChild<QWidget *>("databaseConsole");
        auto* popup = console->findChild<QTreeView *>("sqlCompletionPopup");
        QVERIFY(popup && popup->parentWidget() == console);
        command->setFocus();
        command->setPlainText("SELECT 1");
        QTRY_VERIFY_WITH_TIMEOUT(command->diagnosticStatus().contains("元数据有效"), 8000);
        command->clear();
        QTest::keyClicks(command, "SEL");
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(command, Qt::Key_Return);
        QVERIFY(command->toPlainText().startsWith("SELECT", Qt::CaseInsensitive));
        QVERIFY(output->toPlainText().isEmpty() && consoleFinished.isEmpty());

        const auto completeCandidate = [command, popup](const QString& text, const QString& candidate) {
            command->setPlainText(text);
            command->moveCursor(QTextCursor::End);
            QStringList suggestions;
            const auto selectCandidate = [command, popup, candidate, &suggestions] {
                if (popup->isVisible()) {
                    suggestions.clear();
                    for (int row = 0; row < popup->model()->rowCount(); ++row) {
                        const auto index = popup->model()->index(row, 0);
                        const auto label = index.data().toString();
                        suggestions << label;
                        if (label.section('.', -1).compare(candidate, Qt::CaseInsensitive) != 0) continue;
                        popup->setCurrentIndex(index);
                        return true;
                    }
                }
                command->showCompletion();
                return false;
            };
            QTRY_VERIFY2_WITH_TIMEOUT(selectCandidate(),
                qPrintable(command->property("sqlCompletionStatus").toString() + " · " +
                           command->diagnosticStatus() + " · " + suggestions.join(", ")), 5000);
            QTest::keyClick(command, Qt::Key_Tab);
            QVERIFY(command->toPlainText().contains(candidate, Qt::CaseInsensitive));
        };
        completeCandidate("SELECT * FROM ord", "orders");
        completeCandidate("SELECT * FROM orders WHERE custo", "customer_id");
        completeCandidate("SELECT * FROM console_order_v", "console_order_view");
        QVERIFY(consoleFinished.isEmpty());
        const auto sql = QString("SELECT 'session_marker' AS command_result\n-- ") + QString(3000, 'x');
        command->setPlainText(sql);
        QTRY_VERIFY(!command->document()->firstBlock().layout()->formats().isEmpty());
        QTest::keyClick(command, Qt::Key_Return);
        QTRY_COMPARE(consoleFinished.count(), 1);
        QTRY_VERIFY(command->isEnabled());
        QVERIFY2(output->toPlainText().contains("\ncommand_result\nsession_marker\n"),
                 qPrintable(output->toPlainText()));
        QVERIFY(output->height() > command->height());
        QCOMPARE(logCopyTextAt(output->document()->firstBlock()), sql);
        window.findChild<QToolButton *>("copyDatabaseConsoleSql")->click();
        QCOMPARE(QApplication::clipboard()->text(), sql);
        QTest::keyClick(command, Qt::Key_Up);
        QCOMPARE(command->toPlainText(), sql);
        QTest::keyClick(command, Qt::Key_Down);
        QVERIFY(command->toPlainText().isEmpty());

        bool errorDialogShown = false;
        QTimer dismissErrorDialog;
        connect(&dismissErrorDialog, &QTimer::timeout, &window, [&] {
            if (auto* dialog = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
                errorDialogShown = true;
                dialog->reject();
            }
        });
        dismissErrorDialog.start(20);
        command->setFocus();
        command->setPlainText("SELECT * FROM console_table_does_not_exist");
        command->moveCursor(QTextCursor::End);
        QTest::keyClick(command, Qt::Key_Escape);
        QTest::keyClick(command, Qt::Key_Return);
        const auto* consoleStatus = console->findChild<QLabel*>("databaseConsoleStatus");
        QVERIFY(consoleStatus);
        QTRY_VERIFY2_WITH_TIMEOUT(consoleFinished.count() == 2, qPrintable(consoleStatus->text()), 5000);
        QTRY_VERIFY(command->isEnabled());
        dismissErrorDialog.stop();
        QVERIFY(!errorDialogShown);
        const auto errorLine = output->document()->lastBlock();
        const auto error = logCopyTextAt(errorLine);
        QVERIFY(error.contains("console_table_does_not_exist"));
        const auto errorFormats = errorLine.layout()->formats();
        QVERIFY(!errorFormats.isEmpty());
        QCOMPARE(errorFormats.first().format.foreground().color(), QColor("#a33231"));
        window.findChild<QToolButton *>("copyDatabaseConsoleError")->click();
        QCOMPARE(QApplication::clipboard()->text(), error);
        command->setFocus();
        command->setPlainText("SELECT 1\n-- second");
        command->moveCursor(QTextCursor::End);
        QTest::keyClick(command, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(command->document()->blockCount(), 2);
        QVERIFY(consoleStatus->text().contains("2 行"));
        command->setPlainText("SELECT 1\n-- second\n-- third");
        command->moveCursor(QTextCursor::End);
        QTest::keyClick(command, Qt::Key_Escape);
        QTest::keyClick(command, Qt::Key_Return);
        QCOMPARE(consoleFinished.count(), 2);
        QVERIFY(command->toPlainText().endsWith("-- third"));

        command->setPlainText("SELECT 1 AS id, '中' AS customer UNION ALL SELECT 23, '中文abc' UNION ALL SELECT 345, 'excluded_row'");
        command->moveCursor(QTextCursor::End);
        QTest::keyClick(command, Qt::Key_Escape);
        QTest::keyClick(command, Qt::Key_Return);
        QTRY_COMPARE(consoleFinished.count(), 3);
        const auto header = output->document()->find("id\t|\tcustomer").block();
        QVERIFY(header.isValid());
        QCOMPARE(header.next().text(), QString("1\t|\t中"));
        QCOMPARE(header.next().next().text(), QString("23\t|\t中文abc"));
        QVERIFY(header.next().next().next().text().contains("已截断"));
        QCOMPARE(output->toPlainText().count("excluded_row"), 1); // Only in the echoed command.
        QVERIFY(!output->toPlainText().contains("sqlite>"));
        output->document()->documentLayout()->documentSize();
        const auto divider = [](const QTextBlock& block) {
            return block.layout()->lineAt(0).cursorToX(int(block.text().indexOf('|')));
        };
        QVERIFY(divider(header) > 0);
        QCOMPARE(divider(header), divider(header.next()));
        QCOMPARE(divider(header), divider(header.next().next()));

        QTimer::singleShot(0, &window, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            dialog->findChild<QSpinBox *>("settingsConsoleOutputFontSize")->setValue(20);
            dialog->findChild<QSpinBox *>("settingsConsoleRetainedLines")->setValue(5);
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        window.findChild<QAction *>("applicationSettingsAction")->trigger();
        QCOMPARE(command->font().pointSize(), 15);
        QCOMPARE(output->font().pointSize(), 20);
        QCOMPARE(output->document()->blockCount(), 5);
        QVERIFY(!output->toPlainText().contains("session_marker"));
        const auto consoleScreenshot = qEnvironmentVariable("QUESAIL_CONSOLE_SCREENSHOT");
        if (!consoleScreenshot.isEmpty())
            QVERIFY(window.findChild<QWidget *>("databaseConsole")->grab().save(consoleScreenshot));
        window.findChild<QToolButton *>("clearDatabaseConsoleOutput")->click();
        QVERIFY(output->toPlainText().isEmpty());
        QVERIFY(!window.findChild<QToolButton *>("copyDatabaseConsoleError")->isEnabled());

    }

    void databaseMenuRunsSearchAndDictionary() {
        QTemporaryDir directory;
        quesail::ConnectionProfile demo;
        demo.driver = quesail::DatabaseKind::SQLite;
        demo.database = quesail::test::sqliteFixture(directory.path());
        const auto seeded = quesail::connectDatabase(demo)->executeDefinition(
            "CREATE TRIGGER fixture_script AFTER INSERT ON orders BEGIN SELECT NEW.customer_id; END",
            {}, quesail::cancellation());
        QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        auto *database = root->child(0);

        const auto invoke = [&](const QString& name) {
            QMenu menu;
            navigation->populateContextMenu(&menu, database);
            auto *action = menu.findChild<QAction *>(name);
            if (!action || !action->isEnabled()) return false;
            action->trigger();
            return true;
        };
        QVERIFY(invoke("contextDatabaseSearch"));
        QTRY_VERIFY(window.findChild<QLineEdit *>("databaseSearchTerm"));
        auto *term = window.findChild<QLineEdit *>("databaseSearchTerm");
        auto* searchConnection = window.findChild<QComboBox*>("databaseSearchConnection");
        auto* databaseControl = window.findChild<QComboBox*>("databaseSearchDatabase");
        auto* schemaControl = window.findChild<QComboBox*>("databaseSearchSchema");
        auto* scope = window.findChild<QWidget*>("databaseSearchScope");
        auto* kindChooser = window.findChild<QWidget*>("databaseSearchKinds");
        QVERIFY(searchConnection && databaseControl && schemaControl && scope && kindChooser);
        auto* names = scope->findChild<QCheckBox*>("databaseSearchScope_names");
        auto* comments = scope->findChild<QCheckBox*>("databaseSearchScope_comments");
        auto* definitions = scope->findChild<QCheckBox*>("databaseSearchScope_definitions");
        auto* data = scope->findChild<QCheckBox*>("databaseSearchScope_data");
        auto* field = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_column");
        auto* excludeSystem = window.findChild<QCheckBox*>("databaseSearchExcludeSystemObjects");
        QVERIFY(names && comments && definitions && data && field && excludeSystem);
        QVERIFY(excludeSystem->isVisible() && excludeSystem->isChecked());
        QVERIFY(names->isChecked() && comments->isChecked());
        QVERIFY(!definitions->isChecked() && !data->isChecked() && !field->isChecked());
        QCOMPARE(scope->findChildren<QCheckBox*>().size(), 4);

        auto* runSearch = window.findChild<QToolButton*>("runDatabaseSearch");
        auto* grid = window.findChild<QTableView*>("databaseSearchResults");
        const auto* searchStatus = window.findChild<QLabel*>("databaseSearchStatus");
        auto* wholeWord = window.findChild<QRadioButton*>("databaseSearchMatch_wholeWord");
        auto* contains = window.findChild<QRadioButton*>("databaseSearchMatch_contains");
        auto* regex = window.findChild<QRadioButton*>("databaseSearchMatch_regex");
        auto* criteriaHint = window.findChild<QLabel*>("databaseSearchCriteriaHint");
        auto* dataWarning = scope->findChild<QLabel*>("databaseSearchScope_data_warning");
        QVERIFY(runSearch && grid && searchStatus && wholeWord && contains && regex && criteriaHint && dataWarning);
        QVERIFY(names->isVisible() && comments->isVisible() && definitions->isVisible() && data->isVisible());
        QVERIFY(field->isVisible());
        QVERIFY(wholeWord->isVisible() && contains->isVisible());
        QVERIFY(grid->isColumnHidden(3) && grid->isColumnHidden(4));
        wholeWord->click();
        term->setText("order");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QCOMPARE(grid->model()->rowCount(), 0);

        term->setText("orders");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QModelIndex matchedName;
        for (int row = 0; row < grid->model()->rowCount(); ++row) {
            const auto candidate = grid->model()->index(row, 0);
            if (candidate.data().toString() == "orders") {
                matchedName = candidate;
                break;
            }
        }
        QVERIFY(matchedName.isValid());
        const auto nameRanges = matchedName.data(Qt::UserRole + 1).toList();
        QCOMPARE(nameRanges.size(), 1);
        QCOMPARE(nameRanges.front().toPoint(), QPoint(0, 6));
        grid->scrollTo(matchedName);
        const auto highlightRendered = [&] {
            const auto rect = grid->visualRect(matchedName);
            if (rect.isEmpty()) return false;
            const auto pixels = grid->viewport()->grab(rect).toImage();
            for (int y = 0; y < pixels.height(); ++y)
                for (int x = 0; x < pixels.width(); ++x)
                    if (pixels.pixelColor(x, y) == QColor("#ffe2a7")) return true;
            return false;
        };
        QTRY_VERIFY(highlightRendered());

        term->setText("paid");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QCOMPARE(grid->model()->rowCount(), 0);

        names->setChecked(false);
        comments->setChecked(false);
        QVERIFY(!runSearch->isEnabled());
        QVERIFY(criteriaHint->text().isEmpty() && dataWarning->isHidden());
        const auto hintGeometry = criteriaHint->geometry();
        data->setChecked(true);
        QVERIFY(dataWarning->isVisible() && dataWarning->toolTip().contains("可能较慢"));
        QVERIFY(dataWarning->x() - data->geometry().right() >= 12);
        QVERIFY(criteriaHint->text().contains("可能较慢"));
        QCOMPARE(criteriaHint->geometry(), hintGeometry);
        regex->click();
        term->setText("[");
        QVERIFY(!runSearch->isEnabled());
        QCOMPARE(criteriaHint->text(), QString("正则表达式无效"));
        QCOMPARE(criteriaHint->geometry(), hintGeometry);
        term->setText("^p[ai]{2}d$");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        const auto ordersData = grid->model()->match(grid->model()->index(0, 0),
            Qt::DisplayRole, QString("orders"), 1, Qt::MatchExactly);
        QCOMPARE(ordersData.size(), 1);
        QCOMPARE(ordersData.front().siblingAtColumn(5).data().toString(), QString("数据"));
        QVERIFY(ordersData.front().siblingAtColumn(6).data().toString().contains("paid"));
        QVERIFY(!ordersData.front().siblingAtColumn(6).data(Qt::UserRole + 1).toList().isEmpty());
        data->setChecked(false);
        QVERIFY(dataWarning->isHidden() && criteriaHint->text().isEmpty());

        term->setText("customer_id");
        definitions->setChecked(true);
        wholeWord->click();
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QCOMPARE(grid->model()->rowCount(), 1);
        QCOMPARE(grid->model()->index(0, 0).data().toString(), QString("fixture_script"));
        QCOMPARE(grid->model()->index(0, 5).data().toString(), QString("定义"));
        definitions->setChecked(false);
        names->setChecked(true);
        comments->setChecked(true);

        term->setText("customer_id");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QCOMPARE(grid->model()->rowCount(), 0);
        field->setChecked(true);
        bool deliveredWhileSearching = false;
        connect(grid->model(), &QAbstractItemModel::rowsInserted, &window, [&](const QModelIndex&, int, int) {
            deliveredWhileSearching |= !runSearch->isEnabled();
        });
        runSearch->click();
        QTRY_VERIFY2_WITH_TIMEOUT(grid->model()->rowCount() > 0, qPrintable(searchStatus->text()), 10000);
        QTRY_VERIFY(runSearch->isEnabled());
        QVERIFY(deliveredWhileSearching);
        const auto fields = grid->model()->match(grid->model()->index(0, 0),
            Qt::DisplayRole, QString("orders.customer_id"), 1, Qt::MatchExactly);
        QCOMPARE(fields.size(), 1);
        const auto fieldRanges = fields.front().data(Qt::UserRole + 1).toList();
        QCOMPARE(fieldRanges.size(), 1);
        QCOMPARE(fieldRanges.front().toPoint(), QPoint(7, 11));
        QCOMPARE(fields.front().siblingAtColumn(2).data().toString(), QString("字段"));
        QCOMPARE(fields.front().siblingAtColumn(5).data().toString(), QString("名称"));
        QVERIFY(grid->model()->index(0, 1).data().toLongLong() > 0);
        QCOMPARE(grid->model()->columnCount(),7);
        QVERIFY(!grid->model()->index(0, 0).data(Qt::DecorationRole).value<QIcon>().isNull());
        QCOMPARE(searchConnection->width(), term->width());
        QVERIFY(scope->isVisible() && kindChooser->isVisible());
        field->setChecked(false);
        term->setText("orders");
        runSearch->click();
        QTRY_VERIFY(runSearch->isEnabled());
        QStringList resultMenu;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            QAction* copyName = nullptr;
            if (menu->objectName() == "databaseSearchContextMenu") {
                for (auto* action : menu->actions()) {
                    resultMenu << action->text();
                    if (action->text() == "复制名称") copyName = action;
                }
            }
            if (copyName) copyName->trigger();
            menu->close();
        });
        const auto hitIndex = grid->model()->index(0, 0);
        QTest::mouseClick(grid->viewport(), Qt::RightButton, Qt::NoModifier, grid->visualRect(hitIndex).center());
        QTRY_VERIFY(resultMenu.contains("打开表"));
        QVERIFY(resultMenu.contains("修改表") && resultMenu.contains("删除表"));
        QCOMPARE(QApplication::clipboard()->text(), hitIndex.data().toString().section('.', -1));
        const auto searchScreenshot=qEnvironmentVariable("QUESAIL_SEARCH_SCREENSHOT");
        if(!searchScreenshot.isEmpty())QVERIFY(window.grab().save(searchScreenshot));

        QVERIFY(invoke("contextDatabaseDictionary"));
        QTRY_VERIFY(window.findChild<QDialog *>("databaseDictionary"));
        auto *dictionaryDialog = window.findChild<QDialog *>("databaseDictionary");
        auto *next = dictionaryDialog->findChild<QToolButton *>("dictionaryNext");
        auto *objects = dictionaryDialog->findChild<QTreeWidget *>("dictionaryObjectTree");
        QVERIFY(next->isEnabled());
        next->click();
        QTRY_VERIFY(objects->isVisible());
        QVERIFY(objects->topLevelItemCount() > 0);
        auto *tables = objects->topLevelItem(0)->child(1)->child(1);
        int orderIndex = -1;
        for (int i = 0; i < tables->childCount(); ++i)
            if (tables->child(i)->text(0) == "orders") orderIndex = i;
        QVERIFY(orderIndex > 0);
        objects->setCurrentItem(tables->child(orderIndex));
        dictionaryDialog->findChild<QToolButton *>("dictionaryMoveUp")->click();
        QCOMPARE(tables->child(orderIndex-1)->text(0), QString("orders"));
        next->click();
        dictionaryDialog->findChild<QToolButton *>("dictionaryTheme4")->click();
        next->click();
        auto *title = dictionaryDialog->findChild<QLineEdit *>("dictionaryTitle");
        QVERIFY(title->isVisible());
        title->setText("测试字典标题");
        const auto presetAction = [&](const char* button, const QString& label) -> QAction* {
            const auto commands = dictionaryDialog->findChild<QToolButton *>(button)->menu()->actions();
            for (auto* action : commands) if (action->text() == label) return action;
            return nullptr;
        };
        const auto runPresetDialog = [&](QAction* action,bool saving) {
            QVERIFY(action);
            QTimer respond;
            connect(&respond,&QTimer::timeout,dictionaryDialog,[&] {
                auto* prompt = dictionaryDialog->findChild<QInputDialog *>();
                if (!prompt || !prompt->isVisible()) return;
                if (saving) prompt->setTextValue("测试方案");
                prompt->accept();
            });
            respond.start(25);
            action->trigger();
        };
        runPresetDialog(presetAction("dictionarySaveConfiguration","保存为本地方案"),true);
        const auto configPath = directory.filePath("dictionary-settings.json");
        const auto selectConfigurationFile = [&](QAction* action) {
            QVERIFY(action);
            QTimer reply;
            int attempts = 0;
            connect(&reply,&QTimer::timeout,dictionaryDialog,[&] {
                auto* picker = dictionaryDialog->findChild<QFileDialog *>();
                if (!picker || !picker->isVisible()) return;
                if (++attempts >= 100) { picker->reject(); return; }
                if (auto* name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                    name->setText(configPath);
                    QMetaObject::invokeMethod(picker,"accept",Qt::DirectConnection);
                }
            });
            reply.start(25);
            action->trigger();
        };
        selectConfigurationFile(presetAction("dictionarySaveConfiguration","另存为配置文件"));
        QFile configFile(configPath);
        QVERIFY(configFile.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(configFile.readAll()).object()["format"].toString(),QString("quesail-dictionary"));
        configFile.close();
        selectConfigurationFile(presetAction("dictionaryLoadConfiguration","从配置文件加载"));
        QTRY_VERIFY(dictionaryDialog->findChild<QTreeWidget *>("dictionaryScopeTree")->isVisible());
        title->setText("临时修改");
        runPresetDialog(presetAction("dictionaryLoadConfiguration","选择本地方案"),false);
        QTRY_VERIFY(dictionaryDialog->findChild<QTreeWidget *>("dictionaryScopeTree")->isVisible());
        next->click();
        QTRY_VERIFY(objects->isVisible());
        QCOMPARE(objects->topLevelItem(0)->child(1)->child(1)->child(orderIndex-1)->text(0),QString("orders"));
        next->click();
        QVERIFY(dictionaryDialog->findChild<QToolButton *>("dictionaryTheme4")->isChecked());
        next->click();
        QCOMPARE(title->text(),QString("测试字典标题"));
        next->click();
        auto *dictionary = dictionaryDialog->findChild<QTextBrowser *>("dictionaryExportPreview");
        QTRY_VERIFY(dictionary->toPlainText().contains("orders"));
        QVERIFY(dictionary->toPlainText().contains("测试字典标题"));
        const auto verifyExport = [&](const char* buttonName, const char* extension, const QByteArray& header) {
            const auto path = directory.filePath(QString("dictionary.") + extension);
            auto *button = dictionaryDialog->findChild<QToolButton *>(buttonName);
            QVERIFY(button && button->isEnabled());
            QTimer selectPath;
            int attempts = 0;
            connect(&selectPath, &QTimer::timeout, dictionaryDialog, [&] {
                auto *picker = dictionaryDialog->findChild<QFileDialog *>();
                if (!picker || !picker->isVisible()) return;
                if (++attempts >= 100) { picker->reject(); return; }
                if (auto *name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                    name->setText(path);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                }
            });
            selectPath.start(25);
            button->click();
            selectPath.stop();
            QTRY_VERIFY(QFile::exists(path));
            QTRY_VERIFY(button->isEnabled());
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.read(header.size()), header);
        };
        verifyExport("dictionaryExportPdf", "pdf", "%PDF");
        verifyExport("dictionaryExportWord", "docx", "PK");
        verifyExport("dictionaryExportHtml", "html", "<!doctype html>");
        dictionaryDialog->close();

        {
            using namespace quesail;
            ConnectionProfile mysql;
            mysql.driver = DatabaseKind::MySQL;
            CatalogNode fixture;
            fixture.kind = "database";
            fixture.name = fixture.database = "workbench_dev";
            quesail::ui::ObjectDetailsDialog properties(mysql, fixture, &window);
            CatalogObjectDetails details;
            details.properties = {{"名称", fixture.name}, {"对象类型", "数据库"}, {"连接", "本地开发"},
                                  {"数据库", fixture.name}, {"Schema", fixture.name}, {"SCHEMA_NAME", fixture.name},
                                  {"DEFAULT_CHARACTER_SET_NAME", "utf8mb4"},
                                  {"DEFAULT_COLLATION_NAME", "utf8mb4_unicode_ci"}};
            properties.showDetails(details);
            const auto* grid = properties.findChild<QTableView*>("objectPropertiesGrid");
            QVERIFY(grid);
            QCOMPARE(grid->model()->rowCount(), 4);
            QCOMPARE(grid->model()->index(2, 0).data().toString(), QString("默认字符集"));
            QCOMPARE(grid->model()->index(3, 1).data().toString(), QString("utf8mb4_unicode_ci"));
            if (const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR"); !screenshots.isEmpty()) {
                properties.show();
                QApplication::processEvents();
                QVERIFY(properties.grab().save(QDir(screenshots).filePath("database-properties.png")));
            }
        }
        QVERIFY(invoke("contextEditDatabase"));
        QTRY_VERIFY(window.findChild<QSpinBox *>("databasePropertyVersion"));
        auto *version = window.findChild<QSpinBox *>("databasePropertyVersion");
        QTRY_VERIFY(version->isEnabled());
        auto *preview = window.findChild<QPlainTextEdit *>("databasePropertiesSql");
        auto *edit = window.findChild<QDialog *>("databasePropertiesEditor");
        QVERIFY(preview && edit);
        auto* save=edit->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        QVERIFY(preview->toPlainText().isEmpty());
        QVERIFY(!save->isEnabled());
        QVERIFY(preview->width() > edit->width() * 0.8);
        const int originalVersion = version->value();
        version->setValue(17);
        QVERIFY(preview->toPlainText().contains("user_version = 17"));
        QVERIFY(save->isEnabled());
        const auto saveIcon = save->icon().pixmap(save->iconSize()).toImage();
        bool hasDarkStroke = false;
        for (int y = 0; y < saveIcon.height(); ++y)
            for (int x = 0; x < saveIcon.width(); ++x) {
                const auto color = saveIcon.pixelColor(x, y);
                hasDarkStroke |= color.alpha() > 127 && qGray(color.rgb()) < 150;
            }
        QVERIFY(hasDarkStroke);
        version->setValue(originalVersion);
        QVERIFY(!save->isEnabled());
        QVERIFY(preview->toPlainText().isEmpty());
        version->setValue(17);
        if (const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR"); !screenshots.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(edit->grab().save(QDir(screenshots).filePath("edit-database.png")));
        }
        save->click();
        QTRY_VERIFY(!window.findChild<QDialog *>("databasePropertiesEditor"));
        quesail::ConnectionProfile sqlite;
        sqlite.database = directory.filePath("sqlite-fixture.db");
        auto db = quesail::connectDatabase(sqlite);
        QCOMPARE(db->execute("PRAGMA user_version", {}, quesail::cancellation()).rows.value(0).value(0).toInt(), 17);
    }

    void dictionaryCombinesScopesInSelectedOrder() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVector<ConnectionProfile> profiles;
        for (const auto& name : {QString("Fixture A"),QString("Fixture B")}) {
            ConnectionProfile profile;
            profile.name = profile.id = name;
            profile.database = dir.filePath(name + ".sqlite");
            { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
            const auto table = profiles.isEmpty() ? "first_table" : "second_table";
            auto db = connectDatabase(profile);
            QVERIFY(db->execute(QString("CREATE TABLE ")+table+" (id INTEGER)",{},cancellation()).error.isEmpty());
            profiles.push_back(profile);
        }
        QWidget owner;
        owner.show();
        CatalogNode node;
        node.kind = "database";
        node.name = node.database = "main";
        ui::showDictionaryWizard(&owner,profiles,profiles[0].id,node,dir.filePath("presets.sqlite"),
            [&](const QString& id,const CatalogNode&) -> std::optional<ConnectionProfile> {
                for (const auto& profile : profiles) if (profile.id == id) return profile;
                return {};
            },[](const QString&) { return QVector<CatalogNode>{}; });
        auto* wizard = owner.findChild<QDialog*>("databaseDictionary");
        auto* scopes = wizard->findChild<QTreeWidget*>("dictionaryScopeTree");
        scopes->topLevelItem(0)->child(1)->child(0)->setCheckState(0,Qt::Checked);
        auto* next = wizard->findChild<QToolButton*>("dictionaryNext");
        next->click();
        auto* objects = wizard->findChild<QTreeWidget*>("dictionaryObjectTree");
        QTRY_COMPARE(objects->topLevelItemCount(),2);
        objects->setCurrentItem(objects->topLevelItem(1));
        wizard->findChild<QToolButton*>("dictionaryMoveUp")->click();
        next->click();
        next->click();
        next->click();
        auto* browser = wizard->findChild<QTextBrowser*>("dictionaryExportPreview");
        QTRY_VERIFY(browser->toPlainText().contains("first_table"));
        const auto text = browser->toPlainText();
        QVERIFY(text.contains("second_table"));
        QVERIFY(text.indexOf("second_table") < text.indexOf("first_table"));
    }

    void databaseMenuRunsAndDumpsSqlFiles() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        quesail::ConnectionProfile profile;
        profile.id = "owned-sql-files";
        profile.name = "SQL file fixture";
        profile.database = directory.filePath("fixture.sqlite");
        { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
        const auto targetProfile = [](DatabaseKind driver, const QString& id) {
            ConnectionProfile target;
            target.driver = driver;
            target.id = id;
            target.name = id;
            return target;
        };
        auto mysql = targetProfile(DatabaseKind::MySQL, "sql-file-mysql");
        auto postgres = targetProfile(DatabaseKind::PostgreSQL, "sql-file-postgres");
        auto oracle = targetProfile(DatabaseKind::Oracle, "sql-file-oracle");
        quesail::ProfileStore(quesail::localStorePath(directory.path())).save({profile, mysql, postgres, oracle});
        const auto script = directory.filePath("setup.sql");
        { QFile file(script); QVERIFY(file.open(QIODevice::WriteOnly));
          QVERIFY(file.write("CREATE TABLE menu_fixture (value TEXT);\n"
                             "INSERT INTO menu_fixture VALUES ('owned-marker');\n") > 0); }
        const auto brokenScript = directory.filePath("broken.sql");
        { QFile file(brokenScript); QVERIFY(file.open(QIODevice::WriteOnly));
          QVERIFY(file.write("SELECT * FROM missing_script_table;\n") > 0); }

        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *root = navigation->connectionItem(profile.id);
        QVERIFY(root);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        QMenu menu;
        navigation->populateContextMenu(&menu, root->child(0));

        QString selectedPath;
        bool confirmScript = false;
        int dialogTicks = 0;
        QTimer respond;
        connect(&respond, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (!modal) modal = window.findChild<QFileDialog *>();
            if (auto *picker = qobject_cast<QFileDialog *>(modal); picker && picker->isVisible()) {
                if (++dialogTicks >= 100) { picker->reject(); return; }
                if (auto *name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                    name->setText(selectedPath);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                }
            } else if (auto *question = qobject_cast<quesail::ui::MessageDialog *>(modal)) {
                if (confirmScript && question->button(QMessageBox::Yes)) {
                    confirmScript = false;
                    question->button(QMessageBox::Yes)->click();
                }
            }
        });
        auto *run = menu.findChild<QAction *>("contextRunDatabaseSqlFile");
        QVERIFY(run && run->isEnabled() && !run->icon().isNull());
        auto* tasks = window.findChild<BackgroundTasks*>("backgroundTasks");
        QVERIFY(tasks);
        const auto gate = cancellation();
        const auto blocker = tasks->submit({"Hold test", {}, QFileInfo(profile.database).canonicalFilePath(), {}},
            [gate](const TaskContext& context) {
                while (!gate->load() && !context.cancel->load()) QThread::msleep(4);
                return TaskResult{};
            });
        QVERIFY(!blocker.isEmpty());
        run->trigger();
        QTRY_VERIFY(window.findChild<QDialog*>("sqlFileTaskDialog"));
        auto* runner = window.findChild<QDialog*>("sqlFileTaskDialog");
        QVERIFY(runner->isVisible());
        QVERIFY(!runner->isModal());
        auto* connection = runner->findChild<QComboBox*>("sqlTaskConnection");
        auto* database = runner->findChild<QComboBox*>("sqlTaskDatabase");
        auto* schema = runner->findChild<QComboBox*>("sqlTaskSchema");
        QVERIFY(connection && database && schema);
        QVERIFY(!database->isVisible() && !schema->isVisible());
        connection->setCurrentIndex(connection->findData(mysql.id));
        QVERIFY(database->isVisible() && !schema->isVisible());
        connection->setCurrentIndex(connection->findData(postgres.id));
        QVERIFY(database->isVisible() && schema->isVisible());
        connection->setCurrentIndex(connection->findData(oracle.id));
        QVERIFY(!database->isVisible() && schema->isVisible());
        connection->setCurrentIndex(connection->findData(profile.id));
        auto* browse = runner->findChild<QPushButton*>("browseSqlTaskFiles");
        auto* files = runner->findChild<QListWidget*>("sqlTaskFiles");
        auto* start = runner->findChild<QPushButton*>("executeSqlFiles");
        QVERIFY(browse && files && start);
        const auto cancelPicker = [&] {
            browse->click();
            QPointer<QFileDialog> picker = runner->findChild<QFileDialog*>("sqlTaskFilePicker");
            QVERIFY(picker && picker->isVisible());
            QTest::keyClick(picker, Qt::Key_Escape);
            QTRY_VERIFY(!picker);
            QVERIFY(runner->isVisible() && browse->isEnabled());
        };
        cancelPicker();
        QCOMPARE(files->count(), 0);
        QVERIFY(!start->isEnabled());
        selectedPath = script;
        confirmScript = true;
        respond.start(25);
        browse->click();
        QTRY_COMPARE(files->count(), 1);
        QCOMPARE(files->item(0)->data(Qt::UserRole).toString(), script);
        QVERIFY(files->item(0)->text().contains(QLocale().formattedDataSize(QFileInfo(script).size())));
        respond.stop();
        cancelPicker();
        QCOMPARE(files->count(), 1);
        QVERIFY(start->isEnabled());
        respond.start(25);
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SQL_FILE_SCREENSHOT"))
            QVERIFY(runner->grab().save(qEnvironmentVariable("QUESAIL_SQL_FILE_SCREENSHOT")));
        start->click();
        QVERIFY(!confirmScript);
        const auto taskId = tasks->history().value(0).id;
        QVERIFY(!taskId.isEmpty() && taskId != blocker);
        QCOMPARE(tasks->info(taskId)->state, TaskState::Queued);
        auto* progress = window.findChild<QDialog*>("sqlFileProgressDialog");
        QVERIFY(progress && progress->isVisible() && !runner->isVisible());
        progress->findChild<QPushButton*>("backToSqlTaskFiles")->click();
        QVERIFY(runner->isVisible() && !progress->isVisible());
        QCOMPARE(files->item(0)->data(Qt::UserRole).toString(), script);
        QCOMPARE(tasks->info(taskId)->state, TaskState::Queued);
        window.findChild<QPushButton*>("taskCenterButton")->click();
        auto* taskList = window.findChild<QTableView*>("backgroundTaskList");
        QVERIFY(taskList && taskList->isVisible());
        taskList->selectRow(0);
        auto* restoreTask = window.findChild<QPushButton*>("restoreTaskWindow");
        QVERIFY(restoreTask->isEnabled());
        restoreTask->click();
        QVERIFY(progress->isVisible());
        progress->findChild<QPushButton*>("hideSqlFileTask")->click();
        gate->store(true);
        QTRY_COMPARE(tasks->info(taskId)->state, TaskState::Succeeded);
        QVERIFY(!progress->isVisible());
        QVERIFY(restoreTask->isEnabled());
        if (!qEnvironmentVariableIsEmpty("QUESAIL_SQL_TASK_CENTER_SCREENSHOT"))
            QVERIFY(taskList->window()->grab().save(qEnvironmentVariable("QUESAIL_SQL_TASK_CENTER_SCREENSHOT")));
        taskList->window()->hide();
        auto db = quesail::connectDatabase(profile);
        const auto rows = db->execute("SELECT value FROM menu_fixture", {}, quesail::cancellation()).rows;
        QCOMPARE(rows.value(0).value(0).toString(), QString("owned-marker"));

        files->item(0)->setSelected(true);
        runner->findChild<QPushButton*>("removeSqlTaskFile")->click();
        selectedPath = brokenScript;
        dialogTicks = 0;
        browse->click();
        QTRY_COMPARE(files->count(), 1);
        confirmScript = true;
        start->click();
        const auto failedId = tasks->history().value(0).id;
        QVERIFY(failedId != taskId);
        QTRY_COMPARE(tasks->info(failedId)->state, TaskState::Failed);
        QDialog* failed = nullptr;
        for (auto* candidate : window.findChildren<QDialog*>("sqlFileProgressDialog"))
            if (candidate->isVisible()) failed = candidate;
        QVERIFY(failed && failed != progress);
        auto* failureDetail = failed->findChild<QPlainTextEdit*>("sqlFileTaskDetails");
        QVERIFY(failureDetail->toPlainText().contains("missing_script_table"));
        QCOMPARE(failureDetail->document()->lastBlock().begin().fragment().charFormat().foreground().color(), QColor("#8d3331"));
        failed->findChild<QPushButton*>("backToSqlTaskFiles")->click();
        QVERIFY(runner->isVisible());
        QCOMPARE(files->item(0)->data(Qt::UserRole).toString(), brokenScript);

        const auto client = QStandardPaths::findExecutable("sqlite3");
        if (client.isEmpty()) return;
        for (const bool withData : {false, true}) {
            auto *action = menu.findChild<QAction *>(withData ? "dumpDatabaseWithData" : "dumpDatabaseSchemaOnly");
            QVERIFY(action && action->isEnabled());
            selectedPath = directory.filePath(withData ? "all.sql" : "schema.sql");
            dialogTicks = 0;
            action->trigger();
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(selectedPath), 10000);
            QFile file(selectedPath);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto sql = file.readAll();
            QVERIFY(sql.contains("CREATE TABLE menu_fixture"));
            QCOMPARE(sql.contains("owned-marker"), withData);
            auto restored = profile;
            restored.database = selectedPath + ".sqlite";
            QProcess restore;
            restore.setStandardInputFile(selectedPath);
            restore.start(client, {"-batch", "-bail", "-init", QProcess::nullDevice(), restored.database});
            QVERIFY(restore.waitForFinished(5000));
            QCOMPARE(restore.exitCode(), 0);
            const auto restoredRows = quesail::connectDatabase(restored)->execute(
                "SELECT value FROM menu_fixture", {}, quesail::cancellation()).rows;
            QCOMPARE(restoredRows.size(), withData ? 1 : 0);
        }
    }

    void namespacePickersFollowSystemObjectVisibility_data() {
        QTest::addColumn<bool>("highGo");
        QTest::newRow("postgresql") << false;
        QTest::newRow("highgo") << true;
    }

    void namespacePickersFollowSystemObjectVisibility() {
        using namespace quesail;
        QFETCH(bool, highGo);
        const QString systemSchema = highGo ? "dbms_output" : "pg_catalog";
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "owned-pg";
        profile.name = "Owned picker fixture";
        profile.driver = highGo ? DatabaseKind::HighGo : DatabaseKind::PostgreSQL;
        profile.database = "business";
        ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
        struct DraftPage final : WorkspacePane {
            QString schema;
            QJsonObject sessionState() const override {
                return {{"kind", "query"}, {"profileId", "owned-pg"}, {"database", "business"},
                        {"schema", schema}, {"sql", "SELECT 1"}};
            }
        };
        {
            QMainWindow holder;
            QTabWidget tabs;
            auto *draft = new DraftPage;
            draft->schema = systemSchema;
            tabs.addTab(draft, "Owned query");
            WorkspaceSessionStore(directory.path()).save(holder, tabs, true);
        }

        MainWindow window(directory.path(), nullptr, nullptr, false);
        window.show();
        auto *navigation = window.findChild<NavigationPane *>("navigationPane");
        auto *pane = window.findChild<QueryPane *>();
        auto *preferences = window.findChild<QAction *>("applicationSettingsAction");
        QVERIFY(navigation && pane && preferences);
        QCOMPARE(preferences->text(), QString("首选项"));
        QCOMPARE(preferences->menuRole(), QAction::PreferencesRole);
        QCOMPARE(pane->profileId, profile.id);
        QCOMPARE(pane->schema, systemSchema);

        CatalogResult databases;
        databases.nodes = {{"database", "business", "business"},
                           {"database", "template1", "template1"}};
        CatalogResult schemas;
        schemas.nodes = {{"schema", "public", "business", "public"},
                         {"schema", systemSchema, "business", systemSchema}};
        const auto publishCatalog = [&] {
            navigation->catalogLoaded(profile.id, {"connection"}, databases);
            navigation->catalogLoaded(profile.id, {"database", "business", "business"}, schemas);
        };
        const auto showSystemObjects = [&](bool enabled) {
            QTimer::singleShot(0, &window, [&] {
                auto *dialog = window.findChild<QDialog *>("applicationSettings");
                QVERIFY(dialog);
                auto *toggle = dialog->findChild<QAbstractButton *>("settingsNavigationShowSystemObjects");
                auto *buttons = dialog->findChild<QDialogButtonBox *>();
                if (!toggle || !buttons || !buttons->button(QDialogButtonBox::Save)) {
                    dialog->reject();
                    QFAIL("Missing object navigation preference");
                }
                toggle->setChecked(enabled);
                buttons->button(QDialogButtonBox::Save)->click();
            });
            preferences->trigger();
        };
        publishCatalog();
        QVERIFY(pane->databaseContext->findText("template1") >= 0);
        QVERIFY(pane->schemaContext->findData(systemSchema) >= 0);

        showSystemObjects(false);
        publishCatalog();
        QCOMPARE(pane->databaseContext->findText("template1"), -1);
        QVERIFY(pane->databaseContext->findData("business") >= 0);
        QCOMPARE(pane->schemaContext->findText(systemSchema), -1);
        QVERIFY(pane->schemaContext->findData("public") >= 0);
        QCOMPARE(pane->schemaContext->currentText(), systemSchema);
        QCOMPARE(pane->schema, systemSchema);

        showSystemObjects(true);
        QVERIFY(pane->databaseContext->findData("template1") >= 0);
        QVERIFY(pane->schemaContext->findData(systemSchema) >= 0);
    }

    void connectionManagementRowsStayAtBottomAfterCatalogRefresh() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "owned-ordering";
        profile.name = "Owned catalog ordering fixture";
        profile.database = quesail::test::sqliteFixture(directory.path());
        ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
        MainWindow window(directory.path(), nullptr, nullptr, false);
        auto* navigation = window.findChild<NavigationPane*>("navigationPane");
        auto* service = window.findChild<QueryService*>();
        QVERIFY(navigation && service);
        auto* root = navigation->connectionItem(profile.id);
        QVERIFY(root);
        const auto request = root->data(0, Qt::UserRole + 4).toString();
        QVERIFY(!request.isEmpty());

        const auto node = [](const QString& kind, const QString& name) {
            CatalogNode value;
            value.kind = kind;
            value.name = name;
            if (kind == "database") value.database = name;
            if (kind == "schema") value.schema = name;
            return value;
        };
        const auto names = [&] {
            QStringList result;
            for (int i = 0; i < root->childCount(); ++i)
                result << root->child(i)->text(0);
            return result;
        };
        const auto submitCatalog = [&](const QVector<CatalogNode>& nodes) {
            navigation->expandCatalog(root, true);
            QVERIFY(service->catalogBusy());
            // Deliver the test catalog while the owned SQLite catalog read is in flight.
            CatalogResult result;
            result.nodes = nodes;
            service->catalogCompleted(request, result);
            QTRY_VERIFY(!service->catalogBusy());
        };

        const auto accounts = node("serverAccounts", "用户与权限");
        const auto tablespaces = node("tablespaces", "表空间");
        const auto first = node("database", "first");
        submitCatalog({tablespaces, first, accounts});
        QCOMPARE(names(), (QStringList{"first", "用户与权限", "表空间"}));
        const auto accountIndex = navigation->indexFor(root->child(1));
        const auto tablespaceIndex = navigation->indexFor(root->child(2));

        const auto second = node("database", "second");
        const auto schema = node("schema", "example_schema");
        submitCatalog({first, second, accounts, tablespaces, schema});
        QCOMPARE(names(), (QStringList{"first", "second", "example_schema", "用户与权限", "表空间"}));
        QCOMPARE(navigation->indexFor(root->child(3)), accountIndex);
        QCOMPARE(navigation->indexFor(root->child(4)), tablespaceIndex);
    }

    void catalogCompletionWaitsForAnOpenNavigationMenu() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");
        auto* service=window.findChild<quesail::QueryService*>();
        auto* navigation=window.findChild<NavigationPane*>("navigationPane");
        QVERIFY(tree && service && navigation);
        auto* root=tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_VERIFY(root->childCount()>0);
        auto* database=root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount()>0);
        auto* folder=database->child(0);
        folder->setExpanded(true);
        QTRY_VERIFY(folder->childCount()>0);
        auto* table=folder->child(folder->childCount()-1);
        QCOMPARE(table->data(0,Qt::UserRole+2).value<quesail::CatalogNode>().kind,QString("table"));
        QCOMPARE(table->text(0), QString("orders"));
        const auto request=folder->data(0,Qt::UserRole+4).toString();
        QVERIFY(!request.isEmpty());
        const QPersistentModelIndex selected=tree->indexFromItem(table);
        tree->scrollToItem(table);
        {
            quesail::ConnectionProfile fixture;
            fixture.database = directory.filePath("sqlite-fixture.db");
            auto db = quesail::connectDatabase(fixture);
            const auto dropped = db->execute("DROP TABLE orders", {}, quesail::cancellation());
            QVERIFY2(dropped.error.isEmpty(), qPrintable(dropped.error));
        }
        bool menuPreservedNode=false;
        QPointer<QMenu> openMenu;
        connect(service, &quesail::QueryService::catalogCompleted, &window,
                [&](const QString &id, const quesail::CatalogResult &result) {
            if (id != request || !openMenu)
                return;
            menuPreservedNode = result.error.isEmpty() && selected.isValid();
            openMenu->close();
        });
        QTimer::singleShot(20,&window,[&] {
            openMenu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!openMenu) return;
            QTimer::singleShot(3000, openMenu.data(), &QWidget::close);
            navigation->expandCatalog(folder, true);
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                  Q_ARG(QPoint,tree->visualItemRect(table).center()));
        QVERIFY(menuPreservedNode);
        QTRY_VERIFY(!selected.isValid());
    }
    void contextMenusAndOpenDatabaseAndCompactTabs() {
        QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* connection=tree->topLevelItem(0);connection->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(connection->childCount(),1,3000);auto* database=connection->child(0);
        bool openOffered=false, openHasIcon=false;
        QTimer::singleShot(20,&window,[&] {
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            QStringList labels;for(auto* a:menu->actions())labels<<a->text();
            QVERIFY(!labels.contains("新建连接"));QVERIFY(!labels.contains("删除连接"));
            for(auto* a:menu->actions())if(a->text()=="打开数据库"){
                openHasIcon = a->isIconVisibleInMenu() && !a->icon().pixmap(16, 16).isNull();
                a->trigger();openOffered=true;break;
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(database).center()));
        QVERIFY(openOffered);QVERIFY(openHasIcon);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);QVERIFY(database->isExpanded());
        auto* tables=database->child(0);tables->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(),2,3000);
        auto* table=tables->child(0);tree->scrollToItem(table);bool checked=false, submenuHasIcon=false;
        QTimer::singleShot(20,&window,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            QStringList labels;
            for (auto* action : menu->actions()) {
                labels << action->text();
                if (action->text() != "生成 SQL" || !action->menu()) continue;
                const auto children = action->menu()->actions();
                submenuHasIcon = !action->icon().pixmap(16, 16).isNull() &&
                    !children.isEmpty() && std::all_of(children.cbegin(), children.cend(), [](QAction* child) {
                        return child->isSeparator() || !child->icon().pixmap(16, 16).isNull();
                    });
            }
            checked = labels.contains("打开表") && !labels.contains("新建连接") && !labels.contains("删除连接");
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(table).center()));QVERIFY(checked);QVERIFY(submenuHasIcon);
        QVERIFY(window.findChild<QToolButton*>("addConnection")->isEnabled());QVERIFY(!window.findChild<QToolButton*>("removeConnection")->isEnabled());
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(!tabs->tabBar()->expanding());QVERIFY(tabs->tabBar()->height()<=36);
        auto* tabTools = tabs->cornerWidget(Qt::TopRightCorner);
        QVERIFY(tabTools && tabTools->findChild<QToolButton*>("workspaceTabPicker"));
        auto* createTab = tabTools->findChild<QToolButton*>("workspaceNewTab");
        QVERIFY(createTab);
        QTest::mouseClick(createTab, Qt::LeftButton);
        QCOMPARE(tabs->count(), 2);
        tabs->setCurrentIndex(0);
        auto* close = tabs->tabBar()->tabButton(0, QTabBar::RightSide);
        QVERIFY(close);
        QTRY_VERIFY(close->isVisible());
        QTest::mouseClick(close, Qt::LeftButton);
        QTRY_COMPARE(tabs->count(), 1);
        tree->scrollToItem(database);bool closed=false;
        QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="关闭数据库"){a->trigger();closed=true;break;}menu->close();});
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(database).center()));QVERIFY(closed);QCOMPARE(database->childCount(),0);
    }
    void queryTabsRestoreWithoutExecutingSql() {
        QTemporaryDir directory;
        {MainWindow window(withSqliteFixture(directory.path()));window.show();auto* editor=window.findChild<SqlEditor*>();editor->setPlainText("SELECT 'saved work';");QVERIFY(window.close());}
        MainWindow restored(withSqliteFixture(directory.path()));QVERIFY(restored.restoredSession());auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* editor=tabs->currentWidget()->findChild<SqlEditor*>();QCOMPARE(editor->toPlainText(),QString("SELECT 'saved work';"));
        QVERIFY(!tabs->tabIcon(tabs->currentIndex()).isNull());
        QVERIFY(!tabs->currentWidget()->findChild<QToolButton*>("runQuery")->icon().isNull());
        auto* table=restored.findChild<QTableView*>("resultTable");QCOMPARE(table->model()->rowCount(),0);
    }
    void freshTableAndSourceDraftsHaveNoChanges() {
        using namespace quesail;
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_VERIFY(root->childCount()>0);
        auto* database = root->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount()>0);
        tree->setCurrentItem(database);
        auto* create = window.findChild<QAction*>("menuNewTable");
        QVERIFY(create && create->isEnabled());
        create->trigger();
        auto* table = dynamic_cast<TablePane*>(tabs->currentWidget());
        QVERIFY(table);
        QTRY_VERIFY(table->name->hasFocus());
        QVERIFY(!table->dirty());
        QVERIFY(!table->tabTitle().endsWith('*'));
        QPointer<TablePane> fresh(table);
        QTimer dismissUnexpectedPrompt;
        connect(&dismissUnexpectedPrompt, &QTimer::timeout, &window, [] {
            if (auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
        });
        dismissUnexpectedPrompt.start(50);
        emit tabs->tabCloseRequested(tabs->currentIndex());
        QTRY_VERIFY(!fresh);
        dismissUnexpectedPrompt.stop();

        ConnectionProfile profile;
        profile.driver=DatabaseKind::MySQL;
        CatalogNode object;
        object.kind="view";
        object.database="owned";
        SourcePane source(profile, object, false);
        QVERIFY(!source.dirty());
        source.name->setText("owned_view");
        QVERIFY(source.dirty());

        TableColumnModel columns(DatabaseKind::MySQL);
        columns.resetColumns({{.name="label",.type="VARCHAR(255)"},{.name="amount",.type="DECIMAL(12,2)"}});
        auto scale=columns.index(0,12);
        QVERIFY(!(columns.flags(scale)&Qt::ItemIsEditable));
        QVERIFY(!columns.setData(scale,"34",Qt::EditRole));
        QVERIFY(columns.setData(columns.index(0,11),"2000",Qt::EditRole));
        QCOMPARE(columns.columns[0].type,QString("VARCHAR(2000)"));
        QVERIFY(columns.setData(columns.index(1,12),"4",Qt::EditRole));
        QCOMPARE(columns.columns[1].type,QString("DECIMAL(12,4)"));
    }

    void chineseInputKeepsSqlLineSpacing() {
        SqlEditor editor;
        editor.setPlainText("SELECT 1\nSELECT 2\nSELECT 3");
        editor.resize(700,400);
        editor.show();
        auto* layout=editor.document()->documentLayout();
        const auto block=editor.document()->firstBlock();
        const auto height=layout->blockBoundingRect(block).height();
        editor.moveCursor(QTextCursor::StartOfLine);
        QInputMethodEvent preedit("中文输入",{});
        QApplication::sendEvent(&editor,&preedit);
        QCOMPARE(layout->blockBoundingRect(block).height(),height);
        QInputMethodEvent commit;
        commit.setCommitString("中文输入");
        QApplication::sendEvent(&editor,&commit);
        QVERIFY(editor.toPlainText().contains("中文输入"));
        QCOMPARE(layout->blockBoundingRect(block).height(),height);
    }

    void tableDesignerPrimaryKeyOrderIsIndependentOfColumnOrder() {
        using namespace quesail;
        TableColumnModel model(DatabaseKind::SQLite);
        model.resetColumns({{.name="a", .type="INTEGER"},
                            {.name="b", .type="INTEGER"},
                            {.name="c", .type="INTEGER"}});
        QVERIFY(model.setData(model.index(2, 3), Qt::Checked, Qt::CheckStateRole));
        QVERIFY(model.setData(model.index(0, 3), Qt::Checked, Qt::CheckStateRole));
        QCOMPARE(model.index(2, 3).data().toInt(), 1);
        QCOMPARE(model.index(0, 3).data().toInt(), 2);
        model.movePrimaryKey(0, -1);
        QCOMPARE(model.index(0, 3).data().toInt(), 1);
        QCOMPARE(model.index(2, 3).data().toInt(), 2);
        model.removeColumn(0);
        QCOMPARE(model.index(1, 3).data().toInt(), 1);
        QVERIFY(model.setData(model.index(0, 3), Qt::Checked, Qt::CheckStateRole));
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        TableDefinition draft;
        draft.node.object = "owned_key_order";
        draft.columns = model.columns;
        QVERIFY(createTableSql(profile, draft).contains("PRIMARY KEY (\"c\", \"b\")"));
    }
    void damengQueryAndTableDesignerUseSchema() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.id = "owned-dameng";
        profile.name = "Fixture DM8";
        profile.driver = DatabaseKind::Dameng;
        ProfileStore(localStorePath(directory.path())).save({profile});
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
        QVERIFY(pane);
        const auto connection = pane->connection->findData(profile.id);
        QVERIFY(connection >= 0);
        pane->connection->setCurrentIndex(connection);
        QVERIFY(pane->databaseContext->isHidden());
        QVERIFY(!pane->schemaContext->isHidden());
        QVERIFY(pane->schemaContext->isEnabled());
        pane->schemaContext->setEditText("OWNED_SCHEMA");
        QVERIFY(QMetaObject::invokeMethod(pane->schemaContext->lineEdit(), "editingFinished"));
        QCOMPARE(pane->schema, QString("OWNED_SCHEMA"));
        QVERIFY(pane->database.isEmpty());
        QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
        pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));
        QVERIFY(!pane->databaseContext->isHidden());

        CatalogNode node;
        node.kind = "table";
        node.schema = "OWNED_SCHEMA";
        TablePane designer(profile, node, false);
        designer.name->setText("OWNED_TABLE");
        designer.setSchemaChoices({"OWNED_SCHEMA","SECOND_SCHEMA"});
        auto* schema = designer.findChild<QComboBox*>("tableCreateSchema");
        QVERIFY(schema);
        QCOMPARE(schema->currentText(), QString("OWNED_SCHEMA"));
        schema->setEditText("SECOND_SCHEMA");
        QCOMPARE(designer.sessionState()["schema"].toString(), QString("SECOND_SCHEMA"));
        QCOMPARE(designer.definition().node.schema, QString("SECOND_SCHEMA"));
        const auto* fields = designer.findChild<QTableView*>("tableFields");
        QVERIFY(fields && !fields->isColumnHidden(6));
        for (const auto kind : {TableObjectKind::Index, TableObjectKind::Check,
                                TableObjectKind::ForeignKey, TableObjectKind::Trigger}) {
            designer.focusObject(tableObjectKindKey(kind), {}, 1);
            QVERIFY(designer.sections->isTabVisible(designer.sections->currentIndex()));
            auto* grid = designer.findChild<QTableView*>("table_" + tableObjectKindKey(kind));
            QVERIFY(grid);
            QCOMPARE(grid->model()->rowCount(), 1);
            if (kind == TableObjectKind::Index) {
                auto* model = grid->model();
                QVERIFY(model->setData(model->index(0, 7), Qt::Checked, Qt::CheckStateRole));
                QCOMPARE(model->data(model->index(0, 2), Qt::CheckStateRole).toInt(), int(Qt::Checked));
            }
        }
        const auto* trigger = designer.findChild<SqlEditor*>("tableTriggerSql");
        QVERIFY(trigger && trigger->toPlainText().contains("CREATE OR REPLACE TRIGGER"));
    }
    void tableDesignerOptionsShowIconsAndDistinguishWarningsFromStatus() {
        quesail::ConnectionProfile profile;
        profile.name = "本机 MySQL 测试";
        profile.driver = quesail::DatabaseKind::MySQL;
        quesail::CatalogNode node;
        node.database = "workbench_dev";
        TablePane pane(profile, node, false);
        pane.resize(1000, 540);
        pane.show();
        auto* options = pane.findChild<QWidget*>("tableOptionsPage");
        QVERIFY(options);
        pane.sections->setCurrentWidget(options);
        for (int index = 0; index < pane.sections->count(); ++index)
            QVERIFY(!pane.sections->tabIcon(index).isNull());
        auto* engine = pane.findChild<QLineEdit*>("tableOption_engine");
        auto* charset = pane.findChild<QLineEdit*>("tableOption_charset");
        QVERIFY(engine && charset && engine->isVisible() && charset->isVisible());
        QVERIFY(engine->isReadOnly() && charset->isReadOnly());
        auto* enginePicker=dynamic_cast<quesail::ui::ContextSelect*>(pane.findChild<QComboBox*>("tablePicker_engine"));
        QVERIFY(enginePicker && enginePicker->opening);
        pane.setReferenceLoader([](QObject*, const quesail::CatalogNode& node, TablePane::ReferenceChoices complete) {
            if (node.kind=="tableChoice_engine") complete({"InnoDB", "MEMORY"}, {});
        });
        enginePicker->opening();
        QVERIFY(enginePicker->findText("InnoDB")>0);
        const auto* rowFormat=pane.findChild<QComboBox*>("tablePicker_rowFormat");
        QVERIFY(rowFormat && rowFormat->findText("DYNAMIC")>0);
        QVERIFY(engine->mapTo(options, QPoint{}).y() < charset->mapTo(options, QPoint{}).y());
        QCOMPARE(pane.message->text(), QString("请填写表名"));
        QCOMPARE(pane.message->property("level").toString(), QString("error"));
        QVERIFY(pane.findChild<QLabel*>("tableDesignFeedbackIcon")->isVisible());
        if (!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_OPTIONS_SCREENSHOT"))
            QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_TABLE_OPTIONS_SCREENSHOT")));

        pane.name->setText("owned_table");
        engine->setText("InnoDB");
        charset->setText("utf8mb4");
        QVERIFY(pane.canSave());
        QVERIFY(pane.sql->toPlainText().contains("utf8mb4"));
        QVERIFY(pane.message->text().contains("DDL 会自动提交"));
        QCOMPARE(pane.message->property("level").toString(), QString("warning"));

        pane.setDesignInProgress(true, "正在保存表结构…");
        QCOMPARE(pane.message->text(), QString("正在保存表结构…"));
        QCOMPARE(pane.message->property("level").toString(), QString("info"));
        pane.setDesignInProgress(false);
        quesail::TableDesignResult result;
        result.error = "服务器拒绝了本次操作。";
        pane.applyDesignResult(result, true);
        QCOMPARE(pane.message->text(), result.error);
        QCOMPARE(pane.message->property("level").toString(), QString("error"));
    }
    void tableDesignerCreatesChangesAndRestoresDrafts() {
        QTemporaryDir directory;
        {
            MainWindow window(withSqliteFixture(directory.path()));window.show();
            auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
            auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);tree->setCurrentItem(folder);
            auto* action=window.findChild<QAction*>("menuNewTable");QVERIFY(action->isEnabled());action->trigger();
            auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);
            QVERIFY(!pane->findChild<QToolButton*>("runQuery"));QVERIFY(pane->save->isVisible());QVERIFY(pane->mapTo(&window,QPoint(0,0)).y()>tabs->tabBar()->mapTo(&window,QPoint(0,0)).y());
            pane->name->setText("ui_designed_table");QVERIFY(pane->sql->toPlainText().contains("CREATE TABLE"));QVERIFY(pane->save->isEnabled());
            QSignalSpy done(&window,&MainWindow::queryFinished);QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
            QVERIFY(pane->originalDefinition().exists);QCOMPARE(pane->originalDefinition().columns.size(),1);QVERIFY(!pane->dirty());
            pane->model->addColumn(quesail::DatabaseKind::SQLite);pane->model->setData(pane->model->index(1,0),"note",Qt::EditRole);pane->model->setData(pane->model->index(1,1),"TEXT",Qt::EditRole);
            QVERIFY(pane->sql->toPlainText().contains("ADD"));QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->originalDefinition().columns.size(),2);
            quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profile=store.load().first();auto db=quesail::connectDatabase(profile);auto result=db->execute("SELECT * FROM ui_designed_table",{},quesail::cancellation());QCOMPARE(result.columns,QStringList({"id","note"}));
            tabs->setCurrentIndex(0);auto* queryTools=tabs->currentWidget()->findChild<QWidget*>("queryToolbar");QVERIFY(queryTools->isVisible());QVERIFY(!pane->save->isVisible());tabs->setCurrentWidget(pane);
            if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_TABLE_SCREENSHOT")));
            pane->model->addColumn(quesail::DatabaseKind::SQLite);pane->model->setData(pane->model->index(2,0),"pending_draft",Qt::EditRole);QVERIFY(pane->dirty());QVERIFY(window.close());
        }
        MainWindow restored(withSqliteFixture(directory.path()));QVERIFY(restored.restoredSession());auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->model->rowCount(),3);QCOMPARE(pane->originalDefinition().columns.size(),2);QVERIFY(pane->dirty());
    }
    void tableDesignerProtectsDataDraftsAndInvalidatesLoadedRows() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(root->childCount(), 1, 3000);
        auto *database = root->child(0);
        database->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(database->childCount(), 5, 3000);
        auto *tables = database->child(0);
        tables->setExpanded(true);
        QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(), 2, 3000);
        auto *customers = tables->child(0);
        QCOMPARE(customers->text(0), QString("customers"));
        tree->itemDoubleClicked(customers, 0);

        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *data = qobject_cast<DataPane *>(tabs->currentWidget());
        QVERIFY(data);
        QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(), 3000);
        auto *grid = data->findChild<QTableView *>("dataGrid");
        auto *model = grid->model();
        const auto name = model->index(0, 1);
        QVERIFY(model->setData(name, "edited only in the data tab", Qt::EditRole));
        QVERIFY(data->dirty());

        tree->setCurrentItem(customers);
        window.findChild<QAction *>("menuAlterTable")->trigger();
        auto *design = qobject_cast<TablePane *>(tabs->currentWidget());
        QVERIFY(design);
        QTRY_VERIFY_WITH_TIMEOUT(design->isLoaded(), 3000);
        QVERIFY(data->matchesTable(design->profileId, design->tableNode()));
        design->model->addColumn(quesail::DatabaseKind::SQLite);
        const auto column = design->model->rowCount() - 1;
        QVERIFY(design->model->setData(design->model->index(column, 0), "design_owned_note", Qt::EditRole));
        QVERIFY(design->model->setData(design->model->index(column, 1), "TEXT", Qt::EditRole));
        auto *service = window.findChild<quesail::QueryService *>();
        QVERIFY(service);
        QTRY_VERIFY_WITH_TIMEOUT(!service->busy(), 3000);
        QVERIFY(design->canSave());
        QVERIFY(data->dirty());
        QSignalSpy finished(&window, &MainWindow::queryFinished);
        QString prompt;
        QTimer closePrompt;
        closePrompt.setInterval(10);
        connect(&closePrompt, &QTimer::timeout, &window, [&] {
            if (auto *box = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
                prompt = box->text();
                box->accept();
            }
        });
        closePrompt.start();
        design->requestSave();
        closePrompt.stop();
        QVERIFY(!design->designInProgress());
        QVERIFY(prompt.contains("请先提交或放弃此表数据页中的修改"));
        QCOMPARE(finished.count(), 0);
        QVERIFY(data->dirty());
        QVERIFY(design->dirty());

        data->findChild<QToolButton *>("discardData")->click();
        QVERIFY(!data->dirty());
        design->requestSave();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 3000);
        QVERIFY(!design->dirty());
        QVERIFY(!(model->flags(model->index(0, 1)) & Qt::ItemIsEditable));
        QVERIFY(data->findChild<QLabel *>("dataSummary")->text().contains("表结构已更新"));
    }
    void tableDesignerChildPagesSaveAndRestoreObjectDrafts() {
        using namespace quesail;QTemporaryDir dir;auto file=quesail::test::sqliteFixture(dir.path());ConnectionProfile profile;profile.database=file;auto db=connectDatabase(profile);auto token=cancellation();db->execute("CREATE TABLE ui_children(id INTEGER PRIMARY KEY,note TEXT)",{},token);db->execute("CREATE TABLE ui_child_audit(note TEXT)",{},token);
        {
            MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_VERIFY_WITH_TIMEOUT(folder->childCount()>=4,3000);QTreeWidgetItem* table=nullptr;for(int i=0;i<folder->childCount();++i)if(folder->child(i)->text(0)=="ui_children")table=folder->child(i);QVERIFY(table);tree->setCurrentItem(table);window.findChild<QAction*>("menuAlterTable")->trigger();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);QTRY_VERIFY_WITH_TIMEOUT(pane->isLoaded(),3000);QVERIFY(!pane->dirty());QSignalSpy done(&window,&MainWindow::queryFinished);
            auto* context = pane->findChild<QLabel*>("tableDesignContext");
            QVERIFY(context && !context->wordWrap());
            auto* fields = pane->fields;
            auto* header = fields->verticalHeader();
            QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                              QPoint(header->width() / 2, header->sectionViewportPosition(1) + 10));
            QCOMPARE(fields->currentIndex().row(), 1);
            QCOMPARE(fields->selectionModel()->selectedIndexes().size(), pane->model->columnCount());
            QTest::mouseClick(fields->viewport(), Qt::LeftButton, Qt::NoModifier,
                              fields->visualRect(pane->model->index(0, 0)).center());
            QCOMPARE(fields->currentIndex().row(), 0);
            QCOMPARE(fields->selectionModel()->selectedIndexes().size(), pane->model->columnCount());

            pane->focusObject("foreignKeys", {}, 1);
            pane->commitEditor();
            auto* foreignKeys = pane->objectModels[int(TableObjectKind::ForeignKey)];
            auto* foreignKeyView = pane->objectViews[int(TableObjectKind::ForeignKey)];
            QCOMPARE(foreignKeys->rowCount(), 1);
            const auto choose = [foreignKeyView, foreignKeys](int column, const QString& value) {
                const auto cell = foreignKeys->index(0, column);
                foreignKeyView->scrollTo(cell);
                foreignKeyView->setCurrentIndex(cell);
                foreignKeyView->edit(cell);
                QPointer<QComboBox> picker;
                for (auto* candidate : foreignKeyView->findChildren<QComboBox*>("tableReferenceSelect")) {
                    if (candidate->isVisible()) {
                        picker = candidate;
                        break;
                    }
                }
                QVERIFY(picker);
                QTRY_VERIFY_WITH_TIMEOUT(picker && picker->findData(value) >= 0, 3000);
                const auto item = picker->model()->index(picker->findData(value), 0);
                picker->showPopup();
                picker->view()->scrollTo(item);
                QTRY_VERIFY(picker && picker->view()->isVisible());
                QTest::mouseClick(picker->view()->viewport(), Qt::LeftButton, Qt::NoModifier,
                                  picker->view()->visualRect(item).center());
            };
            choose(1, "id");
            choose(1, "note");
            pane->commitEditor();
            QCOMPARE(foreignKeys->objects[0].columns, QStringList({"id", "note"}));
            const auto localFields = foreignKeys->index(0, 1);
            QCOMPARE(localFields.data(Qt::DisplayRole).toString(), QString("id, note"));
            QCOMPARE(localFields.data(Qt::EditRole).toString(), QString("id, note"));

            choose(3, "orders");
            pane->commitEditor();
            QCOMPARE(foreignKeys->objects[0].referenceTable, QString("orders"));
            choose(4, "customer_id");
            choose(4, "id");
            pane->commitEditor();
            QCOMPARE(foreignKeys->objects[0].referenceColumns, QStringList({"customer_id", "id"}));
            const auto referencedFields = foreignKeys->index(0, 4);
            QCOMPARE(referencedFields.data(Qt::DisplayRole).toString(), QString("customer_id, id"));
            QCOMPARE(referencedFields.data(Qt::EditRole).toString(), QString("customer_id, id"));
            const auto ddl = pane->sql->toPlainText();
            QVERIFY2(ddl.contains("FOREIGN KEY (\"id\", \"note\") REFERENCES \"orders\" (\"customer_id\", \"id\")"),
                     qPrintable(ddl));
            QVERIFY(foreignKeys->setData(localFields, "id, \"字段, 别名\""));
            QCOMPARE(localFields.data(Qt::DisplayRole).toString(), QString("id, \"字段, 别名\""));
            QCOMPARE(foreignKeys->objects[0].columns, QStringList({"id", "字段, 别名"}));
            QVERIFY(foreignKeys->setData(localFields, "id, note"));

            choose(3, "ui_children");
            pane->commitEditor();
            QVERIFY(foreignKeys->objects[0].referenceColumns.isEmpty());
            choose(4, "note");
            pane->commitEditor();
            QCOMPARE(foreignKeys->objects[0].referenceColumns, QStringList({"note"}));
            foreignKeys->remove(0);
            pane->focusObject("indexes",{},1);pane->commitEditor();auto* indexes=pane->objectModels[int(TableObjectKind::Index)];QCOMPARE(indexes->rowCount(),1);indexes->setData(indexes->index(0,1),"note");QVERIFY(pane->sql->toPlainText().contains("CREATE INDEX"));QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QVERIFY(!pane->dirty());QCOMPARE(db->execute("SELECT count(*) FROM pragma_index_list('ui_children')",{},token).rows[0][0].toInt(),1);
            pane->focusObject("checks",{},1);pane->commitEditor();auto* checks=pane->objectModels[int(TableObjectKind::Check)];checks->setData(checks->index(0,1),"length(note)<20");QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(!pane->dirty());
            pane->focusObject("triggers", {}, 1);
            pane->commitEditor();
            auto *completion = pane->triggerSql->findChild<SqlCompletionController *>();
            QVERIFY(completion);
            QSignalSpy triggerReady(completion, &SqlCompletionController::ready);
            const QString prefix = "CREATE TRIGGER trigger_1 AFTER INSERT ON ui_children "
                                   "BEGIN INSERT INTO ui_child_audit SELECT NEW.no";
            pane->triggerSql->setPlainText(prefix + "; END");
            auto triggerCursor = pane->triggerSql->textCursor();
            triggerCursor.setPosition(int(prefix.size()));
            pane->triggerSql->setTextCursor(triggerCursor);
            auto hasNote = [&] {
                for (const auto &notification : triggerReady) {
                    const auto result = qvariant_cast<EditorCompletionResult>(notification.at(0));
                    for (const auto &item : result.items)
                        if (item.label == "note" && item.kind == "column") return true;
                }
                completion->request(SqlCompletionController::Activation::Manual);
                return false;
            };
            QTRY_VERIFY_WITH_TIMEOUT(hasNote(), 3000);
            pane->triggerSql->setPlainText("CREATE TRIGGER trigger_1 AFTER INSERT ON ui_children BEGIN INSERT INTO ui_child_audit VALUES(NEW.note); END");QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(!pane->dirty());db->execute("INSERT INTO ui_children VALUES(1,'saved')",{},token);QCOMPARE(db->execute("SELECT note FROM ui_child_audit",{},token).rows[0][0].toString(),QString("saved"));
            pane->focusObject("index",pane->objectModels[int(TableObjectKind::Index)]->objects[0].name,2);QVERIFY(pane->dirty());QVERIFY(pane->sql->toPlainText().contains("DROP INDEX"));QTRY_VERIFY(window.close());
        }
        MainWindow restored(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<TablePane*>(restored.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QVERIFY(pane->dirty());QCOMPARE(pane->originalDefinition().objects.size(),3);QCOMPARE(pane->definition().objects.size(),2);QCOMPARE(db->execute("SELECT count(*) FROM pragma_index_list('ui_children')",{},token).rows[0][0].toInt(),1);
    }
    void legacyDockerProfilesBecomeManualWithoutDockerCalls() {
        QTemporaryDir dir;quesail::ConnectionProfile profile;profile.id="old-docker";profile.name="Stopped Docker";profile.driver=quesail::DatabaseKind::MySQL;profile.database="owned";profile.credentialSource=quesail::CredentialSource::LocalDocker;profile.credentialContainer="does-not-exist";profile.credentialVariable="PASSWORD";
        quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({profile});MainWindow window(withSqliteFixture(dir.path()));auto saved=store.load();auto it=std::find_if(saved.begin(),saved.end(),[](auto p){return p.id=="old-docker";});QVERIFY(it!=saved.end());QCOMPARE(it->credentialSource,quesail::CredentialSource::Prompt);QVERIFY(it->credentialContainer.isEmpty());
        for(auto* label:window.findChildren<QLabel*>())QVERIFY(!label->text().contains("密码仅在本次会话"));
    }
    void nativeFileDataPaneOffersTablePropertiesAndCsvTools() {
        using namespace quesail;
        QueryService service;
        const auto resolver = [] { return std::optional<ConnectionProfile>{}; };
        for (const auto driver : {DatabaseKind::DuckDb, DatabaseKind::Firebird}) {
            ConnectionProfile profile;
            profile.driver = driver;
            const CatalogNode table{"table","records",{},"fixture","records"};
            DataPane editable(profile,table,service,resolver);
            QVERIFY(editable.findChild<QToolButton*>("dataEditTableStructure"));
            QVERIFY(editable.findChild<QToolButton*>("dataShowTableProperties"));
            auto* tools = editable.findChild<QToolButton*>("dataTableTools");
            QVERIFY(tools && tools->menu());
            QStringList commands;
            for (const auto* action : tools->menu()->actions()) commands << action->text();
            QStringList expected{"导入向导","导出整表","数据字典"};
            if (driver == DatabaseKind::DuckDb) expected << "数据生成";
            QCOMPARE(commands,expected);
            profile.readOnly = true;
            DataPane readOnly(profile,table,service,resolver);
            auto* readOnlyTools = readOnly.findChild<QToolButton*>("dataTableTools");
            QVERIFY(readOnlyTools && readOnlyTools->menu());
            commands.clear();
            for (const auto* action : readOnlyTools->menu()->actions()) commands << action->text();
            QCOMPARE(commands,(QStringList{"导出整表","数据字典"}));
        }
    }

    void cqlDataPaneShowsWriteControlsOnlyForWritableTables() {
        using namespace quesail;
        QueryService service;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ScyllaDb;
        const auto resolver = [] { return std::optional<ConnectionProfile>{}; };
        const CatalogNode table{"table","records",{},"fixture","records"};
        DataPane editable(profile,table,service,resolver);
        auto view = table;
        view.kind = "view";
        DataPane readOnlyView(profile,view,service,resolver);
        profile.readOnly = true;
        DataPane readOnlyTable(profile,table,service,resolver);
        editable.resize(2000,650);
        editable.show();
        auto* structure = editable.findChild<QToolButton*>("dataEditTableStructure");
        QVERIFY(structure && structure->menu());
        QStringList commands;
        for (const auto* action : structure->menu()->actions()) commands << action->text();
        QCOMPARE(commands,(QStringList{"编辑表属性","添加字段","删除字段","重命名主键字段"}));
        QVERIFY(!structure->isEnabled());
        QVERIFY(!readOnlyView.findChild<QToolButton*>("dataEditTableStructure"));
        QVERIFY(!readOnlyTable.findChild<QToolButton*>("dataEditTableStructure"));
        for (auto* pane : {&editable, &readOnlyTable}) {
            auto* tools = pane->findChild<QToolButton*>("dataTableTools");
            QVERIFY(tools && tools->menu());
            QStringList commands;
            for (const auto* action : tools->menu()->actions()) commands << action->text();
            const auto expected = pane == &editable
                ? QStringList{"导入向导", "导出整表", "数据字典", "数据生成"}
                : QStringList{"导出整表", "数据字典"};
            QCOMPARE(commands, expected);
        }
        QVERIFY(!readOnlyView.findChild<QToolButton*>("dataTableTools"));
        for (const auto* name : {"insertDataRow","deleteDataRow","commitData","discardData"}) {
            auto* control = editable.findChild<QToolButton*>(name);
            QVERIFY(control);
            QTRY_VERIFY(control->isVisibleTo(&editable));
            QVERIFY(!control->isEnabled());
            QVERIFY(readOnlyView.findChild<QToolButton*>(name)->isHidden());
            QVERIFY(readOnlyTable.findChild<QToolButton*>(name)->isHidden());
        }
    }

    void cqlGridAllowsOneDraftAndKeepsExistingPrimaryKeysFixed() {
        using namespace quesail;
        DataPageResult page;
        page.canInsertSingleRow = page.canModifyCqlRow = true;
        TableColumn key;
        key.name = "id";
        key.primaryKey = 1;
        TableColumn value;
        value.name = "label";
        TableColumn staticValue;
        staticValue.name = "shared";
        staticValue.protectedReason = "static";
        page.schema.columns = {key, value, staticValue};
        page.schema.node.tableProperties["cqlStaticColumns"] = QStringList{"shared"};
        page.result.rows = {{1,"first","partition"}, {2,"second","partition"}, {3,QVariant{},"partition"}};

        DataGridModel model;
        model.setPage(page);
        QVERIFY(!(model.flags(model.index(0,0)) & Qt::ItemIsEditable));
        QVERIFY(!(model.flags(model.index(0,2)) & Qt::ItemIsEditable));
        QVERIFY(!(model.flags(model.index(2,1)) & Qt::ItemIsEditable));
        QVERIFY(!model.canDeleteStagedRows({2}));
        QVERIFY(model.setData(model.index(0,1), "changed"));
        QVERIFY(model.canDeleteStagedRows({0}));
        QVERIFY(!model.canDeleteStagedRows({1}));
        QVERIFY(!model.setData(model.index(1,1), "another change"));
        model.addRow();
        QCOMPARE(model.rowCount(), 3);
        model.deleteRows({0,1});
        QCOMPARE(model.changes().front().state, DataRowState::Modified);
        model.deleteRows({0});
        QCOMPARE(model.changes().front().state, DataRowState::Deleted);
        model.deleteRows({0});
        QCOMPARE(model.changes().front().state, DataRowState::Modified);
        model.discard();
        model.addRow();
        QVERIFY(model.setData(model.index(3,0), 4));
        model.deleteRows({3});
        QCOMPARE(model.rowCount(), 3);
        QVERIFY(model.changes().isEmpty());
    }

    void cqlGridGroupsOnlyDeletesFromTheSamePartition() {
        using namespace quesail;
        DataPageResult page;
        page.canInsertSingleRow = page.canModifyCqlRow = true;
        TableColumn tenant, region, item, label;
        tenant.name = "tenant";
        tenant.primaryKey = 1;
        region.name = "region";
        region.primaryKey = 2;
        item.name = "item";
        item.primaryKey = 3;
        label.name = "label";
        page.schema.columns = {tenant,region,item,label};
        page.schema.node.tableProperties["cqlPartitionFields"] = QStringList{"tenant","region"};
        page.result.rows = {{1,"east",1,"one"}, {1,"east",2,"two"}, {1,"west",1,"one"}};
        DataGridModel model;
        model.setPage(page);
        QVERIFY(model.canDeleteStagedRows({0,1}));
        QVERIFY(!model.canDeleteStagedRows({0,2}));
        model.deleteRows({0,2});
        QVERIFY(model.changes().isEmpty());
        model.deleteRows({0,1});
        QCOMPARE(model.changes().size(), 2);
        QVERIFY(!model.canDeleteStagedRows({2}));
        QVERIFY(!model.setData(model.index(2,3),"separate action"));
        model.deleteRows({0});
        QCOMPARE(model.changes().size(), 1);
        model.discard();
        QVERIFY(model.setData(model.index(1,3),"change that needs a separate commit"));
        QVERIFY(!model.canDeleteStagedRows({0,1}));
        QCOMPARE(model.changes().front().state, DataRowState::Modified);
    }

    void dataGridCommitsPagesFiltersAndKeepsFailedDrafts() {
        QTemporaryDir directory;quesail::ConnectionProfile profile;profile.database=quesail::test::sqliteFixture(directory.path());auto db=quesail::connectDatabase(profile);auto token=quesail::cancellation();
        db->execute("CREATE TABLE ui_data(id INTEGER PRIMARY KEY,label TEXT UNIQUE NOT NULL DEFAULT 'todo',note TEXT,payload BLOB)",{},token);
        db->execute("WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<125) INSERT INTO ui_data SELECT x,'row-'||x,'note',X'00FF' FROM n",{},token);
        {
            MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),3,3000);auto* object=folder->child(2);QCOMPARE(object->text(0),QString("ui_data"));tree->scrollToItem(object);
            QSignalSpy done(&window,&MainWindow::queryFinished);tree->itemDoubleClicked(object,0);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
            auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(pane);QVERIFY(pane->isLoaded());
            auto *grid = pane->findChild<QTableView *>("dataGrid");
            QVERIFY(grid);
            auto *model = qobject_cast<DataGridModel *>(grid->model());
            QVERIFY(model);
            const auto button = [pane](const char *name) { return pane->findChild<QToolButton *>(name); };
            auto *next = button("nextDataPage");
            auto *commit = button("commitData");
            auto *filterColumn = pane->findChild<QComboBox *>("dataFilterColumn");
            auto *filterOp = pane->findChild<QComboBox *>("dataFilterOperator");
            auto *sortColumn = pane->findChild<QComboBox *>("dataSortColumn");
            auto *direction = pane->findChild<QComboBox *>("dataSortDirection");
            QVERIFY(model->editable);QCOMPARE(model->rowCount(),100);QVERIFY(next->isEnabled());QVERIFY(model->headerData(0,Qt::Horizontal,Qt::DisplayRole).toString().contains("INTEGER"));
            auto index=model->index(0,1);grid->setCurrentIndex(index);grid->edit(index);auto* cellEditor=grid->findChild<QLineEdit*>();QVERIFY(cellEditor);cellEditor->selectAll();QTest::keyClicks(cellEditor,"edited-from-ui");QTest::keyClick(cellEditor,Qt::Key_Return);QTRY_COMPARE(model->rows[0].values[1].toString(),QString("edited-from-ui"));
            model->setData(model->index(0,2),QVariant{});QVERIFY(pane->dirty());QVERIFY(!next->isEnabled());QVERIFY(commit->isEnabled());
            grid->setCurrentIndex(model->index(1,0));QTest::mouseClick(button("deleteDataRow"),Qt::LeftButton);QCOMPARE(model->rows[1].state,quesail::DataRowState::Deleted);
            QTest::mouseClick(button("insertDataRow"),Qt::LeftButton);QCOMPARE(model->rowCount(),101);model->setData(model->index(100,1),"inserted-from-ui");model->setData(model->index(100,2),QString(""));
            if(!qEnvironmentVariableIsEmpty("QUESAIL_DATA_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_DATA_SCREENSHOT")));
            QTest::mouseClick(commit,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(!pane->dirty());
            auto actual=db->execute("SELECT label,note FROM ui_data WHERE id=1",{},token);QCOMPARE(actual.rows[0][0].toString(),QString("edited-from-ui"));QVERIFY(!actual.rows[0][1].isValid());actual=db->execute("SELECT count(*) FROM ui_data",{},token);QCOMPARE(actual.rows[0][0].toInt(),125);
            auto *service = window.findChild<quesail::QueryService *>();
            QVERIFY(service);
            bool keyset = false;
            connect(service, &quesail::QueryService::dataPageCompleted, &window,
                    [&keyset](const QString &, const quesail::DataPageResult &result) {
                        keyset = result.keyset;
                    });
            QTest::mouseClick(next,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(keyset);QCOMPARE(model->rowCount(),25);QCOMPARE(model->rows[0].values[0].toInt(),102);
            QTest::mouseClick(button("previousDataPage"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);QCOMPARE(model->rows[0].values[0].toInt(),1);
            filterColumn->setCurrentIndex(filterColumn->findData(1));filterOp->setCurrentIndex(filterOp->findData(int(quesail::DataFilter::Contains)));pane->findChild<QLineEdit *>("dataFilterValue")->setText("edited");QTest::mouseClick(button("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),5,3000);QCOMPARE(model->rowCount(),1);
            filterOp->setCurrentIndex(filterOp->findData(int(quesail::DataFilter::None)));sortColumn->setCurrentIndex(sortColumn->findData(0));direction->setCurrentIndex(1);QTest::mouseClick(button("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),6,3000);QCOMPARE(model->rows[0].values[0].toInt(),126);
            model->addRow();model->setData(model->index(100,1),"inserted-from-ui");QTest::mouseClick(commit,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),7,3000);auto* error=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(error);QVERIFY(error->findChild<QPlainTextEdit*>("databaseErrorDetails")->toPlainText().contains("回滚"));QVERIFY(pane->dirty());error->accept();model->discard();QVERIFY(window.close());
        }
        MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(pane);QVERIFY(!pane->isLoaded());QVERIFY(!pane->dirty());QVERIFY(pane->viewSettings()["descending"].toBool());
    }
    void dataPanesIgnoreClosedReadAndRouteNextResultToItsOwner() {
        QTemporaryDir directory;
        quesail::ConnectionProfile profile;
        profile.id = "data-pane-owned";
        profile.database = quesail::test::sqliteFixture(directory.path());
        quesail::CatalogNode customers;
        customers.kind = "table";
        customers.object = customers.name = "customers";
        auto orders = customers;
        orders.object = orders.name = "orders";
        quesail::QueryService service;
        const auto resolve = [&profile] { return std::optional{profile}; };
        DataPane first(profile, customers, service, resolve);
        DataPane second(profile, orders, service, resolve);
        QSignalSpy completed(&service, &quesail::QueryService::dataPageCompleted);
        QSignalSpy firstFinished(&first, &DataPane::operationFinished);
        QSignalSpy secondFinished(&second, &DataPane::operationFinished);

        first.requestRefresh();
        QVERIFY(service.busy());
        first.cancelLoad();
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 3000);
        QVERIFY(!first.isLoaded());
        QCOMPARE(firstFinished.count(), 0);

        second.requestRefresh();
        QTRY_COMPARE_WITH_TIMEOUT(secondFinished.count(), 1, 3000);
        QCOMPARE(completed.count(), 2);
        QVERIFY(second.isLoaded());
        QVERIFY(second.cachedRows().columns.contains("order_no"));
        QVERIFY(!first.isLoaded());
        QCOMPARE(firstFinished.count(), 0);
    }

    void dataPaneEditsAndRestoresAdvancedCriteria() {
        QTemporaryDir directory;
        quesail::ConnectionProfile profile;
        profile.id = "criteria-owned";
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = quesail::connectDatabase(profile);
        const auto token = quesail::cancellation();
        QVERIFY(db->execute("CREATE TABLE owned_criteria(id INTEGER PRIMARY KEY, label TEXT, priority INTEGER)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO owned_criteria VALUES "
            "(1,'alpha',1),(2,'beta',2),(3,'alpha',2),(4,'alpha',2)", {}, token).error.isEmpty());
        quesail::CatalogNode node;
        node.kind = "table";
        node.name = node.object = "owned_criteria";
        node.schema = "main";
        quesail::QueryService service;
        const auto resolver = [&profile] { return std::optional{profile}; };
        DataPane pane(profile, node, service, resolver);
        pane.resize(960, 580);
        pane.show();
        QSignalSpy finished(&pane, &DataPane::operationFinished);
        pane.requestRefresh();
        QTRY_VERIFY(pane.isLoaded());
        auto* advanced = pane.findChild<QToolButton*>("editDataCriteria");
        QVERIFY(advanced);
        bool applied = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("dataCriteriaDialog");
            if (!dialog) return;
            const auto close = qScopeGuard([&] { if (!applied) dialog->reject(); });
            const auto add = [dialog](const char* id) { dialog->findChild<QToolButton*>(id)->click(); };
            const auto field = [](auto* row, QString name) {
                auto* select = row->template findChild<QComboBox*>("dataCriteriaField");
                select->setCurrentIndex(select->findData(name));
            };
            add("addDataCondition");
            add("addDataCondition");
            const auto conditions = dialog->findChildren<QWidget*>("dataConditionRow");
            QCOMPARE(conditions.size(), 2);
            field(conditions[0], "label");
            conditions[0]->findChild<QLineEdit*>("dataCriteriaValue")->setText("alpha");
            field(conditions[1], "id");
            auto* op = conditions[1]->findChild<QComboBox*>("dataCriteriaOperation");
            op->setCurrentIndex(op->findData(int(quesail::DataFilter::AtLeast)));
            conditions[1]->findChild<QLineEdit*>("dataCriteriaValue")->setText("3");
            add("addDataOrdering");
            add("addDataOrdering");
            const auto order = dialog->findChildren<QWidget*>("dataOrderingRow");
            QCOMPARE(order.size(), 2);
            field(order[0], "priority");
            field(order[1], "id");
            order[0]->findChild<QComboBox*>("dataCriteriaOperation")->setCurrentIndex(1);
            order[1]->findChild<QComboBox*>("dataCriteriaOperation")->setCurrentIndex(1);
            order[1]->findChild<QToolButton*>("moveDataOrderUp")->click();
            dialog->findChild<QPushButton*>("applyDataCriteria")->click();
            applied = dialog->result() == QDialog::Accepted;
        });
        advanced->click();
        QVERIFY(applied);
        QTRY_COMPARE(finished.count(), 2);
        const auto settings = pane.viewSettings();
        QCOMPARE(settings["sortTerms"].toArray().first().toObject()["column"].toString(), QString("id"));
        QCOMPARE(settings["filterTerms"].toArray().size(), 2);
        QCOMPARE(pane.cachedRows().rows.size(), 2);
        QCOMPARE(pane.cachedRows().rows[0][0].toInt(), 4);
        auto* grid = pane.findChild<QTableView*>("dataGrid");
        QCOMPARE(grid->horizontalHeader()->sortIndicatorSection(), 0);
        QCOMPARE(grid->horizontalHeader()->sortIndicatorOrder(), Qt::DescendingOrder);
        QVERIFY(!pane.findChild<QComboBox*>("dataFilterColumn")->isEnabled());

        DataPane restored(profile, node, service, resolver);
        restored.restoreState(pane.sessionState());
        restored.requestRefresh();
        QTRY_VERIFY(restored.isLoaded());
        QCOMPARE(restored.cachedRows().rows, pane.cachedRows().rows);
        QCOMPARE(restored.viewSettings(), settings);

        QSignalSpy refiltered(&restored, &DataPane::operationFinished);
        auto* restoredOptions = restored.findChild<QToolButton*>("editDataCriteria");
        bool rawApplied = false;
        QTimer::singleShot(0, &restored, [&] {
            auto* dialog = restored.findChild<QDialog*>("dataCriteriaDialog");
            if (!dialog) return;
            const auto close = qScopeGuard([&] { if (!rawApplied) dialog->reject(); });
            auto* mode = dialog->findChild<QCheckBox*>("useCustomDataWhere");
            QVERIFY(mode);
            mode->setChecked(true);
            auto* expression = dialog->findChild<QPlainTextEdit*>("customDataWhere");
            QVERIFY(expression);
            QVERIFY(expression->isVisible());
            expression->setPlainText("WHERE id = 2");
            dialog->findChild<QPushButton*>("applyDataCriteria")->click();
            rawApplied = dialog->result() == QDialog::Accepted;
        });
        restoredOptions->click();
        QVERIFY(rawApplied);
        QTRY_COMPARE(refiltered.count(), 1);
        QCOMPARE(restored.cachedRows().rows.size(), 1);
        QCOMPARE(restored.cachedRows().rows[0][0].toInt(), 2);
        QCOMPARE(restored.viewSettings()["filterExpression"].toString(), QString("id = 2"));
    }

    void queryResultEditsAndInsertsInTheExistingGrid() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile fixture;
        fixture.database = quesail::test::sqliteFixture(directory.path());
        auto database = connectDatabase(fixture);
        const auto cancel = cancellation();
        QVERIFY(database->execute("CREATE TABLE inline_rows(id INTEGER PRIMARY KEY, label TEXT NOT NULL DEFAULT 'default label')", {}, cancel).error.isEmpty());
        QVERIFY(database->execute("INSERT INTO inline_rows VALUES (1, 'first'), (2, 'second')", {}, cancel).error.isEmpty());

        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1250, 850);
        window.show();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
        auto* service = window.findChild<QueryService*>();
        QVERIFY(pane && service);
        QSignalSpy queried(service, &QueryService::completed);
        QSignalSpy committed(service, &QueryService::dataCommitCompleted);
        auto* source = pane->findChild<QToolButton*>("queryEditSourceTable");
        const auto run = [&](const QString& sql) { pane->editor->setPlainText(sql); pane->run->click(); };
        run("SELECT * FROM main.inline_rows;");
        QTRY_COMPARE(queried.size(), 1);
        QCOMPARE(source->text(), QString("编辑结果"));
        pane->model->setSortColumn(0, Qt::DescendingOrder);
        pane->model->setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, "2"});
        const auto tabCount = tabs->count();
        auto* grid = pane->table;
        source->click();
        QCOMPARE(tabs->count(), tabCount);
        QCOMPARE(pane->resultTabs->currentWidget(), grid);
        QVERIFY(!QApplication::activeModalWidget());
        auto* edit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
        QVERIFY(edit && edit->isVisible());
        auto* model = qobject_cast<DataGridModel*>(grid->model());
        QVERIFY(model);
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0).data(Qt::UserRole).toInt(), 2);
        QVERIFY(!pane->run->isEnabled());

        const auto cell = model->index(0, 1);
        grid->setCurrentIndex(cell);
        const auto cellPoint = grid->visualRect(cell).center();
        QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, cellPoint);
        QTest::mouseDClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, cellPoint);
        QTRY_VERIFY(grid->isEditingCell());
        auto* field = grid->findChild<QLineEdit*>();
        QVERIFY(field);
        field->setText("discard me");
        QTest::keyClick(field, Qt::Key_Return);
        QTRY_COMPARE(model->index(0, 1).data(Qt::EditRole).toString(), QString("discard me"));
        edit->findChild<QToolButton*>("discardCachedQueryRows")->click();
        QCOMPARE(model->index(0, 1).data(Qt::EditRole).toString(), QString("second"));
        QVERIFY(model->setData(model->index(0, 1), "changed"));
        auto* add = edit->findChild<QToolButton*>("insertCachedQueryRow");
        auto* commit = edit->findChild<QToolButton*>("commitCachedQueryRows");
        QVERIFY(add && commit && add->isEnabled());
        add->click();
        QCOMPARE(model->rowCount(), 2);
        QVERIFY(model->setData(model->index(1, 0), 1));
        commit->click();
        QTRY_COMPARE(committed.size(), 1);
        QVERIFY(pane->editingResultRows());
        QCOMPARE(model->pendingCount(), 2);
        const auto original = database->execute("SELECT label FROM inline_rows WHERE id = 2", {}, cancel);
        QCOMPARE(original.rows.front().front().toString(), QString("second"));

        QVERIFY(model->setData(model->index(1, 0), 3));
        commit->click();
        QTRY_COMPARE(committed.size(), 2);
        QTRY_VERIFY(!pane->editingResultRows());
        QCOMPARE(grid->model(), pane->model);
        QVERIFY(source->isHidden());
        QVERIFY(pane->summary->text().contains("已提交"));
        const auto saved = database->execute("SELECT label FROM inline_rows ORDER BY id", {}, cancel);
        QCOMPARE(saved.rows, (QVector<QVector<QVariant>>{{"first"}, {"changed"}, {"default label"}}));

        run("SELECT * FROM main.inline_rows WHERE id = 100;");
        QTRY_COMPARE(queried.size(), 2);
        QCOMPARE(pane->model->rowCount(), 0);
        QCOMPARE(source->text(), QString("编辑结果"));
        source->click();
        QVERIFY(pane->editingResultRows());
        auto* emptyEdit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
        QVERIFY(emptyEdit->findChild<QToolButton*>("insertCachedQueryRow")->isEnabled());
        emptyEdit->findChild<QToolButton*>("closeCachedQueryRows")->click();
        QVERIFY(!pane->editingResultRows());
    }

    void queryResultOpensFreshScopedTableDataWithItsFilter() {
        QTemporaryDir directory;
        quesail::ConnectionProfile fixture;
        fixture.database = quesail::test::sqliteFixture(directory.path());
        auto database = quesail::connectDatabase(fixture);
        const auto cancel = quesail::cancellation();
        QVERIFY(database->execute("CREATE TABLE orders_preview(id INTEGER)", {}, cancel).error.isEmpty());
        QVERIFY(database->execute("INSERT INTO orders_preview VALUES (1), (2)", {}, cancel).error.isEmpty());
        database.reset();
        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1100, 760);
        window.show();
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* service = window.findChild<quesail::QueryService*>();
        QVERIFY(tabs && service);
        auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
        QVERIFY(pane);
        auto* source = pane->findChild<QToolButton*>("queryEditSourceTable");
        QVERIFY(source && source->isHidden());
        QSignalSpy finished(service, &quesail::QueryService::completed);
        const auto run = [&](const QString& sql) {
            pane->editor->setPlainText(sql);
            pane->run->click();
        };
        run("SELECT * FROM main.orders_preview WHERE id IN (1, 2) AND (id > 1);");
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(pane->model->rowCount(), 1);
        QVERIFY(source->isVisible());
        QVERIFY(source->isEnabled());
        QCOMPARE(source->text(), QString("编辑源表"));
        QVERIFY(source->toolTip().contains("orders_preview"));

        // Editing the SQL text after the run does not change the displayed result's target.
        pane->editor->setPlainText("SELECT * FROM customers;");
        source->click();
        auto* data = qobject_cast<DataPane*>(tabs->currentWidget());
        QVERIFY(data);
        QCOMPARE(data->tableNode().object, QString("orders_preview"));
        QCOMPARE(data->tableNode().schema, QString("main"));
        QTRY_VERIFY(data->isLoaded());
        QCOMPARE(data->cachedRows().rows.size(), 1);
        QCOMPARE(data->cachedRows().rows.front().front().toInt(), 2);
        QCOMPARE(data->viewSettings()["filterExpression"].toString(), QString("id IN (1, 2) AND (id > 1)"));

        tabs->setCurrentWidget(pane);
        run("SELECT * FROM orders JOIN customers ON customers.id = orders.customer_id;");
        QTRY_COMPARE(finished.size(), 2);
        QVERIFY(source->isHidden());
        run("SELECT * FROM orders WHERE abs(id) = 1;");
        QTRY_COMPARE(finished.size(), 3);
        QVERIFY(source->isHidden());
        QTimer confirmTemporaryTable;
        connect(&confirmTemporaryTable, &QTimer::timeout, &window, [&] {
            auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety");
            if (dialog && dialog->isVisible()) {
                confirmTemporaryTable.stop();
                dialog->findChild<QPushButton*>("executeRiskySql")->click();
            }
        });
        confirmTemporaryTable.start(10);
        run("CREATE TEMP TABLE orders(id INTEGER PRIMARY KEY);");
        QTRY_COMPARE(finished.size(), 4);
        run("SELECT * FROM orders;");
        QTRY_COMPARE(finished.size(), 5);
        QVERIFY(source->isHidden());
    }

    void dataPaneObjectToolsStayScopedToItsTable() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* connection = tree->topLevelItem(0);
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto* database = connection->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount() > 0);
        auto* tables = database->child(0);
        tables->setExpanded(true);
        QTRY_COMPARE(tables->childCount(), 2);
        auto* customers = tables->child(0);
        QCOMPARE(customers->text(0), QString("customers"));
        tree->itemDoubleClicked(customers, 0);
        tree->setCurrentItem(tables->child(1));
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* pane = qobject_cast<DataPane*>(tabs->currentWidget());
        QVERIFY(pane);
        QTRY_VERIFY(pane->isLoaded());

        auto* structure = pane->findChild<QToolButton*>("dataEditTableStructure");
        QVERIFY(structure);
        QVERIFY(structure->isEnabled());
        structure->click();
        auto* table = qobject_cast<TablePane*>(tabs->currentWidget());
        QVERIFY(table);
        QCOMPARE(table->tableNode().object, QString("customers"));
        QTRY_VERIFY(table->originalDefinition().detailsLoaded);
        tabs->setCurrentWidget(pane);
        const int tabCount = tabs->count();
        structure->click();
        QCOMPARE(tabs->currentWidget(), table);
        QCOMPARE(tabs->count(), tabCount);

        tabs->setCurrentWidget(pane);
        auto* properties = pane->findChild<QToolButton*>("dataShowTableProperties");
        QVERIFY(properties);
        properties->click();
        auto* details = window.findChild<QDialog*>("objectPropertiesDialog");
        QVERIFY(details);
        QVERIFY(details->windowTitle().startsWith("customers"));
        auto* grid = details->findChild<QTableView*>("objectPropertiesGrid");
        QTRY_VERIFY(grid->model()->rowCount() > 2);
        details->close();
        auto* service = window.findChild<quesail::QueryService*>();
        QTRY_VERIFY(!service->busy());

        auto* tools = pane->findChild<QToolButton*>("dataTableTools");
        QVERIFY(tools);
        QVERIFY(tools->menu());
        const auto actions = tools->menu()->actions();
        const auto import = std::find_if(actions.cbegin(), actions.cend(), [](const auto* action) {
            return action->text() == "导入向导";
        });
        QVERIFY(import != actions.cend());
        QVERIFY((*import)->isEnabled());
        (*import)->trigger();
        auto* task = window.findChild<QDialog*>("tableTaskDialog");
        QVERIFY(task);
        QCOMPARE(task->findChild<QComboBox*>("taskTable")->currentText(), QString("customers"));
        task->reject();

        auto* model = qobject_cast<DataGridModel*>(pane->findChild<QTableView*>("dataGrid")->model());
        QVERIFY(model);
        model->addRow();
        QVERIFY(pane->dirty());
        QVERIFY(!(*import)->isEnabled());
        model->discard();
        QVERIFY((*import)->isEnabled());
    }

    void tableDataBulkDeleteAndAutomaticRefreshKeepDraftsSafe() {
        QTemporaryDir directory;
        quesail::ConnectionProfile profile;
        profile.id = "owned-grid";
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = quesail::connectDatabase(profile);
        const auto token = quesail::cancellation();
        QVERIFY(db->execute("CREATE TABLE owned_grid(id INTEGER PRIMARY KEY, note TEXT)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO owned_grid VALUES (1, 'a'), (2, 'b'), (3, 'c')", {}, token).error.isEmpty());
        quesail::CatalogNode object;
        object.kind = "table";
        object.name = object.object = "owned_grid";
        quesail::QueryService service;
        int credentialRequests = 0;
        DataPane pane(profile, object, service, [&] {
            ++credentialRequests;
            return std::optional{profile};
        });
        pane.show();
        QSignalSpy loaded(&service, &quesail::QueryService::dataPageCompleted);
        pane.requestRefresh();
        QTRY_VERIFY_WITH_TIMEOUT(pane.isLoaded(), 3000);
        auto* grid = pane.findChild<QTableView*>("dataGrid");
        auto* model = qobject_cast<DataGridModel*>(grid->model());
        QVERIFY(model && model->editable);
        auto* autoRefresh = pane.findChild<QToolButton*>("dataAutoRefresh");
        auto* timer = pane.findChild<QTimer*>("tableDataRefreshTimer");
        auto* remove = pane.findChild<QToolButton*>("deleteDataRow");
        auto* discard = pane.findChild<QToolButton*>("discardData");
        QVERIFY(autoRefresh && timer && remove && discard);
        for (auto* action : autoRefresh->menu()->actions())
            if (action->data().toInt() == 5)
                action->trigger();
        QVERIFY(timer->isActive());
        const int manualAuthCount = credentialRequests;

        model->addRow();
        grid->selectionModel()->clearSelection();
        grid->selectionModel()->select(model->index(0, 0), QItemSelectionModel::Select);
        grid->selectionModel()->select(model->index(2, 1), QItemSelectionModel::Select);
        grid->selectionModel()->select(model->index(3, 0), QItemSelectionModel::Select);
        remove->click();
        QCOMPARE(model->rowCount(), 3);
        QCOMPARE(model->rows[0].state, quesail::DataRowState::Deleted);
        QCOMPARE(model->rows[1].state, quesail::DataRowState::Clean);
        QCOMPARE(model->rows[2].state, quesail::DataRowState::Deleted);
        QCOMPARE(db->execute("SELECT count(*) FROM owned_grid", {}, token).rows[0][0].toInt(), 3);

        QVERIFY(db->execute("INSERT INTO owned_grid VALUES(4, 'new')", {}, token).error.isEmpty());
        timer->start(20);
        QTest::qWait(100);
        QCOMPARE(loaded.count(), 1);
        QVERIFY(pane.dirty());
        discard->click();
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 4, 3000);
        QCOMPARE(credentialRequests, manualAuthCount);
        pane.stopAutomaticRefresh();
        QVERIFY(!timer->isActive());
    }
    void initialDatabaseListUsesCurrentDraftAndLeavesItEditable() {
        using namespace quesail;
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT", &configured);
        if (!configured) QSKIP("Requires a disposable OceanBase CE fixture");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.name = "Owned OceanBase connection";
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root@test";
        profile.database = "draft_database";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        QueryService service;
        ConnectionDialog dialog(profile, true, {}, service);
        dialog.show();
        auto* field = dialog.findChild<QLineEdit*>("initialDatabase");
        auto* refresh = dialog.findChild<QToolButton*>("loadInitialDatabases");
        QVERIFY(field && refresh && field->completer());
        QSignalSpy completed(&service, &QueryService::catalogCompleted);
        refresh->click();
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 8000);
        QVERIFY(!field->isReadOnly());
        QCOMPARE(field->text(), QString("draft_database"));
        const auto* names = field->completer()->model();
        const auto hasDatabase = [&](const QString& name) {
            for (int row = 0; row < names->rowCount(); ++row)
                if (names->index(row, 0).data().toString() == name) return true;
            return false;
        };
        QVERIFY(hasDatabase("test"));
        field->setText("manual_selection");
        QCOMPARE(dialog.profile().database, QString("manual_selection"));
        refresh->click();
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 2, 8000);
        QCOMPARE(field->text(), QString("manual_selection"));
        QCOMPARE(service.sessionCount(), 0);
    }

    void connectionDraftCanBeTestedWithoutOpeningOrSavingIt() {
        QTemporaryDir dir;quesail::ConnectionProfile profile;profile.id="test-only";profile.name="Test draft";profile.database=quesail::test::sqliteFixture(dir.path());
        quesail::QueryService service;
        bool injectLongError = false;
        const auto longError = QString("Connection refused\n") +
            QString("Driver diagnostic detail ").repeated(90) + "last diagnostic";
        connect(&service, &quesail::QueryService::connectionTestCompleted, &service,
                [&](const QString& id, quesail::QueryOutcome outcome) {
            if (!injectLongError) return;
            injectLongError = false;
            outcome.result.error = longError;
            emit service.connectionTestCompleted(id, outcome);
        });
        ConnectionDialog dialog(profile, false, {}, service);
        dialog.show();
        QCoreApplication::processEvents();
        auto* test = dialog.findChild<QPushButton*>("testConnection");
        auto* status = dialog.findChild<QLabel*>("connectionTestResult");
        auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
        auto* name = dialog.findChild<QLineEdit*>("connectionName");
        QVERIFY(test && status && tabs && name);
        const auto initialTabs = tabs->geometry();
        const auto initialButtons = test->geometry();
        const auto initialStatus = status->geometry();
        test->click();
        QVERIFY(!test->isEnabled());
        QVERIFY(tabs->isEnabled());
        QCOMPARE(tabs->geometry(), initialTabs);
        QCOMPARE(status->geometry(), initialStatus);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("连接成功"), 3000);

        injectLongError = true;
        test->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("连接失败：Connection refused "), 3000);
        QVERIFY(status->text().endsWith(QChar(0x2026)));
        QVERIFY(!status->text().contains('\n'));
        QVERIFY(status->toolTip().contains("last diagnostic"));
        QCOMPARE(tabs->geometry(), initialTabs);
        QCOMPARE(test->geometry(), initialButtons);
        QCOMPARE(status->geometry(), initialStatus);
        const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
        if (!preview.isEmpty())
            QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-status.png")));

        test->click();
        name->setText("Changed during the test");
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), QString("连接设置已修改，请重新测试。"), 3000);
        QCOMPARE(service.sessionCount(),0);QVERIFY(!service.isConnected(profile.id));
        auto* path=dialog.findChild<QLineEdit*>("databasePath");path->setText(dir.filePath("missing.db"));
        auto* save=dialog.findChild<QPushButton*>("saveConnection");QVERIFY(save);save->click();QVERIFY(dialog.isVisible());QVERIFY(!QFileInfo::exists(path->text()));
        dialog.findChild<QPushButton*>("connectionBack")->click();dialog.findChild<QToolButton*>("choose_mysql")->click();dialog.findChild<QPushButton*>("connectionNext")->click();dialog.findChild<QLineEdit*>("initialDatabase")->clear();
        QCOMPARE(dialog.findChild<QSpinBox*>("connectionPort")->value(),3306);
        save->click();QCOMPARE(dialog.result(),int(QDialog::Accepted));QVERIFY(dialog.profile().database.isEmpty());
    }
    void connectionSettingsRoundTripAndTunnelExclusion(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::PostgreSQL;p.name="Owned PG";p.database="postgres";p.host="db.example";p.advanced.readTimeout=0;p.advanced.connectTimeout=12;p.notes="连接备注";p.ssl.serverName="tls.example";QueryService service;ConnectionDialog dialog(p,true,{},service);dialog.show();auto* tabs=dialog.findChild<QTabWidget*>("connectionSettingsTabs");QStringList labels;for(int i=0;i<tabs->count();++i)labels<<tabs->tabText(i);QCOMPARE(labels,QStringList({"常规","高级","SSL","SSH","HTTP","备注"}));auto actual=dialog.profile();QCOMPARE(actual.notes,p.notes);QCOMPARE(actual.advanced,p.advanced);QCOMPARE(actual.ssl,p.ssl);
        auto* ssh=dialog.findChild<QCheckBox*>("connection_useSsh");auto* http=dialog.findChild<QCheckBox*>("connection_useHttp");ssh->setChecked(true);QVERIFY(!http->isEnabled());ssh->setChecked(false);http->setChecked(true);QVERIFY(!ssh->isEnabled());QVERIFY(dialog.profile().http.enabled);QCOMPARE(service.sessionCount(),0);
        ConnectionProfile oracle;oracle.driver=DatabaseKind::Oracle;oracle.oracle.addressKind=OracleAddressKind::TNS;oracle.database="owned_tns";oracle.oracle.role=OracleRole::SysDBA;ConnectionDialog oracleDialog(oracle,true,{},service);QVERIFY(!oracleDialog.findChild<QLineEdit*>("connectionHost")->isEnabled());QCOMPARE(oracleDialog.profile().oracle.addressKind,OracleAddressKind::TNS);QCOMPARE(oracleDialog.profile().oracle.role,OracleRole::SysDBA);
    }
    void oceanBaseTenantModeCanBeSelectedAndEdited() {
        using namespace quesail;
        using K=DatabaseKind;
        QueryService service;
        ConnectionProfile initial;
        ConnectionDialog dialog(initial,false,{},service,nullptr,true);
        dialog.show();
        auto* card=dialog.findChild<QToolButton*>("choose_oceanbase");
        auto* next=dialog.findChild<QPushButton*>("connectionNext");
        QVERIFY(card && next);
        card->click();next->click();
        auto* mode=dialog.findChild<QComboBox*>("oceanBaseTenantMode");
        QVERIFY(mode && mode->isVisible());
        const auto* hint = dialog.findChild<QLabel*>("oceanBaseTenantModeHelp");
        QVERIFY(hint && hint->isVisible());
        QVERIFY(hint->toolTip().contains("MySQL"));
        QVERIFY(hint->toolTip().contains("Oracle"));
        const auto* badge = dialog.findChild<QLabel*>("connectionBadge");
        QVERIFY(badge);
        const auto original = quesail::ui::databaseIcon(K::OceanBase).pixmap(QSize(31, 31)).toImage();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QCOMPARE(badge->pixmap().toImage(), original);
#else
        QCOMPARE(badge->pixmap(Qt::ReturnByValue).toImage(), original);
#endif
        const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
        if (!preview.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-oceanbase.png")));
        }
        QCOMPARE(dialog.profile().driver,K::OceanBase);
        QCOMPARE(dialog.profile().port,2881);
        dialog.findChild<QLineEdit*>("connectionHost")->setText("test.example");
        dialog.findChild<QSpinBox*>("connectionPort")->setValue(3881);
        dialog.findChild<QLineEdit*>("connectionUser")->setText("mysql_user@test");
        dialog.findChild<QLineEdit*>("connectionPassword")->setText("fixture-draft");
        mode->setCurrentIndex(1);
        auto oracle=dialog.profile();
        QCOMPARE(oracle.driver,K::OceanBaseOracle);
        QCOMPARE(oracle.host,QString("test.example"));
        QCOMPARE(oracle.port,3881);
        QVERIFY(oracle.user.isEmpty());
        QVERIFY(oracle.password.isEmpty());
        QVERIFY(oracle.database.isEmpty());
        QVERIFY(!dialog.findChild<QLineEdit*>("databasePath")->isVisible());
        mode->setCurrentIndex(0);
        QCOMPARE(dialog.profile().user,QString("mysql_user@test"));
        QCOMPARE(dialog.profile().password,QString("fixture-draft"));
        mode->setCurrentIndex(1);
        dialog.findChild<QLineEdit*>("connectionUser")->setText("APP@tenant");
        oracle=dialog.profile();
        ConnectionDialog edit(oracle,true,{},service);
        edit.show();
        QVERIFY(!edit.findChild<QPushButton*>("connectionNext"));
        auto* savedMode=edit.findChild<QComboBox*>("oceanBaseTenantMode");
        QVERIFY(savedMode && savedMode->isVisible());
        QCOMPARE(savedMode->currentIndex(),1);
        QCOMPARE(edit.profile().driver,K::OceanBaseOracle);
        QCOMPARE(edit.profile().user,QString("APP@tenant"));
        QCOMPARE(service.sessionCount(),0);
    }
    void damengConnectionKeepsSslAndSshOptions() {
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::Dameng;
        profile.tls = false;
        quesail::QueryService service;
        ConnectionDialog dialog(profile, true, {}, service);
        dialog.show();
        auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
        QStringList labels;
        for (int i = 0; i < tabs->count(); ++i)
            labels << tabs->tabText(i);
        QCOMPARE(labels, QStringList({"常规","高级","SSL","SSH","备注"}));
        tabs->setCurrentIndex(labels.indexOf("SSL"));
        auto* tls = dialog.findChild<QCheckBox*>("connectionTls");
        auto* store = dialog.findChild<QLineEdit*>("connection_damengKeystoreDirectory");
        auto* password = dialog.findChild<QLineEdit*>("connection_damengKeystorePassword");
        QVERIFY(store && store->isVisible());
        QVERIFY(!store->isEnabled());
        QVERIFY(password && password->echoMode() == QLineEdit::Password);
        QVERIFY(!dialog.findChild<QComboBox*>("connection_sslVerification")->isVisible());
        tls->setChecked(true);
        QVERIFY(store->isEnabled());
        store->setText("/fixtures/client");
        password->setText("fixture-secret");
        dialog.findChild<QCheckBox*>("connection_saveDamengKeystorePassword")->setChecked(true);
        if (auto* ssh = dialog.findChild<QCheckBox*>("connection_useSsh")) {
            ssh->setChecked(true);
            QVERIFY(dialog.profile().ssh.enabled);
        }
        const auto configured = dialog.profile();
        QVERIFY(configured.tls);
        QCOMPARE(configured.ssl.damengKeystoreDirectory, "/fixtures/client");
        QCOMPARE(configured.ssl.damengKeystorePassword, "fixture-secret");
        QVERIFY(configured.ssl.saveDamengKeystorePassword);
        tls->setChecked(false);
        QVERIFY(!dialog.profile().ssl.saveDamengKeystorePassword);
    }

    void connectionWizardPreservesDraftsAndFiltersTypes() {
        class BackButtonWindowProbe : public QObject {
        public:
            bool opened = false;
            bool eventFilter(QObject* object, QEvent* event) override {
                if (event->type() == QEvent::Show && object->objectName() == "connectionBack") {
                    auto* button = qobject_cast<QPushButton*>(object);
                    opened |= button && button->isWindow();
                }
                return false;
            }
        } backButtonProbe;
        qApp->installEventFilter(&backButtonProbe);
        QTemporaryDir dir;quesail::ConnectionProfile p;p.database=quesail::test::sqliteFixture(dir.path());
        quesail::QueryService service;ConnectionDialog dialog(p,false,{},service,nullptr,true);dialog.show();
        QVERIFY(!dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
        auto* cardScroll = dialog.findChild<QScrollArea*>("connectionCardScroll");
        QVERIFY(cardScroll);
        const auto drivers = quesail::driverRegistry();
        const auto cards = cardScroll->widget()->findChildren<QToolButton *>();
        // OceanBase's two driver modes share one card.
        QCOMPARE(cards.size(), drivers.size() - 1);
        for (const auto &driver : drivers) {
            if (driver.id == quesail::DatabaseKind::OceanBaseOracle)
                continue;
            const auto cardId = "choose_" + quesail::databaseKindKey(driver.id);
            QVERIFY2(cardScroll->widget()->findChild<QToolButton *>(cardId),
                     qPrintable(cardId));
        }
        auto* typeCount = dialog.findChild<QLabel *>("connectionTypeCount");
        QVERIFY(typeCount);
        const auto totalLabel = QString("%1 个连接类型").arg(cards.size());
        QCOMPARE(typeCount->text(), totalLabel);
        auto* categories = dialog.findChild<QListWidget *>("connectionCategories");
        QVERIFY(categories);
        QCOMPARE(categories->currentRow(), 0);
        QCOMPARE(categories->item(0)->text(), QString("全部"));
        QSet<QString> categorized;
        for (int row = 1; row < categories->count(); ++row) {
            categories->setCurrentRow(row);
            bool hasCards = false;
            for (auto* card : cards) {
                if (!card->isVisible())
                    continue;
                hasCards = true;
                QVERIFY2(!categorized.contains(card->objectName()), qPrintable(card->objectName()));
                categorized.insert(card->objectName());
            }
            QVERIFY2(hasCards, qPrintable(categories->item(row)->text()));
        }
        QCOMPARE(categorized.size(), cards.size());
        categories->setCurrentRow(0);
        QCOMPARE(typeCount->text(), totalLabel);
        auto* scrollbar = cardScroll->verticalScrollBar();
        QVERIFY(scrollbar->isVisible());
        QVERIFY(scrollbar->isEnabled());
        QVERIFY(scrollbar->maximum() > 0);
        const auto viewportSize = cardScroll->viewport()->size();
        QVERIFY(cardScroll->widget()->minimumSizeHint().width() <= viewportSize.width());
        QVERIFY(!cardScroll->horizontalScrollBar()->isVisible());
        scrollbar->setValue(scrollbar->maximum());
        QCOMPARE(scrollbar->value(), scrollbar->maximum());
        scrollbar->setValue(scrollbar->minimum());
        auto* next=dialog.findChild<QPushButton*>("connectionNext");QVERIFY(!next->isEnabled());QTest::keyClick(&dialog,Qt::Key_Return);QVERIFY(dialog.isVisible());QCOMPARE(dialog.result(),0);
        auto* selectionIcon = dialog.findChild<QLabel*>("connectionTypeSelectionIcon");
        QVERIFY(selectionIcon && !selectionIcon->isVisible());
        QVERIFY(!next->icon().pixmap(next->iconSize(), QIcon::Disabled).isNull());
        if(!qEnvironmentVariableIsEmpty("QUESAIL_WIZARD_SCREENSHOT")){QApplication::processEvents();QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_WIZARD_SCREENSHOT")));}
        auto* search=dialog.findChild<QLineEdit*>("connectionTypeSearch");
        const auto domestic = categories->findItems("国产数据库", Qt::MatchExactly);
        QCOMPARE(domestic.size(), 1);
        categories->setCurrentItem(domestic.front());
        auto* domesticChoice = dialog.findChild<QToolButton *>("choose_opentenbase");
        QVERIFY(domesticChoice && domesticChoice->isVisible());
        QVERIFY(!dialog.findChild<QToolButton *>("choose_mysql")->isVisible());
        domesticChoice->setChecked(true);
        QVERIFY(next->isEnabled());
        QVERIFY(selectionIcon->isVisible());
        search->setText("Snowflake");
        QCOMPARE(categories->currentRow(), 0);
        QVERIFY(!next->isEnabled());
        QVERIFY(!selectionIcon->isVisible());
        QVERIFY(dialog.findChild<QToolButton *>("choose_snowflake")->isVisible());
        QCOMPARE(typeCount->text(), QString("显示 1 / %1 个连接类型").arg(cards.size()));
        const auto longName = quesail::databaseKindName(quesail::DatabaseKind::SpannerPostgres);
        search->setText(longName);
        auto* spanner = dialog.findChild<QToolButton *>("choose_spanner-postgresql");
        QVERIFY(spanner->isVisible());
        QCOMPARE(spanner->text(), longName);
        QCOMPARE(spanner->toolTip(), longName);
        search->clear();
        QCOMPARE(typeCount->text(), totalLabel);
        search->setText("postgres");
        QTRY_COMPARE(scrollbar->maximum(), 0);
        QVERIFY(!scrollbar->isEnabled());
        if (!scrollbar->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, scrollbar))
            QVERIFY(scrollbar->isVisible());
        QCOMPARE(cardScroll->viewport()->size(), viewportSize);
        auto* pg=dialog.findChild<QToolButton*>("choose_postgres");QVERIFY(pg->isVisible());QVERIFY(!dialog.findChild<QToolButton*>("choose_mysql")->isVisible());
        pg->setChecked(true);
        QVERIFY(next->isEnabled());
        QVERIFY(selectionIcon->isVisible());
        const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
        if (!preview.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-picker-selected.png")));
        }
        QVERIFY(!dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
        QTest::keyClick(&dialog, Qt::Key_Return);
        QVERIFY(dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
        QVERIFY(!backButtonProbe.opened);
        if(!qEnvironmentVariableIsEmpty("QUESAIL_PG_FORM_SCREENSHOT")){QApplication::processEvents();QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_PG_FORM_SCREENSHOT")));}QCOMPARE(dialog.profile().driver,quesail::DatabaseKind::PostgreSQL);QCOMPARE(dialog.profile().port,5432);QCOMPARE(dialog.profile().database,QString("postgres"));
        auto* host=dialog.findChild<QLineEdit*>("connectionHost");host->setText("draft-host");
        dialog.findChild<QLineEdit*>("connectionPassword")->setText("draft-only");
        dialog.findChild<QPushButton*>("connectionBack")->click();search->clear();
        QTRY_VERIFY(scrollbar->isEnabled() && scrollbar->maximum() > 0);
        QCOMPARE(cardScroll->viewport()->size(), viewportSize);
        dialog.findChild<QToolButton*>("choose_mysql")->click();next->click();QCOMPARE(dialog.profile().port,3306);QVERIFY(dialog.profile().password.isEmpty());QCOMPARE(dialog.profile().user,QString("root"));
        dialog.findChild<QPushButton*>("connectionBack")->click();
        search->setText("TiDB");
        auto* tidb=dialog.findChild<QToolButton*>("choose_tidb");
        QVERIFY(tidb && tidb->isVisible());
        tidb->click();next->click();
        QCOMPARE(dialog.profile().driver,quesail::DatabaseKind::TiDB);
        QCOMPARE(dialog.profile().port,4000);
        QVERIFY(dialog.profile().password.isEmpty());
        search->clear();
        dialog.findChild<QPushButton*>("connectionBack")->click();pg->click();next->click();QCOMPARE(host->text(),QString("draft-host"));QCOMPARE(dialog.profile().password,QString("draft-only"));
        QCOMPARE(service.sessionCount(),0);dialog.reject();QVERIFY(!QFileInfo::exists(dir.filePath("quesail.sqlite")));
    }
    void connectionPickerDoubleClickKeepsUnsupportedDatabasePageHidden() {
        using namespace quesail;
        QueryService service;
        ConnectionDialog dialog(ConnectionProfile{}, false, {}, service, nullptr, true);
        dialog.show();
        auto* search = dialog.findChild<QLineEdit*>("connectionTypeSearch");
        QVERIFY(search);
        search->setText("Neo4j");
        auto* neo4j = dialog.findChild<QToolButton*>("choose_neo4j");
        QVERIFY(neo4j && neo4j->isVisible());
        QTest::mouseDClick(neo4j, Qt::LeftButton, Qt::NoModifier, neo4j->rect().center());

        auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
        auto* initialDatabase = dialog.findChild<QLineEdit*>("initialDatabase");
        QVERIFY(tabs && tabs->isVisible() && initialDatabase);
        QCOMPARE(dialog.profile().driver, DatabaseKind::Neo4j);
        for (int index = 0; index < tabs->count(); ++index) {
            QVERIFY(tabs->tabText(index) != QString("数据库"));
            tabs->setCurrentIndex(index);
            QVERIFY(!initialDatabase->isVisible());
        }
        QCOMPARE(service.sessionCount(), 0);
        const auto preview = qEnvironmentVariable("QUESAIL_WORKSPACE_POLISH_PREVIEW_DIR");
        if (!preview.isEmpty()) {
            tabs->setCurrentIndex(1);
            QCoreApplication::processEvents();
            QVERIFY(dialog.grab().save(QDir(preview).filePath("neo4j-advanced.png")));
        }
    }
    void selectedConnectionLifecyclePreservesOtherConnectionsAndTabs() {
        QTemporaryDir dir;auto path=quesail::test::sqliteFixture(dir.path());quesail::ConnectionProfile a,b;a.id="owned-a";a.name="Owned A";a.database=path;b=a;b.id="owned-b";b.name="Owned B";
        quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({a,b});MainWindow window(withSqliteFixture(dir.path()));window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* itemA=tree->topLevelItem(1);auto* itemB=tree->topLevelItem(2);
        auto* open=window.findChild<QAction*>("menuOpenConnection");auto* close=window.findChild<QAction*>("menuCloseConnection");
        tree->setCurrentItem(itemA);QVERIFY(open->isEnabled());QVERIFY(!close->isEnabled());open->trigger();QTRY_VERIFY_WITH_TIMEOUT(itemA->data(0,Qt::UserRole+6).toBool(),3000);QTRY_COMPARE_WITH_TIMEOUT(itemA->childCount(),1,3000);
        tree->setCurrentItem(itemB);open->trigger();QTRY_VERIFY_WITH_TIMEOUT(itemB->data(0,Qt::UserRole+6).toBool(),3000);QTRY_COMPARE_WITH_TIMEOUT(itemB->childCount(),1,3000);auto* cachedB=itemB->child(0);
        tree->setCurrentItem(itemA);QVERIFY(!open->isEnabled());QVERIFY(close->isEnabled());
        QTimer::singleShot(30,&window,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->button(QMessageBox::Yes)->click();});close->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!itemA->data(0,Qt::UserRole+6).toBool(),3000);QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);QCOMPARE(itemA->childCount(),0);
        QTimer::singleShot(30,&window,[]{if(auto* input=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){input->setTextValue("Owned A renamed");input->accept();}});
        window.findChild<QAction*>("menuRenameConnection")->trigger();QCOMPARE(itemA->text(0),QString("Owned A renamed"));QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);
        tree->setCurrentItem(itemB);QTimer::singleShot(30,&window,[]{if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){dialog->findChild<QLineEdit*>("connectionName")->setText("Owned B edited");dialog->findChild<QPushButton*>("saveConnection")->click();}});
        window.findChild<QAction*>("menuEditConnection")->trigger();QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);QCOMPARE(itemB->text(0),QString("Owned B edited"));
        tree->setCurrentItem(itemA);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* tabs=window.findChild<QTabWidget*>("queryTabs");QCOMPARE(tabs->count(),2);
        QTimer::singleShot(30,&window,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->button(QMessageBox::Yes)->click();});window.findChild<QAction*>("menuDeleteConnection")->trigger();
        QCOMPARE(tabs->count(),1);QCOMPARE(store.load().size(),2);QVERIFY(QFileInfo::exists(path));QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);
        tree->setCurrentItem(cachedB);QVERIFY(!open->isEnabled());QVERIFY(!close->isEnabled());QVERIFY(!window.findChild<QAction*>("menuEditConnection")->isEnabled());
        if(!qEnvironmentVariableIsEmpty("QUESAIL_CONNECTION_SCREENSHOT")){ConnectionDialog preview(b,true,{},*window.findChild<quesail::QueryService*>(),&window);preview.show();QApplication::processEvents();QVERIFY(preview.grab().save(qEnvironmentVariable("QUESAIL_CONNECTION_SCREENSHOT")));}
    }
    void githubReleaseCheckUsesNumericVersionsAndIgnoresInvalidReleases_data() {
        QTest::addColumn<QByteArray>("response");
        QTest::addColumn<bool>("hasUpdate");
        QTest::addColumn<bool>("hasError");
        QTest::newRow("newer") << QByteArray(R"({"tag_name":"v0.53.100"})") << true << false;
        QTest::newRow("equal") << QByteArray(R"({"tag_name":"v0.53.93"})") << false << false;
        QTest::newRow("older") << QByteArray(R"({"tag_name":"v0.53.9"})") << false << false;
        QTest::newRow("preview") << QByteArray(R"({"tag_name":"v0.53.100","prerelease":true})") << false << true;
        QTest::newRow("invalid") << QByteArray(R"({"tag_name":"not-a-version"})") << false << true;
    }

    void githubReleaseCheckUsesNumericVersionsAndIgnoresInvalidReleases() {
        QFETCH(QByteArray, response);
        QFETCH(bool, hasUpdate);
        QFETCH(bool, hasError);
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        int requests = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                if (!socket->readAll().startsWith("GET "))
                    return;
                ++requests;
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                              QByteArray::number(response.size()) +
                              "\r\nConnection: close\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });

        ReleaseChecker checker("0.53.93", QUrl(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort())));
        std::optional<ReleaseCheckResult> result;
        connect(&checker, &ReleaseChecker::finished, this,
                [&](const ReleaseCheckResult &value) { result = value; });
        checker.check();
        checker.check();
        QVERIFY(!result.has_value());
        QTRY_VERIFY(result.has_value());
        QCOMPARE(requests, 1);
        QCOMPARE(!result->error.isEmpty(), hasError);
        QCOMPARE(!result->releasePage.isEmpty(), hasUpdate);
        if (hasUpdate)
            QCOMPARE(result->releasePage, QUrl("https://github.com/duhbbx/Quesail/releases/tag/v0.53.100"));
    }

    void githubReleasePageUsesHeadAndIgnoresOldApiCooldown() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto store = quesail::localStorePath(directory.path());
        quesail::LocalStore(store).putDocument("github-update-retry-after",
            QByteArray::number(QDateTime::currentSecsSinceEpoch() + 3600));
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray request;
        QByteArray location("https://github.com/duhbbx/Quesail/releases/tag/v0.59.10");
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n")) return;
                socket->write("HTTP/1.1 302 Found\r\nLocation: " + location +
                              "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
            });
        });
        const QUrl endpoint(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
        ReleaseChecker checker("0.59.9", endpoint, store, ReleaseChecker::Source::PublicPage);
        std::optional<ReleaseCheckResult> result;
        connect(&checker, &ReleaseChecker::finished, this, [&](const auto &value) { result = value; });
        checker.check();
        QTRY_VERIFY(result.has_value());
        QVERIFY(request.startsWith("HEAD /releases/latest "));
        QVERIFY(result->error.isEmpty());
        QCOMPARE(result->latestVersion, QString("0.59.10"));
        QCOMPARE(result->releasePage, QUrl(QString::fromLatin1(location)));

        request.clear();
        result.reset();
        location = "https://github.com/another/repository/releases/tag/v0.99.0";
        checker.check();
        QTRY_VERIFY(result.has_value());
        QVERIFY(!result->error.isEmpty());
        QVERIFY(result->releasePage.isEmpty());
    }

    void githubReleaseCheckHonorsCooldown_data() {
        QTest::addColumn<QByteArray>("status");
        QTest::addColumn<QByteArray>("headers");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("waitSeconds");
        QTest::newRow("primary") << QByteArray("403 Forbidden")
            << QByteArray("X-RateLimit-Remaining: 0\r\nX-RateLimit-Reset: %RESET%\r\n")
            << QByteArray("{}") << 300;
        QTest::newRow("retry-after") << QByteArray("429 Too Many Requests")
            << QByteArray("Retry-After: 120\r\n") << QByteArray("{}") << 120;
        QTest::newRow("secondary-without-headers") << QByteArray("403 Forbidden")
            << QByteArray() << QByteArray(R"({"message":"You have exceeded a secondary rate limit"})") << 60;
        QTest::newRow("unrelated-forbidden") << QByteArray("403 Forbidden")
            << QByteArray("X-RateLimit-Remaining: 34\r\n") << QByteArray(R"({"message":"Forbidden"})") << 0;
    }

    void githubReleaseCheckHonorsCooldown() {
        QFETCH(QByteArray, status);
        QFETCH(QByteArray, headers);
        QFETCH(QByteArray, body);
        QFETCH(int, waitSeconds);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto storePath = quesail::localStorePath(directory.path());
        const auto now = QDateTime::currentSecsSinceEpoch();
        headers.replace("%RESET%", QByteArray::number(now + 300));
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QUrl endpoint(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
        int requests = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto* socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                if (!socket->readAll().startsWith("GET "))
                    return;
                ++requests;
                socket->write("HTTP/1.1 " + status + "\r\n" + headers + "Content-Length: " +
                              QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });

        ReleaseChecker checker("0.54.99", endpoint, storePath);
        QString error;
        connect(&checker, &ReleaseChecker::finished, this,
                [&](const ReleaseCheckResult& result) { error = result.error; });
        checker.check();
        QTRY_VERIFY(!error.isEmpty());
        QCOMPARE(requests, 1);

        quesail::LocalStore store(storePath);
        const auto readCooldown = [&] { return store.document("github-update-retry-after"); };
        if (!waitSeconds) {
            QVERIFY(error.contains("HTTP 403"));
            QVERIFY(!readCooldown().has_value());
            return;
        }
        QVERIFY(error.contains("可在"));
        QTRY_VERIFY(readCooldown().has_value());
        const auto stored = readCooldown();
        const auto retryAt = stored->toLongLong();
        QVERIFY(retryAt >= now + waitSeconds);
        QVERIFY(retryAt <= QDateTime::currentSecsSinceEpoch() + waitSeconds);
        const auto limitMessage = error;
        error.clear();
        checker.check();
        QCOMPARE(error, limitMessage);
        QCOMPARE(requests, 1);

        ReleaseChecker restarted("0.54.99", endpoint, storePath);
        error.clear();
        connect(&restarted, &ReleaseChecker::finished, this,
                [&](const ReleaseCheckResult& result) { error = result.error; });
        restarted.check();
        QTRY_COMPARE(error, limitMessage);
        QCOMPARE(requests, 1);

        store.putDocument("github-update-retry-after", QByteArray::number(now - 1));
        ReleaseChecker expired("0.54.99", endpoint, storePath);
        connect(&expired, &ReleaseChecker::finished, this,
                [&](const ReleaseCheckResult& result) { error = result.error; });
        error.clear();
        expired.check();
        QTRY_VERIFY(!error.isEmpty());
        QCOMPARE(requests, 2);
    }

    void aboutDialogAndHelpMenuCopyTheSameSystemInfo() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *about = window.findChild<QAction *>("menuAboutQuesail");
        auto *copy = window.findChild<QAction *>("menuCopySystemInfo");
        QVERIFY(about && copy);
        auto *help = qobject_cast<QMenu *>(about->parent());
        QVERIFY(help);
        const auto actions = help->actions();
        QCOMPARE(actions.indexOf(copy), actions.indexOf(about) + 1);
        copy->trigger();
        const auto copied = QApplication::clipboard()->text();
        QVERIFY(copied.startsWith("Quesail Version: v"));
        QVERIFY(copied.contains("\nRuntime: Desktop\nOperating System: "));
        QVERIFY(copied.contains("\nArchitecture: "));

        QStringList visible;
        QString copiedFromDialog, feedback;
        bool savedScreenshot = true;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (dialog->objectName() == "aboutQuesailDialog") {
                for (const auto *name : {"aboutVersion", "aboutRuntime", "aboutOperatingSystem", "aboutArchitecture"})
                    if (auto *label = dialog->findChild<QLabel *>(name))
                        visible << label->text();
                if (const auto path = qEnvironmentVariable("QUESAIL_ABOUT_SCREENSHOT"); !path.isEmpty())
                    savedScreenshot = dialog->grab().save(path);
                if (auto *button = dialog->findChild<QToolButton *>("copyAboutSystemInfo")) button->click();
                copiedFromDialog = QApplication::clipboard()->text();
                if (auto *status = dialog->findChild<QLabel *>("aboutCopyStatus")) feedback = status->text();
            }
            dialog->accept();
        });
        about->trigger();
        QCOMPARE(visible.size(), 4);
        for (const auto &value : visible) QVERIFY(!value.isEmpty());
        QCOMPARE(copied, QString("Quesail Version: %1\nRuntime: %2\nOperating System: %3\nArchitecture: %4")
            .arg(visible[0], visible[1], visible[2], visible[3]));
        QCOMPARE(copiedFromDialog, copied);
        QCOMPARE(feedback, QString("已复制"));
        QVERIFY(savedScreenshot);
    }

    void startupLogOpensWithCurrentLaunchTimings() {
        QTemporaryDir directory;
        StartupTiming startup;
        startup.mark("launch_timing_regression");
        startup.mark("short_stage");
        MainWindow window(directory.path(), nullptr, &startup);
        window.show();
        window.findChild<QAction *>("menuStartupLog")->trigger();
        auto *log = window.findChild<QPlainTextEdit *>("startupLogText");
        QVERIFY(log && log->isVisible() && log->isReadOnly());
        QVERIFY(log->toPlainText().contains("launch_timing_regression"));
        QVERIFY(log->toPlainText().contains("elapsed_ms"));
        QVERIFY(log->toPlainText().contains("total_ms"));
        const QFontMetricsF metrics(log->document()->defaultFont());
        QCOMPARE(metrics.horizontalAdvance('i'), metrics.horizontalAdvance('W'));

        const auto columnPosition = [log](const QTextBlock &block, int offset) {
            QTextCursor cursor(block);
            cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::MoveAnchor, offset);
            return log->cursorRect(cursor).x();
        };
        const auto header = log->document()->findBlockByNumber(1);
        const auto firstStage = header.next();
        const auto secondStage = firstStage.next();
        const QRegularExpression rowPattern(QStringLiteral(R"(^\S+ +(\S+) +(\S+)$)"));
        const auto headings = rowPattern.match(header.text());
        const auto first = rowPattern.match(firstStage.text());
        const auto second = rowPattern.match(secondStage.text());
        QVERIFY(headings.hasMatch() && first.hasMatch() && second.hasMatch());
        for (auto column : {1, 2}) {
            const auto expected = columnPosition(header, int(headings.capturedStart(column)));
            QCOMPARE(columnPosition(firstStage, int(first.capturedStart(column))), expected);
            QCOMPARE(columnPosition(secondStage, int(second.capturedStart(column))), expected);
        }
    }

    void operationTimingsShowThreadTypeAndPersistOnShutdown() {
        QTemporaryDir directory;
        const auto previous =
            QByteArray("time_utc\tthread\toperation\telapsed_ms\n"
                       "2025-01-01T00:00:00.000Z\tworker\ter_export\t7841\n");
        const auto path = directory.filePath("operation-timing.log");
        {
            QFile logFile(path);
            QVERIFY(logFile.open(QIODevice::WriteOnly));
            QCOMPARE(logFile.write(previous), previous.size());
        }

        {
            OperationMonitor monitor(directory.path());
            monitor.start();
            MainWindow window(withSqliteFixture(directory.path()));
            window.show();
            quesail::recordOperationTiming(quesail::TimedOperation::UiEventLoopDelay, 281);
            std::unique_ptr<QThread> work(QThread::create([] {
                quesail::recordOperationTiming(quesail::TimedOperation::QueryExecute, 314);
            }));
            work->start();
            QVERIFY(work->wait(3000));
            QTRY_VERIFY(quesail::operationLogSnapshot().text.contains("er_export\t7841"));

            window.findChild<QAction *>("menuOperationLog")->trigger();
            auto *log = window.findChild<QPlainTextEdit *>("operationLogText");
            QVERIFY(log && log->isVisible() && log->isReadOnly());
            QVERIFY(log->toPlainText().contains(QRegularExpression("ui +ui_event_loop_delay +281")));
            QVERIFY(log->toPlainText().contains(QRegularExpression("worker +query_execute +314")));
            quesail::recordOperationTiming(quesail::TimedOperation::ApplyCatalog, 217);
            window.findChild<QPushButton *>("refreshOperationLog")->click();
            QVERIFY(log->toPlainText().contains(QRegularExpression("ui +apply_catalog +217")));
        }
        QFile logFile(path);
        QVERIFY(logFile.open(QIODevice::ReadOnly));
        const auto persisted = logFile.readAll();
        QVERIFY(persisted.startsWith(previous));
        QVERIFY(persisted.contains("\tworker\tquery_execute\t314\n"));
        QVERIFY(persisted.contains("\tui\tapply_catalog\t217\n"));
    }

    void newConnectionEntriesWorkFromAnyNavigationSelection() {
        QTemporaryDir directory;
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        auto *quickEntry = window.findChild<QToolButton *>("addConnection");
        auto *menuEntry = window.findChild<QAction *>("menuNewConnection");
        QVERIFY(quickEntry->isEnabled());

        auto *connection = tree->topLevelItem(0);
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        auto *database = connection->child(0);
        database->setExpanded(true);
        QTRY_VERIFY(database->childCount() > 0);
        auto *tables = database->child(0);
        tables->setExpanded(true);
        QTRY_VERIFY(tables->childCount() > 0);
        auto *table = tables->child(0);
        for (auto *item : {connection, database, tables, table}) {
            tree->setCurrentItem(item);
            QVERIFY(quickEntry->isEnabled());
            QVERIFY(menuEntry->isEnabled());
        }

        const auto opensConnectionWizard = [&](auto open) {
            bool dialogOpened = false;
            QTimer dismiss;
            dismiss.setSingleShot(true);
            connect(&dismiss, &QTimer::timeout, &window, [&] {
                if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                    dialogOpened = dialog->findChild<QPushButton *>("connectionNext") != nullptr;
                    dialog->reject();
                }
            });
            dismiss.start(30);
            open();
            return dialogOpened;
        };
        QVERIFY(opensConnectionWizard([&] { QTest::mouseClick(quickEntry, Qt::LeftButton); }));
        QVERIFY(opensConnectionWizard([&] { menuEntry->trigger(); }));

        tree->clearSelection();
        QCOMPARE(tree->currentItem(), table);
        QVERIFY(tree->selectedItems().isEmpty());
        QVERIFY(quickEntry->isEnabled());
        QVERIFY(menuEntry->isEnabled());
        QVERIFY(opensConnectionWizard([&] { QTest::mouseClick(quickEntry, Qt::LeftButton); }));
    }

    void saveConnectionThroughDialog() {
        QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
        bool filled = false;
        QTimer::singleShot(50, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* next=dialog->findChild<QPushButton*>("connectionNext");
            if(!next || next->isEnabled()){dialog->reject();return;}
            dialog->findChild<QToolButton*>("choose_mysql")->click();next->click();
            auto* versions=dialog->findChild<QComboBox*>("versionSelect");
            if(!versions || versions->count()!=5){dialog->reject();return;}
            dialog->findChild<QPushButton*>("connectionBack")->click();
            dialog->findChild<QToolButton*>("choose_sqlite")->click();next->click();
            if(versions->count()!=2){dialog->reject();return;}
            auto* name = dialog->findChild<QLineEdit*>("connectionName");
            auto* database = dialog->findChild<QLineEdit*>("databasePath");
            auto* save = dialog->findChild<QPushButton*>("saveConnection");
            if (!name || !database || !save) { dialog->reject(); return; }
            name->setText("Local test connection"); database->setText(directory.filePath("sqlite-fixture.db")); filled = true;
            QTest::mouseClick(save, Qt::LeftButton);
        });
        QTest::mouseClick(window.findChild<QToolButton*>("addConnection"), Qt::LeftButton);
        QVERIFY(filled);
        auto* tree = window.findChild<QTreeWidget*>("connectionTree"); QCOMPARE(tree->topLevelItemCount(), 2);
        quesail::ProfileStore store(directory.filePath("quesail.sqlite")); QCOMPARE(store.load().size(), 2);
    }
    void connectionArchiveMenuExportsAndImportsEncryptedProfiles() {
        using namespace quesail;
        QTemporaryDir sourceDirectory, destinationDirectory;
        QVERIFY(sourceDirectory.isValid() && destinationDirectory.isValid());
        const auto file = sourceDirectory.filePath("transfer.ndconn");
        const auto passphrase = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ConnectionProfile original;
        original.id = "transfer-source";
        original.name = "Transfer connection";
        original.groupId = "transfer-group";
        original.driver = DatabaseKind::MySQL;
        original.host = "db.example.invalid";
        original.user = "transfer-user";
        original.password = QUuid::createUuid().toString(QUuid::WithoutBraces);
        original.savePassword = original.secretsLoaded = true;
        original.credentialSource = CredentialSource::LocalEncrypted;
        const auto sourcePath = localStorePath(sourceDirectory.path());
        ProfileStore(sourcePath).saveWorkspace({{original}, {{original.groupId, "Transfer group"}}});
        MainWindow source(withSqliteFixture(sourceDirectory.path()));
        source.show();

        bool includeWasOptional = false;
        const auto driveTransfer = [&](MainWindow& window, const char* action) {
            auto* command = window.findChild<QAction*>(action);
            QVERIFY(command);
            QTimer reply;
            int attempts = 0;
            connect(&reply, &QTimer::timeout, &window, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                if (++attempts >= 120) { dialog->reject(); return; }
                if (dialog->objectName() == "exportConnectionsDialog") {
                    auto* include = dialog->findChild<QCheckBox*>("includeConnectionPasswords");
                    includeWasOptional = include && !include->isChecked();
                    include->setChecked(true);
                    dialog->findChild<QLineEdit*>("connectionArchivePassword")->setText(passphrase);
                    dialog->findChild<QLineEdit*>("confirmConnectionArchivePassword")->setText(passphrase);
                    dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
                } else if (auto* picker = qobject_cast<QFileDialog*>(dialog)) {
                    if (auto* name = picker->findChild<QLineEdit*>("fileNameEdit")) {
                        name->setText(file);
                        QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                    }
                } else if (auto* input = qobject_cast<QInputDialog*>(dialog)) {
                    input->setTextValue(passphrase);
                    input->accept();
                } else if (auto* error = qobject_cast<quesail::ui::MessageDialog*>(dialog)) {
                    error->reject();
                }
            });
            reply.start(20);
            command->trigger();
        };
        driveTransfer(source, "menuExportConnections");
        QVERIFY(includeWasOptional);
        QVERIFY(QFileInfo::exists(file));

        MainWindow destination(withSqliteFixture(destinationDirectory.path()));
        destination.show();
        driveTransfer(destination, "menuImportConnections");
        auto workspace = ProfileStore(localStorePath(destinationDirectory.path())).loadWorkspace();
        const auto restored = std::find_if(workspace.connections.begin(), workspace.connections.end(),
            [&](const auto& profile) { return profile.name == original.name; });
        QVERIFY(restored != workspace.connections.end());
        QVERIFY(restored->id != original.id);
        loadConnectionSecrets(*restored);
        QCOMPARE(restored->password, original.password);
        auto* tree = destination.findChild<QTreeWidget*>("connectionTree");
        const auto groups = tree->findItems("Transfer group", Qt::MatchExactly, 0);
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups.front()->childCount(), 1);
        QCOMPARE(groups.front()->child(0)->text(0), original.name);
    }
    void connectionControllerDuplicatesWithoutReusingRuntimeCredentials() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = localStorePath(directory.path());
        ProfileStore store(path);
        QueryService service;
        QWidget owner;
        ConnectionProfile original;
        original.id = "owned-original";
        original.name = "Owned MySQL";
        original.driver = DatabaseKind::MySQL;
        original.user = "owned_user";
        original.port = 3306;
        original.password = "runtime-fixture-only";
        ConnectionProfile existingCopy = original;
        existingCopy.id = "owned-copy";
        existingCopy.name += " 副本";
        QVector<ConnectionProfile> profiles{original, existingCopy};
        bool workspaceEditRequested = false;
        ConnectionController controller(service, store, profiles, path,
            {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
             [&](const QString &) { workspaceEditRequested = true; return false; }},
            &owner);
        QSignalSpy saved(&controller, &ConnectionController::connectionSaved);
        bool sanitized = false;
        QTimer::singleShot(30, &owner, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *name = dialog->findChild<QLineEdit *>("connectionName");
            auto *password = dialog->findChild<QLineEdit *>("connectionPassword");
            auto *save = dialog->findChild<QPushButton *>("saveConnection");
            if (!name || !password || !save) { dialog->reject(); return; }
            sanitized = name->text() == "Owned MySQL 副本 2" && password->text().isEmpty();
            if (sanitized)
                save->click();
            QTimer::singleShot(0, dialog, &QDialog::reject);
        });
        controller.duplicate(original.id);
        QVERIFY(sanitized);
        QVERIFY(!workspaceEditRequested);
        QCOMPARE(saved.count(), 1);
        const auto persisted = store.load();
        QCOMPARE(persisted.size(), 3);
        QVERIFY(persisted.back().id != original.id);
        QCOMPARE(persisted.back().name, QString("Owned MySQL 副本 2"));
        QVERIFY(persisted.back().password.isEmpty());
        QCOMPARE(service.sessionCount(), 0);
    }

    void existingConnectionsCanBeEditedWithoutSavingPassword() {
        QTemporaryDir dir;quesail::ConnectionProfile p;p.id="edit-owned";p.name="Before";p.database=quesail::test::sqliteFixture(dir.path());quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({p});MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");tree->setCurrentItem(tree->topLevelItem(1));auto* edit=window.findChild<QAction*>("menuEditConnection");QVERIFY(edit->isEnabled());bool filled=false;
        QTimer::singleShot(30,&window,[&]{auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;auto* name=dialog->findChild<QLineEdit*>("connectionName");auto* password=dialog->findChild<QLineEdit*>("connectionPassword");if(!name || !password){dialog->reject();return;}QCOMPARE(name->text(),QString("Before"));name->setText("After");password->setText("never-save-test-password");filled=true;dialog->findChild<QPushButton*>("saveConnection")->click();});edit->trigger();QVERIFY(filled);auto saved=store.load();QCOMPARE(saved.size(),2);auto it=std::find_if(saved.begin(),saved.end(),[](auto x){return x.id=="edit-owned";});QVERIFY(it!=saved.end());QCOMPARE(it->name,QString("After"));QVERIFY(it->password.isEmpty());
    }
};
QTEST_MAIN(UiTest)
#include "ui_test.moc"
