#include "main_window.hpp"
#include "mysql_accounts_pane.hpp"
#include "server_accounts_pane.hpp"
#include "query_session_controller.hpp"
#include "query_snippet_controller.hpp"
#include "export_paths.hpp"
#include "navigation_pane.hpp"
#include "data_pane.hpp"
#include "metadata_controller.hpp"
#include "query_pane.hpp"
#include "mysql_event_dialog.hpp"
#include "scheduled_jobs_dialog.hpp"
#include "quesail/database_tools.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QHash>
#include <QJsonValue>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include "message_dialog.hpp"
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollBar>
#include <QShortcut>
#include <QSet>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QThreadPool>
#include <algorithm>
#include <cmath>
#include <functional>

namespace {
using quesail::DatabaseKind;
using Icon = quesail::ui::QuickActionIcon;

QString queryFileName(QString name) {
    name = name.trimmed();
    if (name.endsWith(".sql", Qt::CaseInsensitive)) name.chop(4);
    if (name.isEmpty() || name.startsWith('.') || name.size() > 140 ||
        name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")))
        return {};
    return name + ".sql";
}

QString askQueryName(QWidget* parent, const QString& initial = {}) {
    bool accepted = false;
    const auto name = QInputDialog::getText(parent, "查询名称", "名称", QLineEdit::Normal, initial, &accepted);
    if (!accepted || name.trimmed().isEmpty()) return {};
    const auto file = queryFileName(name);
    if (file.isEmpty())
        quesail::ui::MessageDialog::warning(parent, "查询名称无效", "请输入不包含路径或保留字符的名称。");
    return file;
}

class QueryLibrary final : public WorkspacePane {
public:
    static constexpr int previewColumn = 4;
    enum class EntryKind { All, File, Snippet };
    struct Selection {
        QString key;
        EntryKind kind = EntryKind::File;
    };

    QueryLibrary(const QString& id, const QString& db, const QString& schemaName, QDir directory,
                 QuerySnippetController& controller, bool canUseSnippets)
        : schema(schemaName), folder(std::move(directory)), controller(controller), canUseSnippets(canUseSnippets) {
        profileId = id;
        database = db;
        setObjectName("queryLibrary");
    }
    QJsonObject sessionState() const override {
        return {{"kind", "queryLibrary"}, {"profileId", profileId}, {"database", database},
                {"schema", schema}, {"group", groups->currentIndex() > 0
                    ? QJsonValue(groups->currentData().toString()) : QJsonValue{}}};
    }
    bool scoped(const quesail::QueryFileGroup& file) const {
        return file.profileId == profileId && file.database == database && file.schema == schema;
    }
    void populateGroups(quesail::ui::ContextSelect& picker, bool filter) const {
        if (filter) picker.addItem("全部分组");
        picker.addItem("未分组", QString{});
        const auto& library = controller.library();
        const auto icon = quesail::ui::quickActionIcon(Icon::Folder, false);
        for (const auto& group : library.groups)
            if (group.profileId == profileId && group.database == database)
                picker.addTreeItem(icon, group.name, library.groupPath(group.id), group.id, group.parentId);
    }
    void assignFileGroup(const QString& name, const QString& group, quesail::QuerySnippetLibrary& library) const {
        library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
            [&](const auto& entry) { return scoped(entry) && entry.fileName == name; }), library.files.end());
        if (!group.isEmpty()) library.files.push_back({profileId, database, schema, name, group});
    }
    void refreshGroups() {
        const auto current = groups->currentData();
        const QSignalBlocker blocker(groups);
        groups->clear();
        populateGroups(*groups, true);
        groups->setCurrentIndex(qMax(0, groups->findData(current)));
    }
    void refresh(Selection preferred) {
        const auto& library = controller.library();
        const auto text = filter->text().trimmed();
        const auto type = static_cast<EntryKind>(types->currentData().toInt());
        QSet<QString> visibleGroups;
        if (groups->currentIndex() > 0) {
            const auto selected = groups->currentData().toString();
            visibleGroups.insert(selected);
            if (!selected.isEmpty()) {
                for (int depth = 1; depth < 3; ++depth)
                    for (const auto& group : library.groups)
                        if (visibleGroups.contains(group.parentId)) visibleGroups.insert(group.id);
            }
        }
        const auto matchesGroup = [&](const QString& group) {
            return visibleGroups.isEmpty() || visibleGroups.contains(group);
        };

        model->removeRows(0, model->rowCount());
        int selected = 0;
        const auto append = [&](Selection entry, const QString& name, const QString& group,
                                const QString& detail, const QString& modified) {
            if (entry.key == preferred.key && entry.kind == preferred.kind) selected = model->rowCount();
            const bool snippet = entry.kind == EntryKind::Snippet;
            auto* item = new QStandardItem(quesail::ui::quickActionIcon(snippet ? Icon::Outline : Icon::Query, false), name);
            item->setData(entry.key, Qt::UserRole);
            item->setData(static_cast<int>(entry.kind), Qt::UserRole + 1);
            item->setData(group, Qt::UserRole + 2);
            item->setToolTip(Qt::convertFromPlainText(detail));
            auto* preview = new QStandardItem(quesail::ui::quickActionIcon(Icon::Views, false), "预览");
            preview->setAccessibleText(QString("预览 %1 的 SQL").arg(name));
            model->appendRow({item, new QStandardItem(snippet ? "查询片段" : "SQL 文件"),
                              new QStandardItem(group.isEmpty() ? QString("未分组") : library.groupPath(group)),
                              new QStandardItem(modified), preview});
        };
        if (type != EntryKind::Snippet) {
            QHash<QString, QString> fileGroups;
            for (const auto& file : library.files)
                if (scoped(file)) fileGroups.insert(file.fileName, file.groupId);
            for (const auto& file : folder.entryInfoList({"*.sql"}, QDir::Files | QDir::NoSymLinks,
                                                          QDir::Name | QDir::IgnoreCase)) {
                const auto group = fileGroups.value(file.fileName());
                if (file.fileName().contains(text, Qt::CaseInsensitive) && matchesGroup(group))
                    append({file.fileName(), EntryKind::File}, file.completeBaseName(), group,
                           file.absoluteFilePath(), file.lastModified().toString("yyyy-MM-dd HH:mm"));
            }
        }
        if (type != EntryKind::File && canUseSnippets) {
            for (const auto& snippet : library.snippets)
                if (!snippet.archived && snippet.profileId == profileId && snippet.database == database &&
                    matchesGroup(snippet.groupId) && (snippet.name.contains(text, Qt::CaseInsensitive) ||
                    snippet.description.contains(text, Qt::CaseInsensitive)))
                    append({snippet.id, EntryKind::Snippet}, snippet.name, snippet.groupId, snippet.description, {});
        }
        if (model->rowCount()) {
            grid->selectRow(selected);
            if (!preferred.key.isEmpty()) grid->scrollTo(model->index(selected, 0));
        }
        hint->setText(model->rowCount() ? QString("%1 条查询").arg(model->rowCount())
                                       : "没有匹配的查询");
    }
    void refresh() { refresh(selection()); }
    void showFile(const QString& name) {
        refresh({name, EntryKind::File});
        if (selection().kind == EntryKind::File && selection().key == name) return;
        const QSignalBlocker typeBlock(types), groupBlock(groups), filterBlock(filter);
        types->setCurrentIndex(0);
        groups->setCurrentIndex(0);
        if (!name.contains(filter->text().trimmed(), Qt::CaseInsensitive)) filter->clear();
        refresh({name, EntryKind::File});
    }
    QModelIndex selectedIndex() const { return grid->currentIndex().siblingAtColumn(0); }
    Selection selection() const {
        return entryAt(selectedIndex());
    }
    Selection entryAt(const QModelIndex& index) const {
        if (!index.isValid()) return {};
        const auto item = index.siblingAtColumn(0);
        return {item.data(Qt::UserRole).toString(), static_cast<EntryKind>(item.data(Qt::UserRole + 1).toInt())};
    }

    QString schema;
    QDir folder;
    QuerySnippetController& controller;
    bool canUseSnippets;
    QStandardItemModel* model = nullptr;
    quesail::ui::ObjectGrid* grid = nullptr;
    quesail::ui::TextInput* filter = nullptr;
    quesail::ui::Select* types = nullptr;
    quesail::ui::ContextSelect* groups = nullptr;
    QLabel* hint = nullptr;
};

class QuerySqlPreview final : public QFrame {
public:
    QuerySqlPreview(QueryLibrary& library, DatabaseKind driver)
        : QFrame(&library), library_(library) {
        setObjectName("querySqlPreview");
        setStyleSheet(R"(
            QFrame#querySqlPreview { background:#fff; border:1px solid #bacddd; border-radius:8px; }
            QLabel#querySqlPreviewTitle { font-weight:600; }
            QPlainTextEdit#querySqlPreviewEditor { border:1px solid #dbe5ed; border-radius:4px; }
        )");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 8, 10, 10);
        layout->setSpacing(6);
        auto* header = new QHBoxLayout;
        title_ = new QLabel(this);
        title_->setObjectName("querySqlPreviewTitle");
        title_->setTextFormat(Qt::PlainText);
        title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        header->addWidget(title_, 1);
        copy_ = new quesail::ui::Button("复制 SQL", "copyQueryPreview", Icon::Copy, this);
        copy_->setFocusPolicy(Qt::StrongFocus);
        header->addWidget(copy_);
        layout->addLayout(header);
        editor_ = new SqlReadOnlyView(this);
        editor_->setObjectName("querySqlPreviewEditor");
        editor_->setAccessibleName("SQL 预览");
        editor_->setDatabaseKind(driver);
        editor_->setFormattingEnabled(false);
        editor_->setContextMenuPolicy(Qt::NoContextMenu);
        layout->addWidget(editor_, 1);
        status_ = new QLabel(this);
        status_->setObjectName("muted");
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        layout->addWidget(status_);

        openDelay_.setSingleShot(true);
        openDelay_.setInterval(280);
        closeDelay_.setSingleShot(true);
        closeDelay_.setInterval(260);
        connect(&openDelay_, &QTimer::timeout, this, [this] { present(pending_); });
        connect(&closeDelay_, &QTimer::timeout, this, [this] {
            if (!underMouse()) dismiss();
        });
        connect(copy_, &QToolButton::clicked, this, [this] {
            QApplication::clipboard()->setText(sql_);
            copy_->setText("已复制");
        });
        auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        escape->setContext(Qt::WidgetWithChildrenShortcut);
        connect(escape, &QShortcut::activated, this, [this] {
            dismiss();
            library_.grid->setFocus();
        });

        auto* grid = library_.grid;
        viewport_ = grid->viewport();
        viewport_->setMouseTracking(true);
        grid->installEventFilter(this);
        viewport_->installEventFilter(this);
        library_.installEventFilter(this);
        installEventFilter(this);
        connect(grid, &QTableView::clicked, this, [this](const QModelIndex& index) { present(index); });
        connect(grid, &QTableView::activated, this, [this](const QModelIndex& index) {
            if (!isTrigger(index)) return;
            present(index);
            if (isVisible()) editor_->setFocus(Qt::OtherFocusReason);
        });
        connect(grid->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { dismiss(); });
        connect(grid->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] { dismiss(); });
        connect(library_.model, &QAbstractItemModel::rowsAboutToBeRemoved, this, [this] { dismiss(); });
        hide();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == viewport_ && event->type() == QEvent::MouseMove) {
            const auto index = library_.grid->indexAt(static_cast<QMouseEvent*>(event)->pos());
            const bool preview = isTrigger(index);
            if (preview) {
                viewport_->setCursor(Qt::PointingHandCursor);
                closeDelay_.stop();
                if (index == current_) cancelPending();
                else if (index != pending_) {
                    pending_ = index;
                    openDelay_.start();
                }
            } else {
                viewport_->unsetCursor();
                leaveTrigger();
            }
        } else if (event->type() == QEvent::Leave && (watched == viewport_ || watched == this)) {
            if (watched == viewport_) viewport_->unsetCursor();
            leaveTrigger();
        } else if (watched == this && event->type() == QEvent::Enter) {
            cancelPending();
            closeDelay_.stop();
        } else if (watched == &library_ && (event->type() == QEvent::Hide || event->type() == QEvent::Resize)) {
            dismiss();
        } else if (watched == library_.grid && event->type() == QEvent::KeyPress && isVisible() &&
                   static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            dismiss();
            return true;
        }
        return false;
    }

private:
    static bool isTrigger(const QModelIndex& index) {
        return index.isValid() && index.column() == QueryLibrary::previewColumn;
    }

    void cancelPending() {
        pending_ = QPersistentModelIndex{};
        openDelay_.stop();
    }

    void leaveTrigger() {
        cancelPending();
        if (isVisible() && !closeDelay_.isActive()) closeDelay_.start();
    }

    void dismiss() {
        cancelPending();
        closeDelay_.stop();
        current_ = QPersistentModelIndex{};
        sql_.clear();
        ++request_;
        hide();
    }

    void present(const QModelIndex index) {
        if (!isTrigger(index) || !library_.isVisible()) return;
        cancelPending();
        closeDelay_.stop();
        if (isVisible() && current_ == index) return;

        const auto cell = library_.grid->visualRect(index).intersected(library_.grid->viewport()->rect());
        if (cell.isEmpty()) return;
        const QRect anchor(library_.grid->viewport()->mapTo(&library_, cell.topLeft()), cell.size());
        const auto area = library_.rect().adjusted(8, 8, -8, -8);
        const int below = area.bottom() - anchor.bottom(), above = anchor.top() - area.top();
        const bool useBelow = below >= 296 || below >= above;
        const int width = qMin(560, area.width()), height = qMin(296, (useBelow ? below : above) - 4);
        if (width < 180 || height < 104) return;
        setGeometry(qBound(area.left(), anchor.right() - width + 1, area.right() - width + 1),
                    useBelow ? anchor.bottom() + 4 : anchor.top() - height - 4, width, height);
        const auto name = index.siblingAtColumn(0).data().toString();
        title_->setText(title_->fontMetrics().elidedText(name, Qt::ElideRight, width - 132));
        title_->setToolTip(name);
        current_ = index;
        sql_.clear();
        copy_->setText("复制 SQL");
        copy_->setEnabled(false);
        editor_->setSourceSql({});
        status_->setText("正在读取 SQL…");
        status_->show();
        raise();
        show();

        const auto entry = library_.entryAt(index);
        const auto request = ++request_;
        if (entry.kind == QueryLibrary::EntryKind::Snippet) {
            const auto& snippets = library_.controller.library().snippets;
            const auto snippet = std::find_if(snippets.cbegin(), snippets.cend(),
                [&](const auto& candidate) { return candidate.id == entry.key; });
            if (snippet != snippets.cend()) showSql(snippet->sql);
            else showSql({}, "查询片段已不可用");
            return;
        }

        const auto path = library_.folder.filePath(entry.key);
        QThreadPool::globalInstance()->start([guard = QPointer<QuerySqlPreview>(this), request, path] {
            QString sql, notice;
            bool copyable = true;
            try {
                const QFileInfo file(path);
                if (!file.isFile() || file.isSymLink()) throw std::runtime_error("查询文件已不可用");
                if (file.size() > quesail::defaultScriptBytes) {
                    sql = quesail::readScriptPrefix(path);
                    notice = "文件超过 4 MiB，仅预览开头。打开 SQL 文件可查看全文。";
                    copyable = false;
                } else {
                    sql = quesail::readScriptDocument(path).text;
                }
            } catch (const std::exception& error) {
                notice = QString::fromUtf8(error.what());
            }
            QMetaObject::invokeMethod(qApp, [guard, request, sql, notice, copyable] {
                if (guard && guard->request_ == request) guard->showSql(sql, notice, copyable);
            }, Qt::QueuedConnection);
        });
    }

    void showSql(const QString& sql, QString notice = {}, bool copyable = true) {
        constexpr int previewLimit = 16000;
        auto visibleSql = sql.left(previewLimit);
        if (sql.size() > previewLimit) {
            if (visibleSql.at(visibleSql.size() - 1).isHighSurrogate()) visibleSql.chop(1);
            if (notice.isEmpty()) notice = "仅显示 SQL 开头，复制可获取全文。";
        }
        if (sql.isEmpty() && notice.isEmpty()) notice = "此查询没有 SQL 内容。";
        sql_ = copyable ? sql : QString{};
        copy_->setEnabled(!sql_.isEmpty());
        editor_->setSourceSql(visibleSql);
        status_->setText(notice);
        status_->setVisible(!notice.isEmpty());
    }

    QueryLibrary& library_;
    QPointer<QWidget> viewport_;
    QLabel *title_, *status_;
    QToolButton* copy_;
    SqlReadOnlyView* editor_;
    QTimer openDelay_, closeDelay_;
    QPersistentModelIndex pending_, current_;
    QString sql_;
    quint64 request_ = 0;
};

QString selectedGroup(QWidget& parent, const QueryLibrary& library) {
    quesail::ui::Dialog dialog(&parent);
    dialog.setWindowTitle("移动到查询分组");
    auto* layout = new QVBoxLayout(&dialog);
    auto* picker = new quesail::ui::ContextSelect(&dialog, quesail::ui::ContextSelect::View::Tree);
    picker->setObjectName("moveQueryGroup");
    picker->setSearchPlaceholder("搜索分组…");
    library.populateGroups(*picker, false);
    picker->setCurrentIndex(qMax(0, picker->findData(library.selectedIndex().data(Qt::UserRole + 2))));
    layout->addWidget(picker);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("移动");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return {};
    const auto group = picker->currentData().toString();
    return group.isEmpty() ? QStringLiteral("") : group;
}

void createLibraryQuery(QueryLibrary& library, const ApplicationSettings& settings,
                        const quesail::ConnectionProfile* profile, quesail::MetadataSnapshotPtr metadata,
                        const QString& storePath) {
    quesail::ui::Dialog dialog(&library);
    dialog.setObjectName("newLibraryQueryDialog");
    dialog.setWindowTitle("新建查询语句");
    dialog.resize(720, 470);
    auto* layout = new QVBoxLayout(&dialog);
    auto* fields = new QFormLayout;
    auto* name = new quesail::ui::TextInput;
    name->setObjectName("newLibraryQueryName");
    fields->addRow("名称", name);
    layout->addLayout(fields);

    auto* editor = new SqlEditor(&dialog);
    editor->setObjectName("newLibraryQuerySql");
    editor->setAccessibleName("SQL 语句");
    editor->setPlaceholderText("输入 SQL…");
    if (profile) editor->setDatabaseContext(*profile, library.database, library.schema);
    editor->setMetadataSnapshot(std::move(metadata));
    editor->setQuerySafetyPolicy(settings.querySafety);
    editor->applyPreferences(settings.editorFontSize, settings.editorIndentWidth, settings.editorWordWrap,
                             settings.editorCompletion, settings.completionMinPrefix);
    layout->addWidget(editor, 1);

    auto* error = new QLabel;
    error->setObjectName("newLibraryQueryError");
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto* buttons = new quesail::ui::FormButtons(&dialog);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setEnabled(false);
    layout->addWidget(buttons);
    const auto edited = [=] {
        error->hide();
        save->setEnabled(!name->text().trimmed().isEmpty() && !editor->document()->isEmpty());
    };
    QObject::connect(name, &QLineEdit::textChanged, &dialog, edited);
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dialog, edited);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QString savedName;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto filename = queryFileName(name->text());
        try {
            if (filename.isEmpty()) throw std::runtime_error("请输入不含路径或保留字符的名称（最多 140 个字符）。");
            if (editor->document()->characterCount() - 1 > quesail::defaultScriptBytes)
                throw std::runtime_error("SQL 文本超过 4 MiB");
            const auto sql = editor->toPlainText();
            if (sql.trimmed().isEmpty()) throw std::runtime_error("请输入 SQL 语句。");
            if (!library.folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            // Publish a complete file without replacing a name created elsewhere during the save.
            QTemporaryDir staging(library.folder.filePath(".new-query-XXXXXX"));
            if (!staging.isValid()) throw std::runtime_error(staging.errorString().toStdString());
            QFile file(staging.filePath("statement.sql"));
            quesail::writeScriptDocument({}, file.fileName(), sql);
            const auto target = library.folder.filePath(filename);
            if (!file.rename(target)) {
                const QFileInfo info(target);
                if (info.exists() || info.isSymLink()) throw std::runtime_error("查询库中已有同名文件");
                throw std::runtime_error(file.errorString().toStdString());
            }
            const auto group = library.groups->currentData().toString();
            if (!group.isEmpty()) {
                try {
                    quesail::updateQuerySnippets(storePath,
                        [&](auto& data) { library.assignFileGroup(filename, group, data); });
                } catch (...) {
                    if (!file.rename(staging.filePath("statement.sql")))
                        throw std::runtime_error("分组未保存，SQL 文件已保存在查询库的未分组列表中。");
                    throw;
                }
            }
            savedName = filename;
            dialog.accept();
        } catch (const std::exception& e) {
            error->setText(QString::fromUtf8(e.what()));
            error->show();
        }
    });
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted) return;
    try {
        library.controller.reload();
    } catch (const std::exception& e) {
        quesail::ui::MessageDialog::warning(&library, "刷新查询库失败", QString::fromUtf8(e.what()));
    }
    library.showFile(savedName);
}

class ResultChart final : public QWidget {
public:
    explicit ResultChart(quesail::QueryResult result) : values(std::move(result)) { setMinimumSize(520, 310); }
    void setColumns(int category, int metric) { labelColumn = category; valueColumn = metric; update(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#ffffff"));
        struct Bar { QString label; double value; };
        QVector<Bar> bars;
        double low = 0, high = 0;
        for (const auto& row : values.rows) {
            const auto cell = row.value(valueColumn);
            bool ok = false;
            const auto number = cell.toDouble(&ok);
            if (ok && !cell.isNull() && std::isfinite(number)) {
                const auto label = row.value(labelColumn);
                bars.push_back({label.isNull() ? QString("NULL") : label.toString(), number});
                low = std::min(low, number); high = std::max(high, number);
            }
            if (bars.size() == 24) break;
        }
        painter.setPen(QColor("#344d64"));
        if (bars.isEmpty()) {
            painter.drawText(rect(), Qt::AlignCenter, "所选数值列没有可绘制的数据");
            return;
        }
        const auto left = 158.0, right = double(width() - 78);
        const auto extent = std::max(std::abs(low), std::abs(high));
        const auto scaledLow = extent > 0 ? low / extent : 0.0;
        const auto span = extent > 0 ? high / extent - scaledLow : 1.0;
        const auto position = [&](double value) {
            return left + ((extent > 0 ? value / extent : 0.0) - scaledLow) / span * (right - left);
        };
        const auto zero = position(0);
        const auto step = (height() - 20.0) / bars.size();
        painter.setPen(QPen(QColor("#cbd7e3"), 1));
        painter.drawLine(QLineF(zero, 6, zero, height() - 6));
        for (int i = 0; i < bars.size(); ++i) {
            const auto& bar = bars[i];
            const auto y = 10 + i * step, x = position(bar.value);
            painter.setPen(QColor("#344d64"));
            painter.drawText(QRectF(8, y, 140, step), Qt::AlignRight | Qt::AlignVCenter,
                             fontMetrics().elidedText(bar.label, Qt::ElideRight, 140));
            painter.fillRect(QRectF(std::min(zero, x), y + step * .18, std::max(1.0, std::abs(zero - x)), step * .64),
                             bar.value < 0 ? QColor("#9c5391") : QColor("#167f7a"));
            painter.drawText(QRectF(right + 8, y, 62, step), Qt::AlignRight | Qt::AlignVCenter,
                             QString::number(bar.value, 'g', 6));
        }
    }
private:
    quesail::QueryResult values;
    int labelColumn = 0, valueColumn = 0;
};
}

quesail::CatalogNode MainWindow::quickEntryContext(QString& profileId) const {
    quesail::CatalogNode context;
    if (auto* selected = navigation_->currentItem()) {
        profileId = selected->data(0, Qt::UserRole).toString();
        context = selected->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        for (auto* item = selected->parent(); item; item = item->parent()) {
            const auto parent = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            if (context.database.isEmpty()) context.database = parent.database;
            if (context.schema.isEmpty()) context.schema = parent.schema;
        }
    }
    if (profileId.isEmpty()) {
        if (const auto* current = dynamic_cast<WorkspacePane*>(tabs_->currentWidget())) {
            profileId = current->profileId;
            context.database = current->database;
            if (const auto* query = dynamic_cast<const QueryPane*>(current)) context.schema = query->schema;
        }
        if (profileId.isEmpty()) profileId = connection_->currentData().toString();
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == profileId; });
    if (profile != profiles_.cend() && profile->driver != DatabaseKind::SQLite && context.database.isEmpty())
        context.database = profile->database;
    if (profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        // The connection already identifies the file; the tree may display a friendly database name.
        context.database.clear();
        context.schema.clear();
    }
    return context;
}

void MainWindow::openQueryLibraryFile(const QString& id, const QString& database, const QString& schema,
                                      const QString& file) {
    const QDir directory(quesail::queryLibraryDirectory(dataDirectory_, id, database, schema));
    const QFileInfo info(directory.filePath(file));
    if (file!=info.fileName() || !info.isFile() || info.isSymLink()) {
        status_->setText("查询文件已不可用，请刷新查询库。");
        return;
    }
    const auto canonical = info.canonicalFilePath();
    if (canonical.isEmpty()) {
        status_->setText("查询文件已不可用，请刷新查询库。");
        return;
    }
    for (int i=0; i<tabs_->count(); ++i)
        if (auto* query=dynamic_cast<QueryPane*>(tabs_->widget(i)); query && query->script.path==canonical) {
            tabs_->setCurrentIndex(i);
            return;
        }
    newQuery({}, id, database, quesail::WorkspaceTabKind::Query, schema, true);
    currentPane()->openScriptFile(canonical);
}

void MainWindow::openQueryLibrary(const QString& requestedId, const QString& requestedDb,
                                  const QString& requestedSchema, const QString& requestedGroup) {
    auto id = requestedId;
    auto db = requestedDb;
    auto schema = requestedSchema;
    if (id.isEmpty()) {
        const auto context = quickEntryContext(id);
        db = context.database;
        schema = context.schema;
    }
    if (id.isEmpty()) { status_->setText("请先选择数据库连接"); return; }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&id](const auto& entry) { return entry.id == id; });
    if (profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        db.clear();
        schema.clear();
    }
    const auto selectGroup = [&requestedGroup](QueryLibrary* pane) {
        if (!requestedGroup.isNull())
            pane->groups->setCurrentIndex(qMax(0, pane->groups->findData(requestedGroup)));
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* pane = dynamic_cast<QueryLibrary*>(tabs_->widget(i));
            pane && pane->profileId == id && pane->database == db && pane->schema == schema) {
            selectGroup(pane);
            pane->refresh();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    const bool supportsSnippets = profile != profiles_.cend() && quesail::isMySqlFamily(profile->driver) && !db.isEmpty();
    const auto storePath = quesail::localStorePath(dataDirectory_);
    auto* pane = new QueryLibrary(id, db, schema, QDir(quesail::queryLibraryDirectory(dataDirectory_, id, db, schema)),
                                  *snippets_, supportsSnippets);
    auto* layout = new QVBoxLayout(pane);
    auto* tools = new quesail::ui::OverflowStrip;
    auto* row = tools->row();
    quesail::ui::compactToolbarRow(row, 0, 0, 0);
    auto* open = new quesail::ui::Button("打开", "openSavedQuery", Icon::Open);
    auto* create = new quesail::ui::Button("新建查询语句", "newLibraryQuery", Icon::NewQuery);
    auto* createSnippet = new quesail::ui::Button("新建片段", "newLibrarySnippet", Icon::Outline);
    auto* import = new quesail::ui::Button("导入 SQL", "importSavedQuery", Icon::Import);
    auto* rename = new quesail::ui::Button("重命名", "renameSavedQuery", Icon::Edit);
    auto* move = new quesail::ui::Button("移动到分组", "moveSavedQuery", Icon::Folder);
    auto* remove = new quesail::ui::Button("移到废纸篓", "removeSavedQuery", Icon::Remove);
    auto* createGroup = new quesail::ui::Button("新建分组", "newLibraryGroup", Icon::NewFolder);
    auto* renameGroup = new quesail::ui::Button("重命名分组", "renameLibraryGroup", Icon::Edit);
    auto* removeGroup = new quesail::ui::Button("删除空分组", "removeLibraryGroup", Icon::Remove);
    auto* archived = new quesail::ui::Button("已归档片段", "archivedLibrarySnippets", Icon::Backup);
    for (auto* snippetAction : {createSnippet, archived})
        snippetAction->setProperty("overflowExcluded", !supportsSnippets);
    const QList<QToolButton*> actions{open, create, createSnippet, import, rename, move, remove, createGroup,
                                      renameGroup, removeGroup, archived};
    for (auto* button : actions) row->addWidget(button);
    row->addStretch();
    tools->complete(actions);
    layout->addWidget(tools);

    auto* filters = new QHBoxLayout;
    pane->filter = new quesail::ui::TextInput;
    pane->filter->setObjectName("queryLibrarySearch");
    pane->filter->setPlaceholderText(supportsSnippets ? "搜索查询名称或片段描述" : "搜索查询名称");
    pane->filter->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    filters->addWidget(pane->filter, 1);
    pane->types = new quesail::ui::Select;
    pane->types->setObjectName("queryLibraryType");
    pane->types->addItem("全部类型", static_cast<int>(QueryLibrary::EntryKind::All));
    pane->types->addItem("SQL 文件", static_cast<int>(QueryLibrary::EntryKind::File));
    if (supportsSnippets)
        pane->types->addItem("查询片段", static_cast<int>(QueryLibrary::EntryKind::Snippet));
    filters->addWidget(pane->types);
    pane->types->setVisible(supportsSnippets);
    pane->groups = new quesail::ui::ContextSelect(nullptr, quesail::ui::ContextSelect::View::Tree);
    pane->groups->setObjectName("queryLibraryGroup");
    pane->groups->setSearchPlaceholder("搜索查询分组…");
    pane->groups->setMinimumWidth(120);
    pane->groups->setMaximumWidth(300);
    pane->populateGroups(*pane->groups, true);
    selectGroup(pane);
    filters->addWidget(pane->groups);
    layout->addLayout(filters);
    pane->grid = new quesail::ui::ObjectGrid;
    pane->grid->setObjectName("savedQueriesGrid");
    pane->grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    pane->grid->setSelectionMode(QAbstractItemView::SingleSelection);
    pane->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pane->model = new QStandardItemModel(pane->grid);
    pane->model->setHorizontalHeaderLabels({"名称", "类型", "分组", "修改时间", "SQL"});
    pane->grid->setModel(pane->model);
    pane->grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    pane->grid->setColumnWidth(1, 98);
    pane->grid->setColumnWidth(2, 158);
    pane->grid->setColumnWidth(3, 156);
    pane->grid->setColumnWidth(QueryLibrary::previewColumn, 92);
    layout->addWidget(pane->grid);
    new QuerySqlPreview(*pane, profile == profiles_.cend() ? DatabaseKind::PostgreSQL : profile->driver);
    pane->hint = new QLabel;
    pane->hint->setObjectName("muted");
    layout->addWidget(pane->hint);
    const auto openSelected = [this, pane, id, db, schema] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->edit(id, db, {}, {}, selected.key);
            return;
        }
        openQueryLibraryFile(id, db, schema, selected.key);
    };
    const auto editableSelection = [this, pane] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty() || selected.kind != QueryLibrary::EntryKind::File) return QString{};
        const auto path = QFileInfo(pane->folder.filePath(selected.key)).canonicalFilePath();
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i)); query && !path.isEmpty() && query->script.path == path) {
                status_->setText("请先关闭正在编辑该查询的标签页");
                return QString{};
            }
        return selected.key;
    };
    const auto updateActions = [=] {
        const auto selected = pane->selection();
        const bool hasEntry = !selected.key.isEmpty();
        const bool snippet = selected.kind == QueryLibrary::EntryKind::Snippet;
        open->setEnabled(hasEntry);
        rename->setEnabled(hasEntry && !snippet);
        move->setEnabled(hasEntry && pane->groups->count() > 2);
        remove->setEnabled(hasEntry);
        remove->setText(snippet ? "归档片段" : "移到废纸篓");
        remove->setIcon(quesail::ui::quickActionIcon(snippet ? Icon::Backup : Icon::Remove, false));
        const bool hasGroup = !pane->groups->currentData().toString().isEmpty();
        renameGroup->setEnabled(hasGroup);
        removeGroup->setEnabled(hasGroup);
    };
    connect(pane->grid->selectionModel(), &QItemSelectionModel::currentChanged, pane, updateActions);
    connect(open, &QToolButton::clicked, pane, openSelected);
    connect(pane->grid, &QTableView::doubleClicked, pane, [pane, openSelected](const QModelIndex& index) {
        if (index.column() == QueryLibrary::previewColumn) return;
        pane->grid->afterDoubleClick(index, [openSelected](const QModelIndex&) { openSelected(); });
    });
    connect(create, &QToolButton::clicked, pane, [this, pane, storePath] {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [pane](const auto& item) { return item.id == pane->profileId; });
        auto metadata = profile == profiles_.cend() ? quesail::MetadataSnapshotPtr{}
            : metadata_->snapshot(*profile, pane->database, pane->schema);
        createLibraryQuery(*pane, preferences_, profile == profiles_.cend() ? nullptr : &*profile,
                           std::move(metadata), storePath);
    });
    connect(createSnippet, &QToolButton::clicked, pane, [this, pane] {
        snippets_->edit(pane->profileId, pane->database, pane->groups->currentData().toString());
    });
    connect(createGroup, &QToolButton::clicked, pane, [this, pane] {
        const auto group = snippets_->createGroup(pane->profileId, pane->database, pane->groups->currentData().toString());
        if (!group.isEmpty()) pane->groups->setCurrentIndex(pane->groups->findData(group));
    });
    connect(renameGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->renameGroup(pane->groups->currentData().toString());
    });
    connect(removeGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->removeGroup(pane->groups->currentData().toString());
    });
    connect(archived, &QToolButton::clicked, pane, [this, pane] {
        snippets_->archived(pane->profileId, pane->database);
    });
    const auto refresh = [pane, updateActions] { pane->refresh(); updateActions(); };
    connect(pane->filter, &QLineEdit::textChanged, pane, refresh);
    connect(pane->groups, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(pane->types, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(snippets_, &QuerySnippetController::libraryChanged, pane, [pane, refresh] {
        pane->refreshGroups();
        refresh();
    });
    connect(move, &QToolButton::clicked, pane, [this, pane, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        const auto target = selectedGroup(*pane, *pane);
        if (target.isNull()) return;
        try {
            quesail::updateQuerySnippets(storePath, [&](auto& library) {
                if (selected.kind == QueryLibrary::EntryKind::Snippet) {
                    const auto item = std::find_if(library.snippets.begin(), library.snippets.end(),
                        [&](const auto& entry) { return entry.id == selected.key && !entry.archived; });
                    if (item == library.snippets.end()) throw std::runtime_error("查询片段已不可用");
                    item->groupId = target;
                } else {
                    const QFileInfo file(pane->folder.filePath(selected.key));
                    if (!file.isFile() || file.isSymLink()) throw std::runtime_error("查询文件已不可用");
                    pane->assignFileGroup(selected.key, target, library);
                }
            });
            snippets_->reload();
        } catch (const std::exception& e) { showError("移动查询失败", QString::fromUtf8(e.what())); }
    });
    connect(import, &QToolButton::clicked, pane, [this, pane] {
        const auto path = QFileDialog::getOpenFileName(this, "导入 SQL 到查询库", {}, "SQL 文件 (*.sql)");
        if (path.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(path).completeBaseName());
        if (name.isEmpty()) return;
        try {
            const auto document = quesail::readScriptDocument(path);
            if (!pane->folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            const auto target = pane->folder.filePath(name);
            if (QFileInfo::exists(target)) throw std::runtime_error("查询库中已有同名文件");
            quesail::writeScriptDocument(document, target, document.text, false);
            navigation_->refreshQueryLibraryTree();
            pane->showFile(name);
        } catch (const std::exception& e) { showError("导入查询失败", QString::fromUtf8(e.what())); }
    });
    connect(rename, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto old = editableSelection();
        if (old.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(old).completeBaseName());
        if (name.isEmpty() || name == old) return;
        if (!pane->folder.rename(old, name)) {
            showError("重命名失败", "同名查询已存在或查询库不可写。");
            return;
        }
        try {
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                [&](const auto& file) { return pane->scoped(file) && (file.fileName == old || file.fileName == name); })) {
                quesail::updateQuerySnippets(storePath, [&](auto& library) {
                    library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                        [&](const auto& file) { return pane->scoped(file) && file.fileName == name; }),
                        library.files.end());
                    for (auto& file : library.files)
                        if (pane->scoped(file) && file.fileName == old) file.fileName = name;
                });

            }
        } catch (const std::exception& e) {
            const bool restored = pane->folder.rename(name, old);
            showError("重命名失败", QString::fromUtf8(e.what()) +
                (restored ? QString{} : QString("\n文件现名为 %1，请在查询库中重新设置分组。").arg(name)));
            pane->refresh();
            return;
        }
        try {
            snippets_->reload();
        } catch (const std::exception& e) {
            showError("刷新查询库失败", QString::fromUtf8(e.what()));
        }
        pane->showFile(name);
    });
    connect(remove, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->archive(selected.key, true);
            return;
        }
        const auto name = editableSelection();
        if (name.isEmpty()) return;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        if (quesail::ui::MessageDialog::question(this, "移除查询", QString("将 %1 移到废纸篓？").arg(name),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto original = pane->folder.filePath(name);
        QString trashedPath;
        if (!QFile::moveToTrash(original, &trashedPath)) {
            showError("移除失败", "无法把查询文件移到废纸篓。");
            return;
        }
        try {
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                [&](const auto& entry) { return pane->scoped(entry) && entry.fileName == name; })) {
                quesail::updateQuerySnippets(storePath, [&](auto& library) {
                    pane->assignFileGroup(name, {}, library);
                });
                snippets_->reload();
            }
        } catch (const std::exception& e) {
            const bool restored = !trashedPath.isEmpty() && QFile::rename(trashedPath, original);
            showError("清理查询分组失败", QString::fromUtf8(e.what()) +
                (restored ? QString{} : QString("\n查询文件已移到废纸篓。")));
        }
#endif
        navigation_->refreshQueryLibraryTree();
        pane->refresh();
    });
    refresh();
    QStringList scope{connection_->itemText(connection_->findData(id))};
    if (!db.isEmpty()) scope << db;
    if (!schema.isEmpty() && schema != db) scope << schema;
    tabs_->setCurrentIndex(addWorkspaceTab(pane, "查询库 · " + scope.join(" / "),
                                          quesail::ui::objectIcon("querySnippets")));
}

void MainWindow::saveQueryInLibrary(QueryPane* query) {
    if (!query || query->kind != quesail::WorkspaceTabKind::Query || query->profileId.isEmpty()) {
        status_->setText("请先打开带数据库连接的查询编辑器"); return;
    }
    if (!query->scriptReady() || query->editor->largeDocument()) {
        status_->setText("请使用保存 SQL 将大文件写入磁盘");
        return;
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [query](const auto& p) { return p.id == query->profileId; });
    const bool sqlite = profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite;
    const auto database = sqlite ? QString{} : query->database;
    const auto schema = sqlite ? QString{} : query->schema;
    const QDir folder(quesail::queryLibraryDirectory(dataDirectory_, query->profileId, database, schema));
    const auto name = askQueryName(this, QFileInfo(query->script.path).completeBaseName());
    if (name.isEmpty()) return;
    try {
        if (!folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
        const auto path = folder.filePath(name);
        const auto document = quesail::writeScriptDocument(query->script, path, query->editor->toPlainText(), false);
        query->script = document;
        query->editor->document()->setModified(false);
        emit query->documentChanged();
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto* library = dynamic_cast<QueryLibrary*>(tabs_->widget(i));
                library && library->profileId == query->profileId && library->database == database &&
                library->schema == schema) library->refresh();
        navigation_->refreshQueryLibraryTree();
        status_->setText("已保存到查询库");
    } catch (const std::exception& e) { showError("保存到查询库失败", QString::fromUtf8(e.what())); }
}

MySqlAccountsPane *MainWindow::openMySqlAccounts(const QString &id, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || !quesail::supportsMySqlAccountWorkbench(profile->driver))
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = qobject_cast<MySqlAccountsPane *>(tabs_->widget(i));
        if (pane && pane->profileId == id) {
            tabs_->setCurrentIndex(i);
            if (readNow)
                pane->refresh();
            return pane;
        }
    }
    auto *pane = new MySqlAccountsPane(*profile, [this, id] {
        return databaseToolProfile(id, quesail::CatalogNode{});
    });
    const auto index = addWorkspaceTab(pane, profile->name + " · 用户与权限",
                                       quesail::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow)
        pane->refresh();
    return pane;
}

void MainWindow::attachEventEditor(EventEditorPane *pane, const QString &title, WorkspacePane *list,
                                   std::function<void()> refresh) {
    tabs_->setCurrentIndex(addWorkspaceTab(pane, title, quesail::ui::objectIcon("events")));
    pane->closeRequested = [this, pane] { requestCloseWorkspaceTab(pane); };
    pane->saved = [this, pane, list = QPointer<WorkspacePane>(list), refresh = std::move(refresh)] {
        const bool active = tabs_->currentWidget() == pane;
        requestCloseWorkspaceTab(pane);
        if (active && list)
            tabs_->setCurrentWidget(list);
        status_->setText("事件已保存");
        if (refresh)
            QTimer::singleShot(0, this, refresh);
    };
}

ScheduledJobsPane *MainWindow::openScheduledJobs(const QString &id, const quesail::CatalogNode &scope, bool readNow) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsScheduledJobs(found->driver))
        return nullptr;
    auto profile = quesail::scopeDatabase(*found, scope);
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *list = dynamic_cast<ScheduledJobsPane *>(tabs_->widget(i));
        if (list && list->profileId == id && list->database == profile.database &&
            list->property("eventSchema").toString() == scope.schema) {
            tabs_->setCurrentIndex(i);
            if (readNow) list->refresh();
            return list;
        }
    }

    auto *list = new ScheduledJobsPane(profile, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    list->setProperty("eventSchema", scope.schema);
    list->editRequested = [this, id, scope, list](const auto &job) { openScheduledJobEditor(id, scope, job, list); };
    tabs_->setCurrentIndex(addWorkspaceTab(list, quesail::scheduledJobsName(profile.driver) + " · 事件",
                                          quesail::ui::objectIcon("events")));
    if (readNow) list->refresh();
    return list;
}

void MainWindow::openScheduledJobEditor(const QString &id, const quesail::CatalogNode &scope,
                                       const quesail::ScheduledJob &job, ScheduledJobsPane *list,
                                       const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsScheduledJobs(found->driver)) return;
    auto profile = quesail::scopeDatabase(*found, scope);
    auto *pane = new ScheduledJobEditor(profile, job, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    pane->setProperty("eventSchema", scope.schema);
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, job.key.isEmpty() ? QString("新建事件") : "事件 · " + job.name, list,
        [list = QPointer<ScheduledJobsPane>(list)] { if (list) list->refresh(); });
}

void MainWindow::openMysqlEventEditor(const QString &id, const quesail::CatalogNode &scope,
                                     const quesail::MysqlEventDefinition &definition, QueryPane *list,
                                     const QString &listSql, const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !quesail::supportsMysqlEvents(found->driver)) return;
    auto profile = *found;
    profile.database = scope.database;
    auto target = scope;
    if (!definition.schema.isEmpty()) target.schema = definition.schema;
    auto *pane = new MysqlEventPane(profile, definition, service_, [this, id, target] { return databaseToolProfile(id, target); });
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, definition.draft.name.isEmpty() ? QString("新建事件") : "事件 · " + definition.draft.name, list,
        [this, list = QPointer<QueryPane>(list), listSql] { if (list) querySessions_->run(*list, listSql); });
}

bool MainWindow::restoreEventWorkspace(const QJsonObject &state) {
    const auto kind = state["kind"].toString();
    quesail::CatalogNode scope;
    scope.kind = "database";
    scope.database = state["database"].toString();
    scope.schema = state["schema"].toString();
    const auto id = state["profileId"].toString();
    if (kind == "mysqlEventEditor")
        openMysqlEventEditor(id, scope, MysqlEventPane::restoredDefinition(state), nullptr, {}, state);
    else if (kind == "mysqlEventList")
        openMysqlEventList(id, scope, false);
    else if (kind == "scheduledJobs")
        openScheduledJobs(id, scope, false);
    else if (kind == "scheduledJobEditor")
        openScheduledJobEditor(id, scope, ScheduledJobEditor::restoredJob(state), nullptr, state);
    else
        return false;
    return true;
}

ServerAccountsPane *MainWindow::openServerAccounts(const QString &id, const QString &requested, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || (quesail::accountEngine(profile->driver)==quesail::AccountEngine::None &&
        !quesail::isGenericJdbc(profile->driver)))
        return nullptr;
    if (quesail::supportsMySqlAccountWorkbench(profile->driver)) {
        openMySqlAccounts(id,readNow);
        return nullptr;
    }
    quesail::CatalogNode context;
    if (!quesail::usesOracleSql(profile->driver) && !quesail::isFileDatabase(profile->driver) &&
        !quesail::isRedisFamily(profile->driver))
        context.database=requested;
    const auto database=quesail::scopeDatabase(*profile,context).database;
    for (int i=0;i<tabs_->count();++i) {
        auto *pane=qobject_cast<ServerAccountsPane *>(tabs_->widget(i));
        if (!pane || pane->profileId!=id || pane->database!=database) continue;
        tabs_->setCurrentIndex(i);
        if (readNow) pane->refresh();
        return pane;
    }
    auto *pane=new ServerAccountsPane(*profile,database,[this,id,context] {
        return databaseToolProfile(id,context);
    });
    const auto index=addWorkspaceTab(pane,profile->name+
        (database.isEmpty() ? "" : " / "+database)+" · 用户与权限", quesail::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow) pane->refresh();
    return pane;
}

void MainWindow::browseServerObjects(bool events) {
    QString id;
    const auto context = quickEntryContext(id);
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
    if (profile == profiles_.cend()) { status_->setText("请先选择数据库连接"); return; }
    if (!events) {
        openServerAccounts(id, context.database);
    } else if (quesail::supportsScheduledJobs(profile->driver)) {
        openScheduledJobs(id, context, true);
    } else {
        openMysqlEventList(id, context, true);
    }
}

void MainWindow::openMysqlEventList(const QString &id, const quesail::CatalogNode &context, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend()) return;
    QString sql;
    switch (profile->driver) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::Dolt:
    case DatabaseKind::OceanBase:
        sql = "SELECT EVENT_SCHEMA, EVENT_NAME, STATUS, EVENT_TYPE, EXECUTE_AT, "
              "INTERVAL_VALUE, INTERVAL_FIELD, LAST_EXECUTED FROM information_schema.EVENTS "
              "WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME";
        if (context.database.isEmpty()) { status_->setText("请先选择要查看事件的数据库"); return; }
        break;
    case DatabaseKind::GBase8a:
        if (context.database.isEmpty()) { status_->setText("请先选择要查看事件的数据库"); return; }
        sql = "SHOW EVENTS";
        break;
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
        if (context.database.isEmpty()) { status_->setText("请先选择 B 兼容模式数据库"); return; }
        sql = context.schema.isEmpty() ? QString("SHOW EVENTS")
            : "SHOW EVENTS IN " + quesail::quoteIdentifier(context.schema, profile->driver);
        break;
    default: break;
    }
    const QString title = "事件";
    if (sql.isEmpty()) { status_->setText(quesail::databaseKindName(profile->driver) + " 暂无 " + title + " 列表入口"); return; }
    const auto kind = profile->driver;
    const auto attachActions = [this, id, context, kind, sql](QueryPane* list) {
        if (list->findChild<QWidget*>("serverObjectActions")) return;
        list->run->setText("刷新列表");
        quesail::ui::setButtonIcon(list->run, Icon::Refresh, Qt::white);
        auto* actions = new QWidget(list);
        actions->setObjectName("serverObjectActions");
        auto* tools = new QHBoxLayout(actions);
        quesail::ui::compactToolbarRow(tools, 3, 3);
        const auto add = [actions, tools](const QString& title, const QString& name, Icon icon,
                                          std::function<void()> handler) {
            auto* button = new quesail::ui::Button(title, name, icon);
            tools->addWidget(button);
            QObject::connect(button, &QToolButton::clicked, actions, std::move(handler));
        };
        const auto runChange = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString& statement) {
            newQuery(statement, id, context.database, quesail::WorkspaceTabKind::Query, context.schema);
            auto* operation = currentPane();
            querySessions_->run(*operation, statement);
            if (!operation->executing) return;
            const auto session = operation->sessionId;
            auto completion = std::make_shared<QMetaObject::Connection>();
            *completion = connect(&service_, &quesail::QueryService::completed, operation,
                [this, session, guard, sql, completion](const quesail::QueryOutcome& result) {
                    if (result.sessionId != session) return;
                    disconnect(*completion);
                    if (guard && result.result.error.isEmpty() && !result.result.cancelled)
                        QTimer::singleShot(0, guard, [this, guard, sql] { if (guard) querySessions_->run(*guard, sql); });
                });
        };
        if (quesail::supportsMysqlEvents(kind)) {
            const auto selectedEvent = [this, list, kind] {
                const auto selection = list->table->currentIndex();
                const auto &rows = list->model->result().rows;
                if (!selection.isValid() || selection.row() >= rows.size()) {
                    status_->setText("请先选中一个事件");
                    return QString{};
                }
                if (kind == DatabaseKind::GBase8a) {
                    const auto &columns = list->model->result().columns;
                    for (qsizetype i = 0; i < columns.size(); ++i)
                        if (columns[i].compare("Name", Qt::CaseInsensitive) == 0 ||
                            columns[i].compare("EVENT_NAME", Qt::CaseInsensitive) == 0)
                            return rows.at(selection.row()).value(i).toString();
                    status_->setText("服务器未返回事件名称");
                    return QString{};
                }
                return rows.at(selection.row()).value(quesail::usesGaussEvents(kind) ? 0 : 1).toString();
            };
            const auto selectedSchema = [list, context, kind] {
                if (!quesail::usesGaussEvents(kind) || !context.schema.isEmpty()) return context.schema;
                const auto row = list->table->currentIndex().row();
                return list->model->result().rows.value(row).value(1).toString();
            };
            const auto qualifiedEvent = [selectedEvent, selectedSchema, context, kind] {
                const auto name = selectedEvent();
                if (kind == DatabaseKind::OceanBase)
                    return name.isEmpty() ? QString{} : quesail::quoteIdentifier(name, kind);
                const auto scope = quesail::usesGaussEvents(kind) ? selectedSchema() : context.database;
                return name.isEmpty() || scope.isEmpty() ? QString{} :
                    quesail::quoteIdentifier(scope, kind) + "." + quesail::quoteIdentifier(name, kind);
            };
            const auto openDesigner = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString &name, const QString &schema) {
                auto found = std::find_if(profiles_.begin(), profiles_.end(),
                    [&](const auto &profile) { return profile.id == id; });
                if (found == profiles_.end())
                    return;
                if (found->readOnly && name.isEmpty()) {
                    status_->setText("只读连接无法新建事件");
                    return;
                }
                if (!promptPassword(*found) || !guard)
                    return;
                auto target = *found;
                target.database = context.database;
                const auto request = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!service_.readMysqlEvent(target, name, request, schema)) {
                    status_->setText("有数据库操作正在运行，请稍后重试");
                    return;
                }
                status_->setText("正在读取事件设置…");
                auto completion = std::make_shared<QMetaObject::Connection>();
                *completion = connect(&service_, &quesail::QueryService::mysqlEventCompleted, guard,
                    [this, id, context, request, completion, guard, sql](const QString &reply, const quesail::MysqlEventResult &result) {
                        if (reply != request)
                            return;
                        disconnect(*completion);
                        if (result.cancelled) {
                            status_->setText("已停止读取事件");
                            return;
                        }
                        if (!result.error.isEmpty()) {
                            showError("无法打开事件", result.error);
                            return;
                        }
                        status_->clear();
                        openMysqlEventEditor(id, context, result.definition, guard, sql);
                    });
            };
            add("新建事件", "newServerEvent", Icon::Add, [openDesigner, context] { openDesigner({}, context.schema); });
            const auto usesFormForDefinition = quesail::usesGaussEvents(kind) || kind == DatabaseKind::OceanBase ||
                kind == DatabaseKind::GBase8a;
            if (!usesFormForDefinition) add("查看定义", "viewServerEventDefinition", Icon::Document, [this, id, context, qualifiedEvent] {
                const auto name = qualifiedEvent();
                if (name.isEmpty())
                    return;
                const auto statement = "SHOW CREATE EVENT " + name;
                newQuery(statement, id, context.database, quesail::WorkspaceTabKind::Definition, context.schema);
                tabs_->setTabText(tabs_->currentIndex(), "事件定义");
                querySessions_->run(*currentPane(), statement);
            });
            if (kind != DatabaseKind::PolarDbXStandard)
                add(usesFormForDefinition ? "查看 / 编辑事件" : "编辑事件", "editServerEvent", Icon::Edit,
                [openDesigner, selectedEvent, selectedSchema] {
                const auto name = selectedEvent();
                if (!name.isEmpty())
                    openDesigner(name, selectedSchema());
            });
            const struct {
                QString title;
                QString command;
                Icon icon;
            } operations[] = {
                {"启用", "ENABLE", Icon::Check},
                {"停用", "DISABLE", Icon::Pause},
                {"删除", "DROP", Icon::Remove},
            };
            for (const auto& operation : operations) {
                if ((kind == DatabaseKind::OceanBase || kind == DatabaseKind::PolarDbXStandard ||
                     quesail::usesGaussEvents(kind)) && operation.command != "DROP")
                    continue;
                add(operation.title, "event" + operation.command, operation.icon, [this, qualifiedEvent, runChange, operation] {
                    const auto name = qualifiedEvent();
                    if (name.isEmpty()) return;
                    const auto note = operation.command == "ENABLE" ? "。启用后将按已有计划运行。" : "？";
                    if (quesail::ui::MessageDialog::question(this, operation.title + "事件",
                            operation.title + "事件 " + name + note,
                            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
                    runChange(operation.command == "DROP" ? "DROP EVENT " + name :
                              "ALTER EVENT " + name + " " + operation.command);
                });
            }
        }
        tools->addStretch();
        if (tools->count() > 1)
            static_cast<QVBoxLayout*>(list->layout())->insertWidget(2, actions);
        else actions->hide();
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i));
        if (query && query->kind == quesail::WorkspaceTabKind::Definition && query->profileId == id &&
            query->database == context.database && query->schema == context.schema && query->editor->toPlainText() == sql) {
            tabs_->setCurrentIndex(i);
            query->editor->setReadOnly(true);
            query->setProperty("mysqlEventList", true);
            attachActions(query);
            if (readNow) querySessions_->run(*query, sql);
            return;
        }
    }
    newQuery(sql, id, context.database, quesail::WorkspaceTabKind::Definition, context.schema);
    auto* query = currentPane();
    if (!query) return;
    query->editor->setReadOnly(true);
    query->setProperty("mysqlEventList", true);
    query->setProperty("queryBaseTitle", title);
    attachActions(query);
    tabs_->setTabText(tabs_->currentIndex(), title);
    if (readNow) querySessions_->run(*query, sql);
}

void MainWindow::showQuickBi() {
    quesail::QueryResult result;
    quesail::ui::ExportContext context;
    if (const auto* query = currentPane()) {
        const auto* grid = qobject_cast<QTableView*>(query->resultTabs->currentWidget());
        const auto* model = grid ? dynamic_cast<ResultModel*>(grid->model()) : query->model;
        if (model) result = model->displayedResult();
        context = query->resultExportContext;
    } else if (const auto* data = dynamic_cast<DataPane*>(tabs_->currentWidget())) {
        result = data->cachedRows();
        context = data->exportContext();
    }
    if (result.rows.isEmpty()) {
        auto* item = navigation_->currentItem();
        if (item && item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind == "table")
            tableTaskDialog(item, quesail::TableAction::BuildBI);
        else status_->setText("请先运行查询、加载数据页或选择一张表");
        return;
    }
    auto* dialog = new quesail::ui::Dialog(this);
    dialog->setObjectName("quickBiDialog");
    dialog->setWindowTitle("BI 图表");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 620);
    auto* layout = new QVBoxLayout(dialog);
    auto* tools = new QHBoxLayout;
    quesail::ui::compactToolbarRow(tools, 0, 0, 0);
    auto* category = new quesail::ui::Select;
    auto* metric = new quesail::ui::Select;
    category->setObjectName("biCategory");
    metric->setObjectName("biMetric");
    category->addItems(result.columns);
    metric->addItems(result.columns);
    for (int col = 0; col < result.columns.size(); ++col) {
        if (std::any_of(result.rows.cbegin(), result.rows.cend(), [col](const auto& row) {
            bool ok = false;
            const auto cell = row.value(col);
            const auto value = cell.toDouble(&ok);
            return ok && !cell.isNull() && std::isfinite(value);
        })) { metric->setCurrentIndex(col); break; }
    }
    tools->addWidget(new QLabel("分类列")); tools->addWidget(category, 1);
    tools->addWidget(new QLabel("数值列")); tools->addWidget(metric, 1);
    auto* save = new quesail::ui::Button("导出 PNG", "exportQuickBi");
    tools->addWidget(save);
    layout->addLayout(tools);
    auto* chart = new ResultChart(std::move(result));
    chart->setObjectName("quickResultChart");
    layout->addWidget(chart, 1);
    auto* info = new QLabel("图表使用当前缓存结果，最多绘制前 24 条有数值的记录。");
    info->setObjectName("muted");
    layout->addWidget(info);
    const auto update = [chart, category, metric] { chart->setColumns(category->currentIndex(), metric->currentIndex()); };
    connect(category, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(metric, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(save, &QToolButton::clicked, dialog, [this, dialog, chart, context] {
        const auto path = quesail::ui::chooseExportFile(dialog, "导出 BI 图表", context, "BI图表", "PNG (*.png)");
        if (path.isEmpty()) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !chart->grab().save(&file, "PNG") || !file.commit())
            showError("图表导出失败", file.errorString());
    });
    update();
    dialog->show();
}
