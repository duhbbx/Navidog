#include "quesail/kyuubi_backend.hpp"
#include "namespace_dialog.hpp"
#include "quesail/package_design.hpp"
#include "main_window.hpp"
#include "connection_controller.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "query_session_controller.hpp"
#include "database_job.hpp"
#include "database_action_form.hpp"
#include "dictionary_wizard.hpp"
#include "workspace_pane.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/local_store.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/vector_service.hpp"

#include <QButtonGroup>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QMimeData>
#include <QPalette>
#include <QRegularExpression>
#include <QShowEvent>
#include <QSplitter>
#include "message_dialog.hpp"
#include <QScrollArea>
#include <QStandardItemModel>
#include <QStringListModel>
#include "search_highlights.hpp"
#include <QTextEdit>
#include <QScrollBar>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <limits>
#include <optional>

namespace {
using namespace quesail;
using K = DatabaseKind;
QString siteName(const ConnectionProfile& profile, const CatalogNode& node) {
    if (profile.driver == K::SQLite) return profile.name;
    if (!node.schema.isEmpty()) return node.schema;
    return node.database;
}

QString relationName(const CatalogNode& node) {
    if (node.kind=="etcdKey" || node.kind=="etcdDirectory" || node.kind=="zooNode" || node.kind=="consulKey" || node.kind=="nacosConfig" || node.kind=="nacosNamespace") return node.name;
    if (node.kind == "column") {
        const auto prefix = node.schema.isEmpty() || node.schema == "main" ? QString{} : node.schema + ".";
        return prefix + node.object + "." + node.name;
    }
    if (node.kind == "schema" || node.kind == "database" || node.schema.isEmpty() || node.schema == "main")
        return node.object;
    return node.schema + "." + node.object;
}

QString searchObjectKind(const QString& kind) {
    static const QHash<QString, QString> labels{
        {"table", "表"}, {"view", "视图"}, {"column", "字段"}, {"materializedView", "物化视图"}, {"function", "函数"},
        {"procedure", "存储过程"}, {"database", "数据库"}, {"schema", "Schema"}, {"index", "索引"},
        {"constraint", "约束"}, {"sequence", "序列"}, {"trigger", "触发器"}, {"event", "事件"}, {"type", "类型"},
        {"synonym", "同义词"}, {"package", "包"}, {"redisKey", "键"}, {"etcdKey","键"},
        {"etcdDirectory","目录"}, {"zooNode","节点"}, {"consulKey","键"}, {"nacosConfig","配置"}, {"nacosNamespace","命名空间"}, {"mongoCollection", "集合"},
        {"vectorDatabase", "数据库"}, {"vectorCollection", "集合"}, {"vectorField", "字段"},
        {"vectorIndex", "索引"}, {"vectorPartition", "分区"}, {"vectorAlias", "别名"}, {"vectorTenant","租户"},
        {"vectorPropertyIndex","属性索引"}};
    return labels.value(kind, kind);
}

class ConsoleInput final : public SqlEditor {
public:
    using SqlEditor::SqlEditor;
    static constexpr int limit = 1024 * 1024;
    std::function<void()> submit;
    std::function<void(int)> browseHistory;
    std::function<void(const QString&)> inputRejected;
    int maxLines = DatabaseConsoleSettings{}.inputLines;

    bool withinLineLimit() const { return document()->blockCount() <= maxLines; }

protected:
    void keyPressEvent(QKeyEvent* event) override {
        if (handleCompletionKey(event)) return;
        const int key = event->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            if (event->modifiers().testFlag(Qt::ShiftModifier)) {
                if (allowInsertion("\n")) insertPlainText("\n");
            } else if (submit) {
                submit();
            }
            return;
        }
        if (event->modifiers() == Qt::NoModifier && browseHistory) {
            const auto cursor = textCursor();
            if ((key == Qt::Key_Up && cursor.blockNumber() == 0) ||
                (key == Qt::Key_Down && cursor.block() == document()->lastBlock())) {
                browseHistory(key == Qt::Key_Up ? -1 : 1);
                return;
            }
        }
        SqlEditor::keyPressEvent(event);
    }

    void insertFromMimeData(const QMimeData* source) override {
        if (!source->hasText()) return;
        auto text = source->text();
        text.replace(QChar::LineSeparator, QChar('\n'));
        if (allowInsertion(text)) insertPlainText(text);
    }

private:
    bool allowInsertion(const QString &text) const {
        const auto cursor = textCursor();
        const auto length = document()->characterCount() - 1 - (cursor.selectionEnd() - cursor.selectionStart());
        if (text.size() > limit - length) {
            if (inputRejected) inputRejected("命令过长，请分段输入。");
            return false;
        }
        const auto breaks = text.count('\n') + text.count('\r') - text.count("\r\n") +
            text.count(QChar::ParagraphSeparator);
        if (!breaks) return true;
        const int replaced = document()->findBlock(cursor.selectionEnd()).blockNumber() -
            document()->findBlock(cursor.selectionStart()).blockNumber();
        const int lines = document()->blockCount();
        if (lines + breaks - replaced <= qMax(lines, maxLines)) return true;
        if (inputRejected) inputRejected(QString("单条命令最多 %1 行。").arg(maxLines));
        return false;
    }
};

class ConsoleOutput final : public QTextEdit {
public:
    std::function<void()> copied;

    void appendResult(const QueryResult &result, int rowLimit) {
        constexpr int tableBudget = 256 * 1024;
        constexpr int columnLimit = 256;
        constexpr int cellLimit = 300;
        const QString separator = "\t|\t";
        const int columns = qMin(int(result.columns.size()), columnLimit);
        bool truncated = result.truncated || result.cellTruncated || result.columns.size() > columns;
        const auto displayText = [&](QString value) {
            if (value.size() > cellLimit) {
                int length = cellLimit;
                if (value.at(length - 1).isHighSurrogate()) --length;
                value = value.left(length) + QChar(0x2026);
                truncated = true;
            }
            value.replace('\n', "\\n").replace('\r', "\\r").replace('\t', "\\t")
                .replace(QChar::LineSeparator, "\\n").replace(QChar::ParagraphSeparator, "\\n");
            return value;
        };
        QStringList header;
        for (int column = 0; column < columns; ++column) header << displayText(result.columns.at(column));
        QStringList lines{header.join(separator)};
        int size = int(lines.first().size());
        int shown = 0;
        for (const auto &row : result.rows) {
            if (shown >= rowLimit) break;
            QStringList fields;
            for (int column = 0; column < columns; ++column) {
                const auto field = row.value(column);
                fields << displayText(field.isNull() ? QString("NULL") : field.toString());
            }
            auto line = fields.join(separator);
            if (size + line.size() + 1 > tableBudget) break;
            size += int(line.size()) + 1;
            lines << std::move(line);
            ++shown;
        }
        appendColoredLogText(*this, QString("结果 · %1 行").arg(shown), QColor("#285c87"));
        const bool follow = verticalScrollBar()->value() == verticalScrollBar()->maximum();
        appendPlainLogText(*this, lines.join('\n'));
        if (columns > 1) {
            auto block = document()->findBlockByNumber(qMax(0, document()->blockCount() - int(lines.size())));
            const auto group = std::make_shared<const QStringList>(header);
            const auto first = block;
            for (; block.isValid(); block = block.next()) block.setUserData(new TableRow(group));
            layoutTable(first, block, *group);
        }
        if (truncated || shown < result.rows.size())
            appendColoredLogText(*this, "结果预览已截断。", QColor("#8a571d"));
        trimLog();
        if (follow) verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    }

    void updateTableLayout() {
        for (auto block = document()->begin(); block.isValid();) {
            const auto *row = dynamic_cast<const TableRow*>(block.userData());
            if (!row) {
                block = block.next();
                continue;
            }
            const auto first = block;
            const auto group = row->header;
            do {
                block = block.next();
                row = block.isValid() ? dynamic_cast<const TableRow*>(block.userData()) : nullptr;
            } while (row && row->header == group);
            layoutTable(first, block, *group);
        }
    }

    void trimLog() {
        constexpr int budget = 1024 * 1024;
        if (document()->characterCount() <= budget) return;
        const auto keep = document()->findBlock(document()->characterCount() - budget).next();
        if (!keep.isValid()) return;
        QTextCursor cursor(document());
        cursor.setPosition(keep.position(), QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
    }

protected:
    void contextMenuEvent(QContextMenuEvent* event) override {
        const auto cursor = event->reason() == QContextMenuEvent::Keyboard
            ? textCursor() : cursorForPosition(event->pos());
        const auto text = logCopyTextAt(cursor.block());
        std::unique_ptr<QMenu> menu(createStandardContextMenu(event->pos()));
        ui::setTextMenuIcons(*menu);
        if (!text.isEmpty()) {
            auto* action = new QAction("复制完整记录", menu.get());
            ui::setActionIcon(action, ui::QuickActionIcon::Copy);
            connect(action, &QAction::triggered, this, [this, text] {
                QGuiApplication::clipboard()->setText(text);
                if (copied) copied();
            });
            menu->insertAction(menu->actions().value(0), action);
        }
        menu->exec(event->globalPos());
    }

private:
    struct TableRow : QTextBlockUserData {
        explicit TableRow(std::shared_ptr<const QStringList> value) : header(std::move(value)) {}
        std::shared_ptr<const QStringList> header;
    };

    void layoutTable(const QTextBlock &first, const QTextBlock &end, const QStringList &header) {
        if (!first.isValid()) return;
        const QFontMetricsF metrics(font());
        const auto width = [&](const QString &text) {
            // Query results can mix scripts whose fallback glyphs have different widths.
            return qMax(metrics.horizontalAdvance(text), metrics.boundingRect(text).right());
        };
        const int columns = int(header.size());
        QVector<qreal> widths;
        widths.reserve(columns);
        for (const auto &field : header) widths << width(field);
        for (auto block = first; block.isValid() && block != end; block = block.next()) {
            const auto fields = block.text().split("\t|\t");
            for (int i = 0; i < columns && i < fields.size(); ++i)
                widths[i] = qMax(widths.at(i), width(fields.at(i)));
        }
        const auto padding = qMax(qreal(4), metrics.horizontalAdvance(QChar(' ')));
        QList<QTextOption::Tab> tabs;
        qreal position = 0;
        for (int column = 0; column + 1 < columns; ++column) {
            position += widths.at(column) + padding;
            tabs << QTextOption::Tab(position, QTextOption::LeftTab);
            position += width(QStringLiteral("|")) + padding;
            tabs << QTextOption::Tab(position, QTextOption::LeftTab);
        }
        QTextCursor cursor(document());
        cursor.beginEditBlock();
        for (auto block = first; block.isValid() && block != end; block = block.next()) {
            auto format = block.blockFormat();
            format.setTabPositions(tabs);
            format.setLayoutDirection(Qt::LeftToRight);
            cursor.setPosition(block.position());
            cursor.setBlockFormat(format);
        }
        cursor.endEditBlock();
    }
};

class DatabaseConsole final : public WorkspacePane {
public:
    QString session = QUuid::createUuid().toString(QUuid::Id128);
    TransactionState transactionState = TransactionState::Idle;
    bool sessionContextChanged = false;
    QString schema;
    std::function<void(const QString&)> execute;
    std::function<void()> stop;

    DatabaseConsole(const ConnectionProfile& profile, const CatalogNode& node)
        : driver_(profile.driver), versions_(compilerServerVersions(profile)) {
        profileId = profile.id;
        database = node.database;
        if (node.kind == "schema") schema = node.schema;
        if (profile.driver == DatabaseKind::SQLite && schema.isEmpty()) schema = "main";
        initialDatabase_ = metadataDatabase(profile, database);
        setObjectName("databaseConsole");
        setStyleSheet(R"(
            QWidget#databaseConsole { background:#f1f6fa; }
            QFrame#databaseConsoleTranscript, QFrame#databaseConsoleCommand {
                background:#ffffff; border:1px solid #d5e2ed; border-radius:8px;
            }
            QTextEdit#databaseConsoleOutput, QPlainTextEdit#databaseConsoleInput {
                background:#ffffff; border:0; padding:2px;
            }
            QLabel#databaseConsoleContext { color:#225880; font-weight:600; }
            QLabel#databaseConsoleHint { color:#5d7285; }
            QSplitter#databaseConsoleSplit::handle:vertical { background:#dce7f0; border-radius:3px; }
            QSplitter#databaseConsoleSplit::handle:vertical:hover { background:#a9c4dc; }
        )");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(12, 8, 12, 10);
        layout->setSpacing(8);
        auto *tools = new QHBoxLayout;
        const auto scope = siteName(profile, node);
        const auto context = scope.isEmpty() || scope == profile.name ? profile.name : profile.name + " · " + scope;
        tools->addWidget(ui::connectionForm::iconHeading("terminal", context, "databaseConsoleContext"));
        tools->addStretch();
        copySql_ = new ui::Button("复制 SQL", "copyDatabaseConsoleSql", ui::QuickActionIcon::Copy);
        copyError_ = new ui::Button("复制错误", "copyDatabaseConsoleError", ui::QuickActionIcon::Copy);
        copySql_->setToolTip("复制最近执行的完整命令");
        copyError_->setToolTip("复制最近一条错误的原始文本");
        copySql_->setEnabled(false);
        copyError_->setEnabled(false);
        auto *clear = new ui::Button("清空输出", "clearDatabaseConsoleOutput", ui::QuickActionIcon::Erase);
        stop_ = new ui::Button("停止", "stopDatabaseConsole", ui::QuickActionIcon::Stop);
        stop_->setEnabled(false);
        tools->addWidget(copySql_);
        tools->addWidget(copyError_);
        tools->addWidget(clear);
        tools->addWidget(stop_);
        layout->addLayout(tools);
        auto *split = new QSplitter(Qt::Vertical, this);
        split->setObjectName("databaseConsoleSplit");
        split->setChildrenCollapsible(false);
        split->setHandleWidth(8);
        auto *transcript = new QFrame;
        transcript->setObjectName("databaseConsoleTranscript");
        auto *transcriptLayout = new QVBoxLayout(transcript);
        transcriptLayout->setContentsMargins(9, 7, 9, 7);
        output_ = new ConsoleOutput;
        output_->setObjectName("databaseConsoleOutput");
        output_->setAccessibleName("命令输出");
        output_->setPlaceholderText("执行的命令、查询结果和错误会显示在这里。");
        installSqlTextAppearance(*output_);
        output_->setReadOnly(true);
        output_->setAcceptRichText(false);
        output_->setLineWrapMode(QTextEdit::NoWrap);
        output_->setMinimumHeight(160);
        transcriptLayout->addWidget(output_);
        split->addWidget(transcript);
        auto *command = new QFrame;
        command->setObjectName("databaseConsoleCommand");
        auto *inputRow = new QHBoxLayout(command);
        inputRow->setContentsMargins(9, 5, 9, 5);
        input_ = new ConsoleInput(command, this);
        input_->setObjectName("databaseConsoleInput");
        input_->setAccessibleName("命令输入");
        input_->setDatabaseContext(profile, database, schema);
        input_->setPlaceholderText("输入命令");
        input_->setMinimumHeight(48);
        input_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        inputRow->addWidget(input_, 1);
        split->addWidget(command);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 0);
        split->setSizes({500, 74});
        layout->addWidget(split, 1);
        auto *footer = new QHBoxLayout;
        auto *hint = new QLabel("回车执行 · Shift+回车换行 · Ctrl+空格补全 · ↑↓浏览历史");
        hint->setObjectName("databaseConsoleHint");
        footer->addWidget(hint, 1);
        status_ = new QLabel("就绪");
        status_->setObjectName("databaseConsoleStatus");
        footer->addWidget(status_);
        layout->addLayout(footer);
        output_->copied = [this] { status_->setText("已复制完整记录"); };
        connect(copySql_, &QToolButton::clicked, this, [this] {
            if (history_.isEmpty()) return;
            QGuiApplication::clipboard()->setText(*history_.last());
            status_->setText("已复制 SQL");
        });
        connect(copyError_, &QToolButton::clicked, this, [this] {
            if (errors_.isEmpty()) return;
            QGuiApplication::clipboard()->setText(*errors_.last());
            status_->setText("已复制错误");
        });
        connect(clear, &QToolButton::clicked, this, [this] {
            output_->clear();
            errors_.clear();
            copyError_->setEnabled(false);
        });
        connect(stop_, &QToolButton::clicked, this, [this] { if (stop) stop(); });
        input_->inputRejected = [this](const QString &message) { status_->setText(message); };
        input_->submit = [this] {
            const auto sql = input_->toPlainText().trimmed();
            if (sql.isEmpty() || !execute) return;
            if (sql.size() > ConsoleInput::limit) {
                status_->setText("命令过长，请分段执行。");
                return;
            }
            if (!input_->withinLineLimit()) {
                status_->setText(QString("单条命令最多 %1 行。").arg(input_->maxLines));
                return;
            }
            input_->setEnabled(false);
            stop_->setEnabled(true);
            status_->setText("正在执行…");
            execute(sql);
        };
        input_->browseHistory = [this](int step) {
            const int next = qBound(0, historyIndex_ + step, int(history_.size()));
            if (next == historyIndex_) return;
            if (step < 0 && historyIndex_ == history_.size())
                historyDraft_ = input_->toPlainText();
            historyIndex_ = next;
            input_->setPlainText(historyIndex_ == history_.size() ? historyDraft_ : *history_.at(historyIndex_));
            input_->moveCursor(QTextCursor::End);
        };
    }

    void applySettings(const ApplicationSettings &settings) {
        const auto &console = settings.databaseConsole;
        input_->maxLines = console.inputLines;
        resultRows_ = console.resultRows;
        input_->applyPreferences(console.inputFontSize, settings.editorIndentWidth, settings.editorWordWrap,
                                 settings.editorCompletion, settings.completionMinPrefix);
        setSqlTextAppearance(*input_, settings.editorFontFamily, console.inputFontSize, settings.editorIndentWidth);
        const auto oldOutputFont = output_->font();
        setSqlTextAppearance(*output_, settings.editorFontFamily, console.outputFontSize, settings.editorIndentWidth);
        output_->document()->setMaximumBlockCount(console.retainedLines);
        if (oldOutputFont != output_->font()) output_->updateTableLayout();
    }

    int resultRowLimit() const { return resultRows_; }

    void submitted(const QString& sql) {
        history_.push_back(std::make_shared<const QString>(sql));
        historyCharacters_ += int(sql.size());
        while (history_.size() > 100 || historyCharacters_ > 2 * 1024 * 1024) {
            historyCharacters_ -= int(history_.front()->size());
            history_.removeFirst();
        }
        appendSqlToLog(*output_, queryTraceText(sql), driver_, history_.last());
        output_->trimLog();
        copySql_->setEnabled(true);
        historyIndex_ = history_.size();
        historyDraft_.clear();
        input_->clear();
    }
    void previewSubmitted(ImpactQueryKind kind, const QString& command) {
        appendColoredLogText(*output_, kind == ImpactQueryKind::MatchingRows
            ? "执行前预查 · 匹配行数" : "执行前预查 · 目标总行数", QColor("#536f89"));
        appendSqlToLog(*output_, command, driver_);
        output_->trimLog();
    }

    void ready(const QString& status = "就绪") {
        input_->setEnabled(true);
        stop_->setEnabled(false);
        status_->setText(status);
        if (isVisible()) input_->setFocus();
    }

    void showError(const QString& error) {
        constexpr int maxError = 64 * 1024;
        const auto text = error.size() <= maxError ? error : error.left(maxError) + "\n〔错误内容已截断〕";
        if (errors_.size() == 32) errors_.removeFirst();
        errors_.push_back(std::make_shared<const QString>(text));
        appendColoredLogText(*output_, "执行失败\n" + text, QColor("#a33231"), errors_.last());
        output_->trimLog();
        copyError_->setEnabled(true);
        ready("执行失败");
    }

    void accept(const QueryOutcome& outcome) {
        transactionState = outcome.transactionState;
        if (outcome.sessionClosed) {
            completionDatabase_.clear();
            completionSessionLocal_ = false;
            sessionContextChanged = false;
            input_->setDiagnosticContext(driver_, initialDatabase_, schema, false, versions_);
        } else {
            sessionContextChanged |= outcome.sessionContextChanged;
            if (!outcome.sessionDatabase.isEmpty()) {
                completionDatabase_ = outcome.sessionDatabase;
                input_->setDiagnosticContext(driver_, completionDatabase_, {}, false, versions_);
            } else if (outcome.sessionContextChanged) {
                completionSessionLocal_ = true;
            }
        }
        for (const auto &result : outcome.results)
            if (!result.columns.isEmpty()) output_->appendResult(result, resultRows_);
        if (!outcome.result.cancelled && !outcome.result.error.isEmpty()) {
            showError(outcome.result.error);
            return;
        }
        const auto report = outcome.result.cancelled ? QString("已停止") : QString("完成 · %1 ms · 影响行数 %2")
                                .arg(outcome.result.elapsedMs).arg(outcome.result.affectedRows);
        appendColoredLogText(*output_, report, QColor(outcome.result.cancelled ? "#8a571d" : "#247867"));
        output_->trimLog();
        ready(outcome.result.cancelled ? "已停止" : "完成");
    }

    QJsonObject sessionState() const override {
        return {{"kind","databaseConsole"},{"profileId",profileId},{"database",database},{"schema",schema}};
    }

    MetadataEditor metadataEditor() const override {
        const bool transactionLocal = transactionState == TransactionState::Active ||
            transactionState == TransactionState::Failed || transactionState == TransactionState::Unknown;
        return {input_, completionDatabase_.isEmpty() ? schema : QString{},
                completionSessionLocal_ || transactionLocal, completionDatabase_};
    }

private:
    DatabaseKind driver_;
    quesail::sql::compiler::ServerVersionOptions versions_;
    QString initialDatabase_, completionDatabase_;
    bool completionSessionLocal_ = false;
    int resultRows_ = DatabaseConsoleSettings{}.resultRows;
    QList<std::shared_ptr<const QString>> history_, errors_;
    QString historyDraft_;
    int historyCharacters_ = 0;
    int historyIndex_ = 0;
    ConsoleOutput *output_;
    ConsoleInput *input_;
    ui::Button *stop_, *copySql_, *copyError_;
    QLabel *status_;
};

QVBoxLayout* searchOptionGroup(QWidget* group, const QString& title) {
    group->setProperty("searchOptionGroup", true);
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 12, 0, 4);
    layout->setSpacing(8);
    auto* heading = new QLabel(title, group);
    heading->setProperty("searchOptionTitle", true);
    layout->addWidget(heading);
    group->setAccessibleName(title);
    return layout;
}

class SearchChoices final : public QWidget {
public:
    SearchChoices(const QString& key, const QString& title, int columns, bool allowSelectAll = false,
                  const QHash<QString, QString>& warnings = {})
        : grid_(new QGridLayout), columns_(columns), warnings_(warnings) {
        setObjectName(key);
        auto* layout = searchOptionGroup(this, title);
        if (allowSelectAll) {
            auto* header = new QHBoxLayout;
            auto* heading = layout->takeAt(0);
            header->addWidget(heading->widget());
            delete heading;
            header->addStretch();
            all_ = new ui::CheckBox("全选", this);
            all_->setObjectName(key + "_all");
            header->addWidget(all_);
            layout->addLayout(header);
            connect(all_, &QCheckBox::toggled, this, [this](bool checked) {
                for (const auto& [id, box] : checks_) {
                    const QSignalBlocker blocked(box);
                    box->setChecked(checked);
                }
                if (changed) changed();
            });
        }
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setHorizontalSpacing(16);
        grid_->setVerticalSpacing(8);
        layout->addLayout(grid_);
        for (int column = 0; column < columns_; ++column) grid_->setColumnStretch(column, 1);
    }

    void setChoices(const QList<QPair<QString, QString>>& items, const QStringList& checked) {
        checks_.clear();
        while (auto* item = grid_->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        for (const auto& [key, title] : items) {
            auto* box = new ui::CheckBox(title, this);
            box->setObjectName(objectName() + "_" + key);
            box->setChecked(checked.contains(key));
            QWidget* choice = box;
            const auto warning = warnings_.value(key);
            if (!warning.isEmpty()) {
                choice = new QWidget(this);
                auto* line = new QHBoxLayout(choice);
                line->setContentsMargins(0, 0, 0, 0);
                line->setSpacing(12);
                box->setSizePolicy(QSizePolicy::Fixed, box->sizePolicy().verticalPolicy());
                auto* icon = new QLabel(choice);
                icon->setObjectName(box->objectName() + "_warning");
                icon->setPixmap(ui::quickActionIcon(ui::QuickActionIcon::Help, false, QColor("#9b6800"))
                                .pixmap(QSize(15, 15)));
                icon->setToolTip(warning);
                icon->setAccessibleName(warning);
                auto policy = icon->sizePolicy();
                policy.setRetainSizeWhenHidden(true);
                icon->setSizePolicy(policy);
                icon->setVisible(box->isChecked());
                connect(box, &QCheckBox::toggled, icon, &QLabel::setVisible);
                if (all_) connect(all_, &QCheckBox::toggled, icon, &QLabel::setVisible);
                line->addWidget(box, 0, Qt::AlignVCenter);
                line->addWidget(icon, 0, Qt::AlignVCenter);
                line->addStretch();
            }
            const int position = int(checks_.size());
            grid_->addWidget(choice, position / columns_, position % columns_);
            checks_.append({key, box});
            connect(box, &QCheckBox::toggled, this, [this] {
                updateAllCheck();
                if (changed) changed();
            });
        }
        setVisible(!checks_.isEmpty());
        updateAllCheck();
    }

    QStringList selected() const {
        QStringList selected;
        for (const auto& [key, box] : checks_)
            if (box->isChecked() && box->isEnabled()) selected << key;
        return selected;
    }
    bool isChecked(const QString& key) const {
        for (const auto& [id, box] : checks_)
            if (id == key) return box->isChecked();
        return false;
    }
    bool allSelected() const { return selected().size() == checks_.size(); }
    std::function<void()> changed;

private:
    void updateAllCheck() {
        if (!all_) return;
        const QSignalBlocker blocked(all_);
        all_->setChecked(allSelected());
    }

    QGridLayout* grid_;
    int columns_;
    QHash<QString, QString> warnings_;
    QList<QPair<QString, ui::CheckBox*>> checks_;
    ui::CheckBox* all_ = nullptr;
};

struct SearchNamespaces {
    bool database = false;
    bool schema = false;
};

SearchNamespaces searchNamespaces(const ConnectionProfile& profile) {
    const auto kind = profile.driver;
    if (kind==K::Nacos) return {true,false};
    if (supportsVectorService(kind)) return {vectorUsesDatabaseNamespace(kind),false};
    if (kind == K::Unknown || kind == K::Ssh || kind == K::Firebird || kind == K::ManticoreSearch || kind == K::QuestDb ||
        (isCommandDatabase(kind) && !isRedisFamily(kind) && !isMongoFamily(kind)))
        return {};
    if (kind==K::Kylin || kind==K::KwDb || isStreamingSql(kind) || isInterSystems(kind)) return {true,true};
    if (isSpanner(kind)) return {false,true};
    if (usesTranswarpWarehouse(kind)) return {false,true};
    if (kind==K::Impala || kind==K::IoTDb) return {true,false};
    if (kind==K::Kyuubi && !quesail::canUseSparkObjectDialect(profile)) return {};
    if (usesPostgresDatabaseCatalogJdbc(kind) || kind==K::Snowflake || kind==K::DatabricksSql || quesail::usesSparkObjectDialect(kind)) return {true, true};
    if (kind == K::DuckDb || kind == K::YashanDb || kind == K::MogDb) return {false, true};
    if (isFileDatabase(kind)) return {};
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || isRedisFamily(kind) || isMongoFamily(kind))
        return {true, false};
    if (usesNativePostgres(kind) || kind == K::SQLServer || isTrinoFamily(kind))
        return {true, !profile.http.enabled};
    if (isManualJdbc(kind)) return {};
    return {!usesSchemaAtConnection(kind), usesSchemaAtConnection(kind) && !profile.http.enabled};
}

struct SearchNamespaceResult {
    std::optional<QVector<CatalogNode>> databases, schemas;
    QString error;
    bool needsCredentials = false;
};

SearchNamespaceResult readSearchNamespaces(ConnectionProfile profile, SearchNamespaces controls,
                                           const QString& database, bool authenticated,
                                           const Cancellation& cancel) {
    SearchNamespaceResult result;
    profile.advanced.initialSql.clear();
    if (isFileDatabase(profile.driver)) profile.readOnly = true;
    try {
        if (!authenticated) {
            useSessionCredentialsOnly(profile);
            if (hasRememberedSecrets(profile) && !profile.secretsLoaded) loadConnectionSecrets(profile);
            const bool missingDatabase = !isFileDatabase(profile.driver) && profile.password.isEmpty() &&
                profile.credentialSource != CredentialSource::Passwordless &&
                !(usesOracleSql(profile.driver) && profile.oracle.externalAuthentication);
            const bool missingSsh = profile.ssh.enabled && profile.ssh.password.isEmpty() &&
                (profile.ssh.authentication == SshAuthentication::Password ||
                 profile.ssh.authentication == SshAuthentication::PasswordAndKey);
            const bool missingHttp = profile.http.enabled && profile.http.authentication &&
                profile.http.password.isEmpty();
            const bool missingKeystore = profile.driver == K::Dameng && profile.tls &&
                profile.ssl.damengKeystorePassword.isEmpty();
            const bool missingSentinel=isRedisFamily(profile.driver) && profile.redis.mode==quesail::RedisMode::Sentinel &&
                profile.redis.sentinelAuthentication && profile.redis.sentinelPassword.isEmpty();
            if (missingDatabase || missingSsh || missingHttp || missingKeystore || missingSentinel ||
                profile.credentialSource == CredentialSource::LocalDocker) {
                result.needsCredentials = true;
                return result;
            }
        }
        if (cancel->load()) return result;
        auto connection = connectDatabase(profile);
        CatalogNode root;
        root.database = profile.database;
        auto catalog = loadCatalog(*connection, profile, root, cancel);
        if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
        if (controls.database && (supportsVectorService(profile.driver) || profile.driver==K::Nacos)) {
            root.kind = profile.driver==K::Nacos ? "nacosNamespaces" : "vectorDatabases";
            const auto databases = loadCatalog(*connection, profile, root, cancel);
            if (!databases.error.isEmpty()) throw std::runtime_error(databases.error.toStdString());
            result.databases = databases.nodes;
        } else if (controls.database) result.databases = catalog.nodes;
        if (controls.schema) {
            if (profile.driver==K::MogDb && !cancel->load()) {
                const auto current = std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),
                    [](const auto& node) { return node.kind == "database"; });
                if (current!=catalog.nodes.cend())
                    catalog=loadCatalog(*connection,profile,*current,cancel);
            } else if ((profile.driver==K::Snowflake || profile.driver==K::DatabricksSql || quesail::usesSparkObjectDialect(profile.driver)) && database.isEmpty()) {
                catalog.nodes.clear();
            } else if (controls.database && !cancel->load()) {
                root.kind = "database";
                const auto selected=std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),
                    [&](const auto& item){return item.kind=="database" && item.database==database;});
                if (selected!=catalog.nodes.cend()) root=*selected;
                if (!database.isEmpty() && profile.database != database) {
                    root.database = database;
                    profile = scopeDatabase(std::move(profile), root);
                    connection = connectDatabase(profile);
                }
                catalog = loadCatalog(*connection, profile, root, cancel);
                if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
            }
            if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
            result.schemas = std::move(catalog.nodes);
        }
    } catch (const std::exception& e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

QStringList searchKinds(K driver, SearchNamespaces scope) {
    if (driver==K::Etcd) return {"etcdKey"};
    if (driver==K::EtcdV2) return {"etcdDirectory","etcdKey"};
    if (driver==K::ZooKeeper) return {"zooNode"};
    if (driver==K::Consul) return {"consulKey"};
    if (driver==K::Nacos) return {"nacosNamespace","nacosConfig"};
    if (driver==K::Qdrant) return {"vectorCollection","vectorField","vectorIndex","vectorAlias"};
    if (driver==K::Weaviate) return {"vectorCollection","vectorField","vectorIndex","vectorPropertyIndex","vectorAlias","vectorTenant"};
    if (driver==K::ChromaDb) return {"vectorDatabase","vectorCollection","vectorField","vectorIndex"};
    if (supportsVectorService(driver))
        return {"vectorDatabase","vectorCollection","vectorField","vectorIndex","vectorPartition"};
    if (isRedisFamily(driver)) return {"redisKey"};
    if (isMongoFamily(driver)) return {"mongoCollection","index"};
    if (isCqlFamily(driver)) return {"table","view","column","schema","index"};
    if (driver==K::ManticoreSearch) return {"table","column","index","function","materializedView"};
    if (driver==K::QuestDb) return {"table","view","materializedView","column","index"};
    if (driver==K::Tdengine) return {"table","view","column","database","function","tdStream","tdRsma"};
    if (driver==K::KwDb) return {"table","view","materializedView","column","index","trigger","procedure","function","schema","database"};
    if (driver==K::Materialize) return {"table","view","materializedView","column","index","schema","database","streamSource","streamSink"};
    if (driver==K::RisingWave) return {"table","view","materializedView","column","index","function","schema","database","streamSource","streamSink"};
    if (driver==K::CnosDb) return {"table","cnosStream","column","database"};
    if (driver==K::Ignite3 || driver==K::Ignite2) return {"table","view","column","schema","index"};
    if (driver==K::IoTDb) return {"table","iotdbDevice","view","column","database","function","trigger"};
    if (driver==K::Access) return {"table","view","accessSavedQuery","column","index"};
    if (isInterSystems(driver)) return {"table","view","column","database","schema","index","function","procedure","trigger"};
    if (driver==K::Spanner) return {"table","view","column","schema","index","function"};
    if (driver==K::SpannerPostgres) return {"table","view","column","schema","index"};
    if (driver==K::BigQuery) return {"table","view","materializedView","column","schema","index","function","procedure"};
    if (isCommandDatabase(driver) || driver == K::Unknown || driver == K::Ssh) return {};
    QStringList kinds{"table", "view", "column"};
    if (scope.database) kinds << "database";
    if (scope.schema || driver == K::SQLite) kinds << "schema";
    if (isMySqlFamily(driver) || driver == K::SQLite || driver == K::DuckDb || driver == K::Firebird ||
        driver == K::SQLServer || driver==K::Snowflake || usesTranswarpWarehouse(driver) || usesNativePostgres(driver) || usesSchemaAtConnection(driver) || usesPostgresDatabaseCatalogJdbc(driver))
        kinds << "index";
    if (driver != K::SQLite && (supportsSourceDesign(driver, "function") || usesJdbcCatalog(driver) ||
        usesExtendedCatalog(driver) || driver == K::SQLServer))
        kinds << "function";
    if (supportsSourceDesign(driver, "procedure")) kinds << "procedure";
    if (supportsSourceDesign(driver, "trigger") || driver == K::Firebird) kinds << "trigger";
    if (supportsSourceDesign(driver, "materializedView") || isAnalyticalMySql(driver)) kinds << "materializedView";
    if (usesNativePostgres(driver) || usesOracleSql(driver) || driver == K::DuckDb ||
        driver == K::Firebird || driver == K::SQLServer)
        kinds << "sequence" << "type";
    if (driver == K::MariaDB || driver==K::Snowflake || usesTranswarpWarehouse(driver) || usesPostgresDatabaseCatalogJdbc(driver)) kinds << "sequence";
    if (driver == K::DuckDb || driver == K::Firebird || driver == K::SQLServer) kinds << "constraint";
    if (usesOracleSql(driver)) kinds << "synonym";
    if (supportsPackages(driver)) kinds << "package";
    if (isMySqlFamily(driver) && supportsMysqlEvents(driver)) kinds << "event";
    return kinds;
}

class SearchResultDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const auto highlights = index.data(ui::searchHighlightRole).toList();
        if (!highlights.isEmpty()) {
            QStyleOptionViewItem item(option);
            initStyleOption(&item, index);
            const auto* style = item.widget ? item.widget->style() : QApplication::style();
            if (ui::paintSearchHighlights(painter, *style, item, highlights))
                return;
        }
        QStyledItemDelegate::paint(painter, option, index);
    }
};

void applySearchHighlights(QStandardItem& item, const SearchHighlightRanges& highlights, int offset = 0) {
    if (highlights.isEmpty()) return;
    QVariantList ranges;
    ranges.reserve(highlights.size());
    for (const auto& [begin, length] : highlights)
        if (length > 0) ranges.append(QPoint(begin + offset, length));
    if (ranges.isEmpty()) return;
    item.setData(ranges, ui::searchHighlightRole);
    item.setToolTip(item.text().toHtmlEscaped());
}

class DatabaseSearchPane final : public WorkspacePane {
public:
    using ProfileLookup = std::function<std::optional<ConnectionProfile>(const QString&, const CatalogNode&, bool)>;
    using NamespaceLookup = std::function<QVector<CatalogNode>(const QString&)>;
    std::function<void(const QString&, const DatabaseSearchHit&)> openMatch;
    std::function<void(const QString&, const DatabaseSearchHit&, const QPoint&)> showMatchMenu;
    void refreshResults() {
        if (supportsVectorService(drivers_.value(profileId))) refreshVectorCatalog_ = true;
        search();
    }

    DatabaseSearchPane(const QVector<ConnectionProfile>& profiles, const QString& id,
                       const CatalogNode& node, const QJsonObject& state, QString cachePath,
                       ProfileLookup lookup, NamespaceLookup namespaces)
        : lookup_(std::move(lookup)), namespaces_(std::move(namespaces)), cachePath_(std::move(cachePath)) {
        setObjectName("databaseSearchPane");
        setStyleSheet(R"(
            QWidget#databaseSearchPane { background:#f1f6fa; }
            QFrame#connectionSection, QFrame#databaseSearchResultCard {
                background:#ffffff; border:1px solid #d5e2ed; border-radius:8px;
            }
            QLabel#connectionSectionTitle { color:#204764; font-weight:600; }
            QLabel#databaseSearchStatus, QLabel#databaseSearchNamespaceStatus { color:#46637b; }
            QLineEdit#databaseSearchTerm, QFrame#connectionSection QComboBox {
                background:#fcfdff; border:1px solid #becfdf; border-radius:6px;
                min-height:22px; padding:5px 8px;
            }
            QFrame#connectionSection QComboBox { padding-right:24px; }
            QWidget[searchOptionGroup="true"] { border-top:1px solid #e3ebf2; }
            QLabel[searchOptionTitle="true"] { color:#204764; font-weight:600; }
            QScrollArea#databaseSearchCriteria, QWidget#databaseSearchCriteriaContents {
                background:#f1f6fa; border:0;
            }
            QSplitter#databaseSearchSplit::handle:horizontal {
                background:#d5e2ed; border-left:4px solid #f1f6fa; border-right:4px solid #f1f6fa;
            }
            QSplitter#databaseSearchSplit::handle:horizontal:hover { background:#2277ad; }
            QLineEdit#databaseSearchTerm:focus, QFrame#connectionSection QComboBox:focus { border-color:#2277ad; }
        )");
        profileId = id;
        database = node.database;
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(14, 12, 14, 12);
        split_ = new QSplitter(Qt::Horizontal, this);
        split_->setObjectName("databaseSearchSplit");
        split_->setChildrenCollapsible(false);
        split_->setHandleWidth(12);
        layout->addWidget(split_);
        criteriaScroll_ = new QScrollArea;
        criteriaScroll_->setObjectName("databaseSearchCriteria");
        criteriaScroll_->setWidgetResizable(true);
        criteriaScroll_->setMinimumWidth(minCriteriaWidth);
        criteriaScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto* criteria = new QWidget;
        criteria->setObjectName("databaseSearchCriteriaContents");
        criteriaScroll_->setWidget(criteria);
        auto *criteriaColumn = new QVBoxLayout(criteria);
        criteriaColumn->setContentsMargins(0, 0, 0, 0);
        auto *form = ui::connectionForm::section(criteriaColumn, "搜索条件", "search");
        form->setVerticalSpacing(10);
        criteriaColumn->addStretch();
        connection_ = new ui::Select;
        connection_->setObjectName("databaseSearchConnection");
        for (const auto& profile : profiles) {
            if (profile.driver == DatabaseKind::Ssh) continue;
            connection_->addItem(ui::connectionListIcon(profile.driver), profile.name, profile.id);
            drivers_.insert(profile.id, profile.driver);
            namespaceControls_.insert(profile.id, searchNamespaces(profile));
            initialDatabases_.insert(profile.id, profile.database);
        }
        connection_->setCurrentIndex(connection_->findData(id));
        database_ = new ui::Select;
        database_->setEditable(true);
        database_->setModel(new QStringListModel(database_));
        database_->setObjectName("databaseSearchDatabase");
        database_->setInsertPolicy(QComboBox::NoInsert);
        database_->lineEdit()->setPlaceholderText("留空查找连接下所有数据库");
        schema_ = new ui::Select;
        schema_->setEditable(true);
        schema_->setModel(new QStringListModel(schema_));
        schema_->setObjectName("databaseSearchSchema");
        schema_->setInsertPolicy(QComboBox::NoInsert);
        schema_->lineEdit()->setPlaceholderText("留空查找所有 Schema");
        term_ = new ui::TextInput;
        term_->setObjectName("databaseSearchTerm");
        term_->setMaxLength(512);
        term_->setPlaceholderText("输入要查找的内容");
        scope_ = new SearchChoices("databaseSearchScope", "搜索内容", 2, false,
                                   {{"data", "会扫描符合条件的表、视图或键值，搜索可能较慢。"}});
        kinds_ = new SearchChoices("databaseSearchKinds", "对象类型", 2, true,
                                   {{"column", "会逐个检查对象的字段，搜索可能较慢。"}});
        matchGroup_ = new QWidget;
        matchGroup_->setObjectName("databaseSearchMatch");
        auto* matchLayout = searchOptionGroup(matchGroup_, "匹配方式");
        auto* matchGrid = new QGridLayout;
        matchGrid->setHorizontalSpacing(16);
        matchGrid->setVerticalSpacing(8);
        matchGrid->setColumnStretch(0, 1);
        matchGrid->setColumnStretch(1, 1);
        matchLayout->addLayout(matchGrid);
        modes_ = new QButtonGroup(matchGroup_);
        int modePosition = 0;
        const auto addMode = [&](DatabaseSearchMode mode, const QString& key, const QString& label) {
            auto* button = new ui::RadioButton(label, matchGroup_);
            button->setObjectName("databaseSearchMatch_" + key);
            modes_->addButton(button, int(mode));
            matchGrid->addWidget(button, modePosition / 2, modePosition % 2);
            ++modePosition;
            button->setChecked(mode == DatabaseSearchMode::Contains);
            connect(button, &QRadioButton::toggled, this, [this](bool checked) {
                if (checked) {
                    resetResults();
                    updateControls();
                }
            });
        };
        addMode(DatabaseSearchMode::Contains, "contains", "包含");
        addMode(DatabaseSearchMode::StartsWith, "startsWith", "开头匹配");
        addMode(DatabaseSearchMode::Exact, "exact", "完全匹配");
        addMode(DatabaseSearchMode::WholeWord, "wholeWord", "全词匹配");
        addMode(DatabaseSearchMode::Regex, "regex", "正则匹配");
        form->addRow("连接", connection_);
        form->addRow("数据库", database_);
        form->addRow("Schema", schema_);
        databaseLabel_ = form->labelForField(database_);
        schemaLabel_ = form->labelForField(schema_);
        form->addRow("查找", term_);
        form->addRow(scope_);
        form->addRow(kinds_);
        form->addRow(matchGroup_);
        excludeSystem_ = new ui::CheckBox("排除系统对象");
        excludeSystem_->setObjectName("databaseSearchExcludeSystemObjects");
        excludeSystem_->setToolTip("跳过当前数据库类型的系统库、系统 Schema 和内置对象");
        excludeSystem_->setChecked(state.value("excludeSystemObjects").toBool(true));
        form->addRow(excludeSystem_);
        for (auto* field : {connection_, database_, schema_}) {
            field->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        }
        term_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto *buttons = new QHBoxLayout;
        search_ = new ui::Button("查找", "runDatabaseSearch");
        ui::setButtonIcon(search_, ui::QuickActionIcon::Search, Qt::white);
        search_->setProperty("primary", true);
        stop_ = new ui::Button("停止", "stopDatabaseSearch", ui::QuickActionIcon::Stop);
        refreshNamespaces_ = new ui::Button("刷新目录", "refreshDatabaseSearchNamespaces", ui::QuickActionIcon::Refresh);
        refreshNamespaces_->setToolTip("刷新数据库和 Schema 列表");
        buttons->addWidget(search_);
        buttons->addWidget(stop_);
        buttons->addStretch();
        buttons->addWidget(refreshNamespaces_);
        form->addRow(buttons);
        criteriaHint_ = new QLabel;
        criteriaHint_->setObjectName("databaseSearchCriteriaHint");
        criteriaHint_->setTextFormat(Qt::PlainText);
        criteriaHint_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        criteriaHint_->setWordWrap(true);
        criteriaHint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        criteriaHint_->setFixedHeight(criteriaHint_->fontMetrics().lineSpacing() * 2 + 2);
        form->addRow(criteriaHint_);
        namespaceStatus_ = new QLabel;
        namespaceStatus_->setObjectName("databaseSearchNamespaceStatus");
        namespaceStatus_->setTextFormat(Qt::PlainText);
        namespaceStatus_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        namespaceStatus_->setFixedHeight(namespaceStatus_->fontMetrics().lineSpacing() + 2);
        form->addRow(namespaceStatus_);

        auto *resultsCard = new QFrame;
        resultsCard->setObjectName("databaseSearchResultCard");
        auto *results = new QVBoxLayout(resultsCard);
        results->setContentsMargins(10, 9, 10, 8);
        results->setSpacing(7);
        status_ = new QLabel("输入查找内容开始搜索");
        status_->setObjectName("databaseSearchStatus");
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        auto* resultHeader = new QHBoxLayout;
        resultHeader->setSpacing(9);
        toggleCriteria_ = new ui::Button({}, "toggleDatabaseSearchCriteria", ui::QuickActionIcon::Sidebar);
        resultHeader->addWidget(toggleCriteria_, 0, Qt::AlignTop);
        resultHeader->addWidget(status_, 1);
        results->addLayout(resultHeader);
        grid_ = new ui::ObjectGrid;
        grid_->setObjectName("databaseSearchResults");
        grid_->setSelectionBehavior(QAbstractItemView::SelectRows);
        grid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        grid_->setAlternatingRowColors(true);
        grid_->setIconSize(QSize(16, 16));
        grid_->setItemDelegateForColumn(0, new SearchResultDelegate(grid_));
        grid_->setItemDelegateForColumn(6, new SearchResultDelegate(grid_));
        grid_->setContextMenuPolicy(Qt::CustomContextMenu);
        grid_->verticalHeader()->setDefaultSectionSize(28);
        grid_->verticalHeader()->hide();
        grid_->horizontalHeader()->setStretchLastSection(true);
        model_ = new QStandardItemModel(grid_);
        grid_->setModel(model_);
        resetResults();
        results->addWidget(grid_, 1);
        split_->addWidget(criteriaScroll_);
        split_->addWidget(resultsCard);
        split_->setStretchFactor(0, 0);
        split_->setStretchFactor(1, 1);
        criteriaWidth_ = qBound(minCriteriaWidth, state.value("criteriaWidth").toInt(380), 4096);
        setCriteriaCollapsed(state.value("criteriaCollapsed").toBool());
        connect(split_, &QSplitter::splitterMoved, this, [this] {
            if (!criteriaScroll_->isHidden()) criteriaWidth_ = split_->sizes().front();
        });
        connect(toggleCriteria_, &QToolButton::clicked, this, [this] {
            setCriteriaCollapsed(!criteriaScroll_->isHidden());
        });

        const auto startDriver=drivers_.value(profileId);
        const auto startingPath=(startDriver==K::ZooKeeper || startDriver==K::Consul) && !node.object.isEmpty() ?
            node.object : node.schema;
        loadScope(node.database, startingPath);
        updateControls();
        connect(connection_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this] {
                    liveDatabases_.reset();
                    liveSchemas_.reset();
                    loadScope({}, {});
                    resetResults();
                    updateControls();
                    refreshNamespaceChoices();
                });
        connect(database_, &QComboBox::currentTextChanged, this, [this] {
            updateSchemas({});
            resetResults();
            updateControls();
        });
        const auto databaseCommitted = [this] {
            if (namespaceControls_.value(profileId).schema) refreshNamespaceChoices();
        };
        connect(database_, QOverload<int>::of(&QComboBox::activated), this, databaseCommitted);
        connect(database_->lineEdit(), &QLineEdit::editingFinished, this, databaseCommitted);
        connect(schema_, &QComboBox::currentTextChanged, this, [this] {
            resetResults();
            updateControls();
        });
        connect(refreshNamespaces_, &QToolButton::clicked, this, [this] {
            const auto driver = drivers_.value(profileId);
            if (supportsVectorService(driver)) {
                refreshVectorCatalog_ = true;
                if (!vectorUsesDatabaseNamespace(driver)) {
                    if (search_->isEnabled()) search();
                    return;
                }
            }
            refreshNamespaceChoices(true);
        });
        scope_->changed = [this] { resetResults(); updateControls(); };
        connect(excludeSystem_, &QCheckBox::toggled, this, &DatabaseSearchPane::resetResults);
        kinds_->changed = [this] { resetResults(); updateControls(); };
        connect(term_, &QLineEdit::textChanged, this, [this] { updateControls(); });
        connect(term_, &QLineEdit::returnPressed, this, &DatabaseSearchPane::search);
        connect(search_, &QToolButton::clicked, this, &DatabaseSearchPane::search);
        connect(stop_, &QToolButton::clicked, this, [this] {
            if (cancel_) cancel_->store(true);
            stop_->setEnabled(false);
            status_->setText("正在停止…");
        });
        connect(grid_, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
            grid_->afterDoubleClick(index, [this](const QModelIndex& ready) {
                if (!openMatch || ready.row() >= hits_.size()) return;
                const auto& hit = hits_[ready.row()];
                openMatch(connection_->currentData().toString(), hit);
            });
        });
        connect(grid_, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
            const auto index = grid_->indexAt(point);
            if (!index.isValid() || index.row() >= hits_.size() || !showMatchMenu) return;
            grid_->selectRow(index.row());
            showMatchMenu(connection_->currentData().toString(), hits_[index.row()],
                          grid_->viewport()->mapToGlobal(point));
        });
    }

    ~DatabaseSearchPane() override {
        if (cancel_) cancel_->store(true);
        if (namespaceCancel_) namespaceCancel_->store(true);
    }
    QJsonObject sessionState() const override {
        const auto driver=drivers_.value(profileId);
        const auto selectedScope=driver==K::EtcdV2 || driver==K::ZooKeeper || driver==K::Consul ?
            pathSearchRoot_ : schema_->currentText();
        return {{"kind","databaseSearch"},{"profileId",profileId},{"database",database},
                {"schema",selectedScope},{"criteriaWidth",criteriaWidth_},
                {"criteriaCollapsed",criteriaScroll_->isHidden()},
                {"excludeSystemObjects",excludeSystem_->isChecked()}};
    }

    void refreshNamespaceChoices(bool authenticate = false) {
        const auto controls = namespaceControls_.value(profileId);
        if (!controls.database && !controls.schema) {
            if (namespaceCancel_) namespaceCancel_->store(true);
            requestedNamespace_ = {};
            namespaceNeedsCredentials_ = false;
            setNamespaceStatus({});
            return;
        }
        const auto key = qMakePair(profileId, namespaceDatabase());
        if (!authenticate && key == requestedNamespace_) return;
        const QPointer<DatabaseSearchPane> pane(this);
        const auto profile = lookup_(profileId, {}, authenticate);
        if (!pane || !profile) return;
        if (namespaceCancel_) {
            namespaceCancel_->store(true);
            namespaceReloadPending_ = true;
            return;
        }
        requestedNamespace_ = key;
        namespaceNeedsCredentials_ = false;
        const auto cancel = namespaceCancel_ = cancellation();
        setNamespaceStatus("正在读取目录…");
        refreshNamespaces_->setEnabled(false);
        runDatabaseJob(this, [profile = *profile, controls, key, authenticate, cancel] {
            return readSearchNamespaces(profile, controls, key.second, authenticate, cancel);
        }, [this, key, cancel](std::optional<SearchNamespaceResult> result, const QString& error) {
            namespaceCancel_.reset();
            if (!cancel->load() && profileId == key.first) {
                if (result && result->databases) {
                    liveDatabases_ = std::move(result->databases);
                    updateDatabases(database_->currentText());
                }
                if (result && result->schemas && namespaceDatabase() == key.second) {
                    liveSchemas_ = std::move(result->schemas);
                    liveSchemaDatabase_ = key.second;
                    updateSchemas(schema_->currentText());
                }
                const auto details = result ? result->error : error;
                namespaceNeedsCredentials_ = result && result->needsCredentials;
                if (namespaceNeedsCredentials_)
                    setNamespaceStatus("连接需要验证，点击“刷新目录”后读取。");
                else if (!details.isEmpty())
                    setNamespaceStatus("目录读取失败，可重试。", details);
                else
                    setNamespaceStatus({});
            }
            refreshNamespaces_->setEnabled(!cancel_);
            if (std::exchange(namespaceReloadPending_, false)) {
                requestedNamespace_ = {};
                refreshNamespaceChoices();
            }
        });
    }

    void retryNamespaceChoices(const QStringList& connected) {
        if (namespaceNeedsCredentials_ && connected.contains(profileId)) {
            requestedNamespace_ = {};
            refreshNamespaceChoices();
        }
    }

private:
    void showEvent(QShowEvent* event) override {
        WorkspacePane::showEvent(event);
        if (!criteriaScroll_->isHidden()) applyCriteriaWidth();
    }

    void applyCriteriaWidth() {
        split_->setSizes({criteriaWidth_, qMax(1, split_->width() - split_->handleWidth() - criteriaWidth_)});
    }

    void setCriteriaCollapsed(bool collapsed) {
        criteriaScroll_->setVisible(!collapsed);
        if (!collapsed) applyCriteriaWidth();
        const QString label = collapsed ? "展开搜索条件" : "收起搜索条件";
        toggleCriteria_->setText(collapsed ? "展开条件" : "收起条件");
        toggleCriteria_->setToolTip(label);
        toggleCriteria_->setAccessibleName(label);
    }

    QString namespaceDatabase() const {
        const auto controls = namespaceControls_.value(profileId);
        return controls.database && controls.schema ? database_->currentText().trimmed() : QString{};
    }

    void setNamespaceStatus(const QString& text, const QString& details = {}) {
        namespaceStatus_->setText(text);
        namespaceStatus_->setToolTip(details.toHtmlEscaped());
    }

    static void updateNamespaceChoices(ui::Select* field, const QStringList& choices, const QString& selected) {
        auto* model = static_cast<QStringListModel*>(field->model());
        const bool choicesChanged = model->stringList() != choices;
        auto* editor = field->lineEdit();
        const bool keepSelection = editor->text() == selected;
        if (!choicesChanged && keepSelection) return;
        const int cursor = editor->cursorPosition();
        const int selection = editor->selectionStart();
        const int selectionLength = editor->selectedText().size();
        const QSignalBlocker blockField(field);
        const QSignalBlocker blockEditor(editor);
        if (choicesChanged) model->setStringList(choices);
        field->setCurrentIndex(choices.indexOf(selected));
        if (editor->text() != selected) editor->setText(selected);
        if (keepSelection) {
            if (selection < 0) editor->setCursorPosition(cursor);
            else if (cursor == selection) editor->setSelection(selection + selectionLength, -selectionLength);
            else editor->setSelection(selection, selectionLength);
        }
    }

    void updateDatabases(QString selected) {
        QStringList choices{QString{}};
        const auto nodes = liveDatabases_ ? *liveDatabases_ : namespaces_(profileId);
        for (const auto& node : nodes)
            if ((node.kind=="database" || node.kind=="redisDatabase" || node.kind=="vectorDatabase" || node.kind=="nacosNamespace") && !choices.contains(node.database))
                choices.append(node.database);
        const auto initial = initialDatabases_.value(profileId);
        if (!choices.contains(initial)) choices.append(initial);
        updateNamespaceChoices(database_, choices, selected);
    }

    void updateSchemas(QString selected) {
        const auto kind = drivers_.value(profileId);
        QStringList choices{QString{}};
        const bool live = liveSchemas_ && liveSchemaDatabase_ == namespaceDatabase();
        const auto nodes = live ? *liveSchemas_ : namespaces_(profileId);
        for (const auto& node : nodes)
            if (node.kind == "schema" && (live || usesSchemaAtConnection(kind) || database_->currentText().isEmpty() ||
                node.database == database_->currentText()) && !choices.contains(node.schema))
                choices.append(node.schema);
        updateNamespaceChoices(schema_, choices, selected);
        database = database_->currentText();
    }

    void loadScope(const QString& selected, const QString& schema) {
        profileId = connection_->currentData().toString();
        const auto namespaces = namespaceControls_.value(profileId);
        updateDatabases(namespaces.database ? selected : QString{});
        updateSchemas(namespaces.schema ? schema : QString{});
        const auto driver = drivers_.value(profileId);
        pathSearchRoot_ = driver==K::EtcdV2 || driver==K::ZooKeeper || driver==K::Consul ? schema : QString{};
        const auto supported = searchKinds(driver, namespaces);
        QList<QPair<QString, QString>> types;
        for (const auto& kind : supported) types.append({kind, searchObjectKind(kind)});
        auto defaultKinds = supported;
        defaultKinds.removeAll("column");
        if (supportsVectorService(driver)) {
            defaultKinds = QStringList{"vectorCollection"};
            if (vectorUsesDatabaseNamespace(driver)) defaultKinds.prepend("vectorDatabase");
            if (driver == K::Qdrant || driver == K::Weaviate) defaultKinds << "vectorAlias";
        }
        if (isMongoFamily(driver)) defaultKinds.removeAll("index");
        kinds_->setChoices(types, defaultKinds);
        if (driver==K::Nacos) {
            scope_->setChoices({{"names","名称"},{"comments","注释"},{"data","数据"}},{"names","comments"});
        } else if (supportsVectorService(driver)) {
            scope_->setChoices({{"names", "名称"}, {"comments", "注释"}}, {"names", "comments"});
        } else if (isRedisFamily(driver) || isEtcd(driver) || driver==K::ZooKeeper || driver==K::Consul) {
            scope_->setChoices({{"names", "名称"}, {"data", "数据"}}, {"names"});
        } else {
            QList<QPair<QString, QString>> scopes{{"names", "名称"}, {"comments", "注释"}};
            if (driver==K::ManticoreSearch || driver==K::Access || std::any_of(supported.cbegin(), supported.cend(), databaseSearchKindHasCode))
                scopes << QPair<QString, QString>{"definitions", "代码"};
            scopes << QPair<QString, QString>{"data", "数据"};
            scope_->setChoices(scopes, {"names", "comments"});
        }
    }

    void resetResults() {
        hits_.clear();
        model_->clear();
        model_->setHorizontalHeaderLabels({"名称", "匹配数量", "类型", "数据库", "Schema", "命中范围", "摘要"});
        const QList<int> widths{148, 76, 92, 110, 92, 104};
        for (int column = 0; column < widths.size(); ++column)
            grid_->setColumnWidth(column, widths[column]);
        const auto namespaces = namespaceControls_.value(profileId);
        grid_->setColumnHidden(3, !namespaces.database);
        grid_->setColumnHidden(4, !namespaces.schema);
    }

    void updateControls() {
        const bool active = bool(cancel_);
        connection_->setEnabled(!active);
        term_->setEnabled(!active);
        scope_->setEnabled(!active);
        kinds_->setEnabled(!active);
        matchGroup_->setEnabled(!active);
        excludeSystem_->setVisible(!isRedisFamily(drivers_.value(profileId)));
        excludeSystem_->setEnabled(!active);
        const auto [hasDatabase, hasSchema] = namespaceControls_.value(profileId);
        const bool databricks=drivers_.value(profileId)==K::DatabricksSql;
        const bool nacos=drivers_.value(profileId)==K::Nacos;
        const QString databaseTitle=databricks ? "Catalog" : nacos ? "命名空间" : "数据库";
        database_->lineEdit()->setPlaceholderText(nacos ? "留空搜索可访问的命名空间" : "留空查找连接下所有数据库");
        if (auto* label=qobject_cast<QLabel*>(databaseLabel_); label && label->text()!=databaseTitle)
            label->setText(databaseTitle);
        if (auto* header=model_->horizontalHeaderItem(3); header && header->text()!=databaseTitle)
            header->setText(databaseTitle);
        refreshNamespaces_->setVisible(hasDatabase || hasSchema || supportsVectorService(drivers_.value(profileId)));
        refreshNamespaces_->setEnabled(!active && !namespaceCancel_);
        namespaceStatus_->setVisible(hasDatabase || hasSchema);
        database_->setVisible(hasDatabase);
        databaseLabel_->setVisible(hasDatabase);
        schema_->setVisible(hasSchema);
        schemaLabel_->setVisible(hasSchema);
        if (auto* label=qobject_cast<QLabel*>(schemaLabel_))
            label->setText(drivers_.value(profileId)==K::Inceptor ? QString("数据库") : QString("Schema"));
        database_->setEnabled(!active && hasDatabase);
        schema_->setEnabled(!active && hasSchema);
        const auto term = term_->text();
        const bool regex = modes_->checkedId() == int(DatabaseSearchMode::Regex);
        const auto regexError = regex && !term.isEmpty() ? databaseSearchRegexError(term) : QString{};
        const bool slowSearch = scope_->isChecked("data") || kinds_->isChecked("column") || kinds_->isChecked("vectorField");
        QString hint;
        if (!regexError.isEmpty()) hint = "正则表达式无效";
        else if (drivers_.value(profileId)==K::Etcd && slowSearch) hint = "键值搜索可能较慢，可在连接设置中缩小键前缀。";
        else if (drivers_.value(profileId)==K::Etcd) hint = "搜索范围为连接设置中的键前缀。";
        else if (drivers_.value(profileId)==K::EtcdV2) hint = slowSearch ?
            "键值搜索可能较慢，可从目标目录右键发起。" : pathSearchRoot_.isEmpty() ?
            "从连接的起始路径搜索。" : "搜索目录 " + pathSearchRoot_;
        else if (drivers_.value(profileId)==K::ZooKeeper) hint = slowSearch ?
            "节点数据搜索可能较慢，可从目标节点右键发起。" : pathSearchRoot_.isEmpty() ?
            "从连接的起始节点搜索。" : "搜索节点 " + pathSearchRoot_;
        else if (drivers_.value(profileId)==K::Nacos) hint=slowSearch ?
            "内容搜索可能较慢，可选择一个命名空间。" : "按配置 ID 或命名空间名称搜索。";
        else if (drivers_.value(profileId)==K::Consul) hint=slowSearch ?
            "键值搜索可能较慢，可从目标前缀右键发起。" : pathSearchRoot_.isEmpty() ?
            "从连接的起始键前缀搜索。" : "搜索键前缀 " + pathSearchRoot_;
        else if (slowSearch) hint = "搜索可能较慢，可缩小搜索范围。";
        else if (hasDatabase && database_->currentText().trimmed().isEmpty())
            hint = databricks ? "将搜索连接下的 Catalog，可选择单个 Catalog 缩小范围。" :
                "将搜索连接下的数据库，可选择单个数据库缩小范围。";
        else if (hasSchema && schema_->currentText().trimmed().isEmpty())
            hint = "将搜索所有 Schema，可选择单个 Schema 缩小范围。";
        if (criteriaHint_->text() != hint) criteriaHint_->setText(hint);
        criteriaHint_->setToolTip(regexError);
        auto palette = criteriaHint_->palette();
        palette.setColor(QPalette::WindowText, QColor(regexError.isEmpty() ? "#805400" : "#a52222"));
        if (criteriaHint_->palette() != palette) criteriaHint_->setPalette(palette);
        term_->setPlaceholderText(regex ? "输入正则表达式" : "输入要查找的内容");
        search_->setEnabled(!active && !profileId.isEmpty() && !term.isEmpty() && regexError.isEmpty() &&
                            !scope_->selected().isEmpty() && !kinds_->selected().isEmpty());
        stop_->setEnabled(active);
    }

    void appendHits(const QVector<DatabaseSearchHit>& hits, int from = 0) {
        for (int i = from; i < hits.size(); ++i) {
            const auto& hit = hits.at(i);
            hits_.append(hit);
            auto icon = ui::objectIcon(hit.node.kind);
            if (icon.isNull()) icon = ui::quickActionIcon(ui::QuickActionIcon::Document, false);
            const auto name = relationName(hit.node);
            auto* nameItem = new QStandardItem(icon, name);
            auto* summary = new QStandardItem(hit.matchPreview.text);
            applySearchHighlights(*nameItem, hit.nameHighlights, int(name.size() - hit.node.name.size()));
            applySearchHighlights(*summary, hit.matchPreview.highlights);
            model_->appendRow({nameItem, new QStandardItem(QString::number(hit.matches)),
                               new QStandardItem(searchObjectKind(hit.node.kind)), new QStandardItem(hit.node.database),
                               new QStandardItem(hit.node.schema), new QStandardItem(hit.matchedIn), summary});
        }
    }

    void search() {
        if (!search_->isEnabled()) return;
        const auto selectedScopes = scope_->selected();
        DatabaseSearchScopes scopes;
        if (selectedScopes.contains("names")) scopes |= DatabaseSearchScope::ObjectNames;
        if (selectedScopes.contains("comments")) scopes |= DatabaseSearchScope::Comments;
        if (selectedScopes.contains("definitions")) scopes |= DatabaseSearchScope::ObjectDefinitions;
        if (selectedScopes.contains("data")) scopes |= DatabaseSearchScope::Data;
        const auto kind = drivers_.value(profileId);
        const auto namespaces = namespaceControls_.value(profileId);
        const auto databaseName = namespaces.database ? database_->currentText().trimmed() : QString{};
        const QPointer<DatabaseSearchPane> pane(this);
        const bool commandDatabase = isCommandDatabase(kind);
        auto profile = lookup_(profileId, {}, commandDatabase);
        if (!profile || !pane) return;
        const bool fileDatabase = isFileDatabase(kind) || (kind == K::H2 && profile->h2File);
        if (scopes.testFlag(DatabaseSearchScope::Data) && !fileDatabase && !commandDatabase) {
            profile = lookup_(profileId, {}, true);
            if (!profile || !pane) return;
        }
        resetResults();
        const DatabaseSearchRequest request{kind==K::EtcdV2 || kind==K::ZooKeeper || kind==K::Consul ? pathSearchRoot_ :
            namespaces.schema ? schema_->currentText().trimmed() : QString{},
            term_->text(), scopes, DatabaseSearchMode(modes_->checkedId()),
            kinds_->selected(), false, excludeSystem_->isChecked(), true, std::exchange(refreshVectorCatalog_, false)};
        const auto cancel = cancel_ = cancellation();
        const bool canRefresh = fileDatabase ||
            !profile->password.isEmpty() || profile->savePassword || profile->credentialSource == CredentialSource::Passwordless ||
            (usesOracleSql(kind) && profile->oracle.externalAuthentication);
        updateControls();
        status_->setText("正在读取目录和搜索…");
        runDatabaseJob(this, [profile = *profile, request, cancel, databaseName,
                              canRefresh, pane, cachePath = cachePath_] {
            QVector<DatabaseSearchHit> batch;
            QElapsedTimer delivery;
            const auto result = searchDatabaseObjects(profile, databaseName, request, cachePath, canRefresh, cancel,
                [&](const DatabaseSearchHit& hit) {
                    batch.append(hit);
                    if (delivery.isValid() && batch.size() < 32 && delivery.elapsed() < 80) return;
                    delivery.start();
                    QMetaObject::invokeMethod(QCoreApplication::instance(), [pane, cancel, hits = std::move(batch)] {
                        if (!pane || pane->cancel_ != cancel) return;
                        pane->appendHits(hits);
                        if (!cancel->load())
                            pane->status_->setText(QString("正在搜索 · 已匹配 %1 个对象").arg(pane->hits_.size()));
                    }, Qt::QueuedConnection);
                    batch.clear();
                });
            return result;
        }, [this, cancel](std::optional<DatabaseSearchResult> result, const QString& error) {
            cancel_.reset();
            updateControls();
            if (!result) {
                status_->setText(cancel->load() ? "搜索已停止" : error);
                return;
            }
            appendHits(result->hits, hits_.size());
            auto summary = QString("%1 · 已检查 %2 个对象 · 匹配 %3 个 · 跳过 %4 个")
                .arg(cancel->load() ? "已停止" : "搜索完成").arg(result->scanned)
                .arg(hits_.size()).arg(result->skipped);
            summary += QString(" · 缓存 %1 个范围 · 实时读取 %2 个范围")
                .arg(result->cachedScopes).arg(result->refreshedScopes);
            if (!result->warnings.isEmpty()) summary += "\n" + result->warnings.front();
            status_->setText(summary);
            status_->setToolTip(result->warnings.join('\n'));
            grid_->resizeColumnToContents(0);
            grid_->setColumnWidth(0, qBound(148, grid_->columnWidth(0), 260));
        });
    }

    ProfileLookup lookup_;
    NamespaceLookup namespaces_;
    QString cachePath_;
    QHash<QString, K> drivers_;
    QHash<QString, SearchNamespaces> namespaceControls_;
    QHash<QString, QString> initialDatabases_;
    QString pathSearchRoot_;
    std::optional<QVector<CatalogNode>> liveDatabases_, liveSchemas_;
    QString liveSchemaDatabase_;
    QPair<QString, QString> requestedNamespace_;
    Cancellation cancel_, namespaceCancel_;
    bool namespaceNeedsCredentials_ = false, namespaceReloadPending_ = false, refreshVectorCatalog_ = false;
    static constexpr int minCriteriaWidth = 340;
    int criteriaWidth_ = 380;
    QSplitter* split_;
    QScrollArea* criteriaScroll_;
    QVector<DatabaseSearchHit> hits_;
    ui::Select *connection_, *database_, *schema_;
    SearchChoices *scope_, *kinds_;
    ui::CheckBox* excludeSystem_;
    QWidget* matchGroup_;
    QButtonGroup* modes_;
    ui::TextInput *term_;
    ui::Button *search_, *stop_, *toggleCriteria_, *refreshNamespaces_;
    QLabel *status_, *namespaceStatus_, *criteriaHint_;
    QWidget *databaseLabel_, *schemaLabel_;
    ui::ObjectGrid *grid_;
    QStandardItemModel *model_;
};
}

std::optional<quesail::ConnectionProfile> MainWindow::databaseToolProfile(const QString& id,
                                                                        const quesail::CatalogNode& node) {
    const auto profile = connectionController_->authenticatedProfile(id);
    if (!profile) return {};
    return quesail::scopeDatabase(*profile, node);
}

void MainWindow::openDatabaseConsole(const QString& id, const quesail::CatalogNode& node) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
    if (profile == profiles_.cend()) return;
    auto *pane = new DatabaseConsole(*profile, node);
    pane->applySettings(preferences_);
    addWorkspaceTab(pane, siteName(*profile, node) + " · 命令列");
    tabs_->setCurrentWidget(pane);
    pane->ready();
    metadata_->updateContext(*pane);
    auto scoped = quesail::scopeDatabase(*profile, node);
    const auto database = scoped.database;
    const auto session = pane->session;
    const auto pending = std::make_shared<quesail::Cancellation>();
    pane->execute = [this, id, node, session, pending, guard = QPointer<DatabaseConsole>(pane)](const QString& sql) {
        const auto target = databaseToolProfile(id, node);
        if (!guard) return;
        if (!target) { guard->ready("未执行"); return; }
        quesail::QueryExecutionOptions options;
        options.sessionId = session;
        options.trackSessionDatabase = !target->http.enabled &&
            (isMySqlFamily(target->driver) || target->driver == K::SQLServer || (target->driver==K::Snowflake || target->driver==K::DatabricksSql));
        if (node.kind == "schema" && !target->http.enabled &&
            (target->driver == K::PostgreSQL || isInterSystems(target->driver) || isStreamingSql(target->driver) || isTrinoFamily(target->driver) || target->driver==K::Snowflake || target->driver==K::DatabricksSql ||
             target->driver==K::SparkSql || (target->driver==K::Kyuubi && !target->sparkJdbcSchema.isNull()) ||
             usesSchemaAtConnection(target->driver)))
            options.schema = node.schema;
        quesail::QueryLimits limit;
        limit.maxRows = guard->resultRowLimit();
        limit.maxBytes = 2 * 1024 * 1024;
        const auto policy = preferences_.querySafety;
        const auto token = *pending = quesail::cancellation();
        querySessions_->safetyController().assess(*target, options.schema, sql, {}, policy,
            policy.previewBeforeRun && !guard->sessionContextChanged &&
                (guard->transactionState == TransactionState::Idle || guard->transactionState == TransactionState::Unavailable),
            false, token, [this, guard, pending, token, target = *target, options, limit, sql, policy]
            (QuerySafetyController::Findings findings) {
                if (!guard || *pending != token) return;
                const auto confirmed = QuerySafetyController::confirm(this, target, options.schema, policy, findings);
                if (!guard || *pending != token) return;
                pending->reset();
                if (confirmed && !workspaceCloseFlow_ && !guard->property("closingWorkspace").toBool() &&
                    querySessions_->runWithInlineErrors(target, sql, limit, options)) {
                    guard->submitted(sql);
                    refreshWorkspaceActivity();
                    return;
                }
                guard->ready(confirmed ? "当前无法启动命令" : "已取消执行");
                status_->setText(confirmed ? "当前无法启动命令，请等待正在运行的数据库操作" : "已取消危险语句执行");
            }, [guard](int, ImpactQueryKind kind, const QString& command) {
                if (guard) guard->previewSubmitted(kind, command);
            });
    };
    pane->stop = [this, pane, id, database, session, pending] {
        if (*pending) {
            (*pending)->store(true);
            pending->reset();
            pane->ready("已停止写入风险检查");
            status_->setText("已停止写入风险检查");
        } else {
            service_.cancelQuery(id, database, session);
        }
    };
    connect(&service_, &quesail::QueryService::completed, pane, [this, pane, session](const auto& result) {
        if (result.sessionId != session) return;
        pane->accept(result);
        const auto completion = pane->metadataEditor();
        if (result.catalogChanged && !completion.database.isEmpty() && completion.database != result.database)
            service_.invalidateMetadata(pane->profileId, completion.database);
    });
    connect(pane, &QObject::destroyed, &service_, [this, id, database, session, pending] {
        if (*pending) (*pending)->store(true);
        service_.disconnectSession(id, database, session);
    });
}

void MainWindow::openDatabaseSearch(const QString& id, const quesail::CatalogNode& node) {
    openDatabaseSearch(id, node, {});
}

void MainWindow::openDatabaseSearch(const QString& id, const quesail::CatalogNode& node,
                                    const QJsonObject& restoredState) {
    auto *pane = new DatabaseSearchPane(profiles_, id, node, restoredState, quesail::localStorePath(dataDirectory_),
        [this](const QString& profile, const quesail::CatalogNode& scope, bool authenticate)
            -> std::optional<quesail::ConnectionProfile> {
            if (authenticate) return databaseToolProfile(profile, scope);
            const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                           [&](const auto& p) { return p.id == profile; });
            if (found == profiles_.cend()) return {};
            return *found;
        }, [this](const QString& profile) { return navigation_->namespaces(profile); });
    pane->openMatch = [this, pane](const QString& profile, const quesail::DatabaseSearchHit& hit) {
        const auto target = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == profile; });
        if (target == profiles_.cend()) return;
        const auto& relation = hit.node;
        if (relation.kind=="redisKey") {
            openRedisKey(profile,relation);
            return;
        }
        const bool relationType = relation.kind == "table" || relation.kind == "view" || relation.kind == "materializedView" ||
                                  relation.kind == "mongoCollection" || relation.kind == "redisKey";
        if ((!hit.definition.isEmpty() || !relationType || !hit.excerpt.isEmpty()) && hit.previewSql.isEmpty()) {
            auto *dialog = new quesail::ui::Dialog(pane);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowTitle("对象定义 · " + relationName(relation));
            dialog->resize(780, 520);
            auto *layout = new QVBoxLayout(dialog);
            if (!hit.excerpt.isEmpty()) {
                auto *comments = new QPlainTextEdit(dialog);
                comments->setReadOnly(true); comments->setPlainText(hit.excerpt); layout->addWidget(comments);
            }
            if (hit.definition.isEmpty()) {
                const auto location = QStringList{relation.database, relation.schema}.join(" / ");
                const auto member = relation.detail.isEmpty() ? QString{} :
                    (relation.kind == "column" ? "\n字段类型  " : "\n所属对象  ") + relation.detail;
                auto *details = new QLabel(searchObjectKind(relation.kind) + "  " + relationName(relation) + "\n" +
                                           location + member, dialog);
                details->setTextFormat(Qt::PlainText);
                layout->addWidget(details);
            } else {
                auto *source = new SqlReadOnlyView(dialog);
                source->setDatabaseKind(target->driver);
                source->setSourceSql(hit.definition);
                layout->addWidget(source->withActions(), 1);
            }
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
            connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
            layout->addWidget(buttons);
            dialog->show();
        } else if (hit.previewSql.isEmpty()) {
            newQuery(quesail::previewSql(*target, relation), profile, relation.database,
                     quesail::WorkspaceTabKind::Query, relation.schema);
        } else {
            newQuery(hit.previewSql, profile, relation.database, quesail::WorkspaceTabKind::Query, relation.schema);
            runCurrent();
        }
    };
    const auto showMenu = [this, guarded = QPointer<DatabaseSearchPane>(pane)](
                              const QString& profileId, const CatalogNode& target, const QPoint& position) {
        if (!guarded || !guarded->isVisible() || guarded->profileId != profileId) return;
        // The menu owns a snapshot of its target while the navigation tree may refresh.
        QTreeWidgetItem table;
        QTreeWidgetItem item;
        if ((target.kind == "index" && target.object != target.name) ||
            (target.kind == "column" && target.tableProperties.value("parentKind").toString() == "table")) {
            auto owner = target;
            owner.kind = "table";
            owner.name = owner.object;
            owner.key.clear();
            owner.detail.clear();
            owner.tableProperties.clear();
            table.setData(0, Qt::UserRole, profileId);
            table.setData(0, Qt::UserRole + 2, QVariant::fromValue(owner));
            table.addChild(&item);
        }
        item.setData(0, Qt::UserRole, profileId);
        item.setData(0, Qt::UserRole + 2, QVariant::fromValue(target));
        ui::ContextMenu menu(this);
        menu.setObjectName("databaseSearchContextMenu");
        populateCatalogMenu(&menu, &item, [guarded] { if (guarded) guarded->refreshResults(); });
        if (!menu.isEmpty()) menu.execAt(position, this);
    };
    pane->showMatchMenu = [this, pane = QPointer<DatabaseSearchPane>(pane), showMenu](const QString& id, const DatabaseSearchHit& hit,
                                                 const QPoint& position) {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                          [&](const auto& p) { return p.id == id; });
        if (profile == profiles_.cend()) return;
        auto target = hit.node;
        const bool nativeKey=profile->driver==K::Snowflake || profile->driver==K::DatabricksSql;
        const bool overloaded = (usesNativePostgres(profile->driver) || hasGaussDatabaseNode(profile->driver) || usesPostgresDatabaseCatalogJdbc(profile->driver) || nativeKey) &&
            isRoutineObject(target.kind);
        const auto matches = [target, overloaded,nativeKey, file = isFileDatabase(profile->driver),
                              fingerprint = hit.objectFingerprint](const CatalogNode& candidate) {
            if (candidate.kind != target.kind || candidate.name != target.name ||
                (!file && candidate.database != target.database) ||
                (!file && candidate.schema != target.schema))
                return false;
            if (overloaded && !nativeKey)
                return !candidate.key.isEmpty() &&
                    metadataObjectFingerprint(candidate.kind, candidate.schema, candidate.key) == fingerprint;
            if (overloaded && target.key.isEmpty()) return false;
            if (!target.key.isEmpty())
                return candidate.key == target.key;
            if (!target.detail.isEmpty() && (target.kind == "index" || target.kind == "trigger"))
                return candidate.object == target.detail || candidate.key == target.detail;
            return candidate.object == target.object;
        };
        if (auto* existing = navigation_->findCatalogItem(id, matches)) {
            auto resolved = existing->data(0, Qt::UserRole + 2).value<CatalogNode>();
            if (target.kind == "column") resolved.tableProperties.insert("parentKind", target.tableProperties.value("parentKind"));
            showMenu(id, resolved, position);
            return;
        }
        if (overloaded) {
            auto scoped = databaseToolProfile(id, target);
            if (!scoped || !pane) return;
            scoped->advanced.initialSql.clear();
            if (!hasGaussDatabaseNode(scoped->driver) && !usesPostgresDatabaseCatalogJdbc(scoped->driver) &&
                scoped->driver!=K::Snowflake && scoped->driver!=K::DatabricksSql) scoped->readOnly = true;
            auto folder = target;
            folder.kind = target.kind == "procedure" ? "procedures" : "functions";
            folder.name.clear();
            folder.object.clear();
            runDatabaseJob(pane.data(), [scoped = *scoped, folder, matches]() -> CatalogNode {
                auto db = connectDatabase(scoped);
                const auto catalog = loadCatalog(*db, scoped, folder, cancellation());
                if (!catalog.error.isEmpty())
                    throw std::runtime_error(catalog.error.toUtf8().constData());
                const auto found = std::find_if(catalog.nodes.cbegin(), catalog.nodes.cend(), matches);
                if (found == catalog.nodes.cend())
                    throw std::runtime_error("无法核对例程的签名，请刷新搜索结果。");
                return *found;
            }, [this, showMenu, id, position](std::optional<CatalogNode> result, const QString& error) {
                if (result) showMenu(id, *result, position);
                else status_->setText(error);
            });
            return;
        }
        if (target.kind == "index" && !target.detail.isEmpty() && !isMongoFamily(profile->driver) && !isCqlFamily(profile->driver))
            target.object = target.detail;
        if (target.kind == "trigger" && target.key.isEmpty())
            target.key = target.detail;
        showMenu(id, target, position);
    };
    addWorkspaceTab(pane, "在数据库或 Schema 中查找",
                    quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false));
    tabs_->setCurrentWidget(pane);
    connect(&service_, &quesail::QueryService::connectionStatesChanged, pane, &DatabaseSearchPane::retryNamespaceChoices);
    if (autoConnectOnStartup_ || restoredState.isEmpty())
        QTimer::singleShot(0, pane, [pane] { pane->refreshNamespaceChoices(); });
}

void MainWindow::showDatabaseDictionary(const QString& id, const quesail::CatalogNode& node) {
    quesail::ui::showDictionaryWizard(this,profiles_,id,node,quesail::localStorePath(dataDirectory_),
        [this](const QString& profile,const quesail::CatalogNode& scope) { return databaseToolProfile(profile,scope); },
        [this](const QString& profile) { return navigation_->namespaces(profile); });
}

void MainWindow::editDatabaseProperties(const QString& id, const quesail::CatalogNode& node) {
    const auto profile = databaseToolProfile(id, node);
    if (!profile || profile->readOnly) return;
    const auto driver = profile->driver;
    if (quesail::isCqlFamily(driver)) {
        if (service_.busy() || node.kind != "schema" || node.schema.isEmpty() || quesail::isSystemKeyspace(node.schema))
            return;
        NamespaceDialog dialog(*profile, quesail::NamespaceKind::Schema, service_, this, node.schema);
        if (dialog.exec() == QDialog::Accepted) {
            navigation_->queueRefresh(id);
            status_->setText("键空间设置已保存");
        }
        return;
    }
    if (!quesail::supportsDatabaseEdit(driver)) return;
    if (driver==K::DatabricksSql && node.kind!="schema") return;
    using namespace quesail::ui;
    namespace appearance = databaseActionForm;
    auto *dialog = new Dialog(this);
    const auto name = siteName(*profile, node);
    dialog->setObjectName("databasePropertiesEditor");
    dialog->setProperty("databaseAction", true);
    const QString title=driver==K::DatabricksSql ? "编辑 Schema" : "编辑数据库";
    dialog->setWindowTitle(title+" · "+name);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setMinimumSize(545, 420);
    dialog->resize(690, 510);
    auto* layout = appearance::layout(*dialog,title,name);
    auto* form = connectionForm::section(layout,driver==K::DatabricksSql ? "Schema 设置" : "数据库设置","sliders-horizontal");
    const auto selector = [dialog](const char* name, const QString& label) {
        auto* select = new Select(dialog);
        select->setObjectName(name);
        select->setAccessibleName(label);
        select->setEditable(true);
        select->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QObject::connect(select, &QComboBox::currentTextChanged, select,
                         [select](const QString& value) { select->setToolTip(value); });
        return select;
    };
    const auto primaryLabel = driver == K::PostgreSQL ? QString("所有者") : QString("排序规则");
    auto* primary = selector("databasePropertyPrimary", primaryLabel);
    auto* secondary = selector("databasePropertyCharset", "默认字符集");
    auto* version = new NumberInput(dialog);
    version->setRange(0, std::numeric_limits<int>::max());
    version->setObjectName("databasePropertyVersion");
    if (driver == K::SQLite) {
        form->addRow("用户版本", version);
        primary->hide();
        secondary->hide();
    } else {
        if (quesail::isMySqlFamily(driver) || driver==K::GBase8a) form->addRow("默认字符集", secondary);
        else secondary->hide();
        form->addRow(primaryLabel, primary);
        version->hide();
    }
    if (quesail::isMySqlFamily(driver) || driver==K::GBase8a)
        form->addRow(appearance::message("修改数据库默认设置，现有表保留各自的字符集和排序规则。"));
    auto* preview = appearance::sqlPreview(layout, driver, "databasePropertiesSql");
    preview->setPlaceholderText("修改属性后显示将执行的 SQL。");
    auto* status = appearance::message("正在读取数据库属性…");
    status->setObjectName("databasePropertiesStatus");
    auto* footer = new QHBoxLayout;
    auto* buttons = new FormButtons(dialog);
    footer->addWidget(status, 1);
    footer->addWidget(buttons);
    layout->addLayout(footer);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setObjectName("databasePropertiesSave");
    save->setProperty("primary", false);
    save->setText("保存修改");
    save->setIcon(quickActionIcon(QuickActionIcon::Check, false, QColor("#245d89")));
    save->setIconSize(QSize(16, 16));
    save->setEnabled(false);
    primary->setEnabled(false);
    secondary->setEnabled(false);
    version->setEnabled(false);
    auto cancel = quesail::cancellation();
    connect(dialog, &QObject::destroyed, this, [cancel] { cancel->store(true); });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    dialog->show();
    runDatabaseJob(dialog, [target = *profile, node, cancel] {
        return quesail::loadDatabaseProperties(target, node, cancel);
    }, [this, dialog, profile = *profile, node, driver, cancel, primary, secondary, version, preview, status, buttons, save]
       (std::optional<quesail::DatabaseProperties> original, const QString& error) {
        if (!original) { status->setText(error); return; }
        const auto& options = original->options;
        if (driver == quesail::DatabaseKind::PostgreSQL) {
            primary->addItems(options.owners);
            primary->setEditText(original->owner);
        } else {
            primary->addItems(options.collations);
            primary->setEditText(original->collation);
            secondary->addItems(options.charsets);
            secondary->setEditText(original->charset);
        }
        primary->lineEdit()->setCursorPosition(0);
        secondary->lineEdit()->setCursorPosition(0);
        version->setValue(original->userVersion);
        version->setEnabled(!profile.readOnly);
        primary->setEnabled(!profile.readOnly);
        secondary->setEnabled(!profile.readOnly);
        const auto notice = profile.readOnly ? QString("当前连接为只读") :
            !options.error.isEmpty() ? "无法读取候选项，可以直接输入：" + options.error :
            driver == K::PostgreSQL ? "编码：" + original->charset : QString{};
        status->setText(notice);
        if (profile.readOnly) preview->setPlaceholderText("当前连接为只读，没有可执行的修改。");

        const auto draft = [driver, primary, secondary, version] {
            quesail::DatabaseProperties value;
            value.charset = secondary->currentText().trimmed();
            value.collation = primary->currentText().trimmed();
            if (driver == K::PostgreSQL) value.owner = value.collation;
            value.userVersion = version->value();
            return value;
        };
        const auto update = [profile, node, original = *original, draft, preview, save, status, notice] {
            if (profile.readOnly) return;
            status->setText(notice);
            try {
                const auto text = quesail::alterDatabaseSql(profile, node, draft());
                const bool changed = text != quesail::alterDatabaseSql(profile, node, original);
                preview->setSourceSql(changed ? text : QString{});
                save->setEnabled(changed);
            } catch (const std::exception& e) {
                preview->setSourceSql({});
                status->setText(QString::fromUtf8(e.what()));
                save->setEnabled(false);
            }
        };
        connect(primary, &QComboBox::currentTextChanged, dialog, update);
        connect(secondary, &QComboBox::currentTextChanged, dialog, update);
        connect(version, QOverload<int>::of(&QSpinBox::valueChanged), dialog, update);
        update();
        connect(buttons, &QDialogButtonBox::accepted, dialog,
            [this, dialog, profile, node, draft, cancel, save, status, primary, secondary, version, update] {
                if (!save->isEnabled()) return;
                const auto value = draft();
                save->setEnabled(false);
                primary->setEnabled(false);
                secondary->setEnabled(false);
                version->setEnabled(false);
                status->setText("正在保存…");
                runDatabaseJob(dialog, [profile, node, value, cancel] {
                    quesail::applyDatabaseProperties(profile, node, value, cancel);
                    return true;
                }, [this, dialog, profile, status, primary, secondary, version, update]
                   (std::optional<bool> applied, const QString& operationError) {
                    if (!applied) {
                        primary->setEnabled(true);
                        secondary->setEnabled(true);
                        version->setEnabled(true);
                        update();
                        status->setText(operationError);
                        return;
                    }
                    service_.invalidateMetadata(profile.id, profile.database);
                    navigation_->queueRefresh(profile.id);
                    status_->setText("数据库属性已更新");
                    dialog->close();
                });
            });
    });
}

void MainWindow::applyDatabaseConsoleSettings() {
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<DatabaseConsole*>(tabs_->widget(i)))
            pane->applySettings(preferences_);
}

bool MainWindow::databaseConsoleHasTransaction(QWidget* widget) const {
    auto *pane = dynamic_cast<DatabaseConsole*>(widget);
    return pane && (pane->transactionState == quesail::TransactionState::Active ||
                    pane->transactionState == quesail::TransactionState::Failed);
}
