#include "components.hpp"
#include "sql_text_view.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include <QAbstractTextDocumentLayout>
#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QMenu>
#include <QPainter>
#include <QRunnable>
#include <QScopedValueRollback>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QToolTip>
#include <QtMath>
#include <algorithm>
#include <chrono>
#include <map>

namespace sc = quesail::sql::compiler;
namespace lex = quesail::sql;

namespace {
constexpr int maxFoldBytes = 1024 * 1024;
constexpr int maxFoldLines = 50000;
constexpr int foldColumnWidth = 15;

class SqlDocumentLayout final : public QPlainTextDocumentLayout {
public:
    explicit SqlDocumentLayout(QTextDocument* document) : QPlainTextDocumentLayout(document) {}

    QRectF blockBoundingRect(const QTextBlock& block) const override {
        auto rect = QPlainTextDocumentLayout::blockBoundingRect(block);
        if (!block.isValid() || !block.isVisible() || block.layout()->lineCount()!=1) return rect;
        const auto font = document()->defaultFont();
        if (font != font_ || lineHeight_==0) {
            // Measure the actual fallback glyphs used for CJK input at this editor font size.
            QTextLayout metrics(QStringLiteral("SELECT 中文"),font);
            metrics.beginLayout();
            auto line = metrics.createLine();
            line.setLineWidth(4096);
            metrics.endLayout();
            lineHeight_ = qCeil(line.height());
            font_ = font;
        }
        const auto margin = block.next().isValid() ? 0 : document()->documentMargin();
        rect.setHeight(qMax(rect.height(), lineHeight_+margin));
        return rect;
    }
private:
    mutable QFont font_;
    mutable qreal lineHeight_=0;
};

QThreadPool &foldPool() {
    static auto pool = [] {
        auto p = std::make_unique<QThreadPool>();
        p->setMaxThreadCount(2);
        p->setStackSize(quesail::sql::compiler::workerStackBytes);
        return p;
    }();
    return *pool;
}

QMap<int, int> findFolds(const QByteArray &source, sc::Dialect dialect, lex::Dialect lexicalDialect,
                        sc::SqlExtension extension, const std::shared_ptr<std::atomic_bool> &cancel) {
    if (source.size() > maxFoldBytes || cancel->load())
        return {};
    const std::string_view bytes(source.constData(), std::size_t(source.size()));
    std::vector<std::size_t> lines{0};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] == '\n')
            lines.push_back(i + 1);
    // First and last are inclusive document line numbers. Leave an ending
    // line visible when unrelated tokens follow the range on the same line.
    std::map<int, int> candidates;
    auto add = [&](std::size_t begin, std::size_t end) {
        if (begin >= end || end > bytes.size())
            return;
        const int first = int(std::upper_bound(lines.begin(), lines.end(), begin) - lines.begin()) - 1;
        int last = int(std::upper_bound(lines.begin(), lines.end(), end - 1) - lines.begin()) - 1;
        const auto nextLine = std::size_t(last + 1) < lines.size() ? lines[last + 1] : bytes.size();
        if (bytes.substr(end, nextLine - end).find_first_not_of(" \t\r\n;,") != std::string_view::npos)
            --last;
        if (last > first)
            candidates[first] = std::max(candidates[first], last);
    };
    sc::LanguageOptions options;
    options.extension = extension;
    options.limits.sourceBytes = maxFoldBytes;
    options.limits.tokens = 60000;
    options.limits.nodes = 3000;
    options.limits.nesting = 48;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    options.shouldStop = [&] { return cancel->load() || std::chrono::steady_clock::now() >= deadline; };
    const auto outline = sc::outlineSql(dialect, std::string(bytes), options);
    const auto visit = [&](auto &&self, const auto &nodes) -> void {
        for (const auto &node : nodes) {
            if (cancel->load())
                return;
            add(node.range.begin, node.range.end);
            self(self, node.children);
        }
    };
    visit(visit, outline.roots);
    if (cancel->load())
        return {};
    // Lexical pairs supplement the outline when the SQL is still being
    // edited. Strings, quoted names and comment contents cannot start pairs.
    std::vector<std::size_t> parens;
    for (const auto &token : lex::lex(bytes, lexicalDialect).tokens) {
        if (cancel->load())
            return {};
        if (token.kind == lex::TokenKind::Comment && token.end >= token.begin + 4 &&
            bytes.substr(token.begin, 2) == "/*" && bytes.substr(token.end - 2, 2) == "*/") {
            add(token.begin, token.end);
        } else if (token.kind == lex::TokenKind::Symbol && token.end == token.begin + 1) {
            if (bytes[token.begin] == '(')
                parens.push_back(token.begin);
            else if (bytes[token.begin] == ')' && !parens.empty()) {
                add(parens.back(), token.end);
                parens.pop_back();
            }
        }
    }
    QMap<int, int> result;
    std::vector<int> parents;
    for (const auto &[first, last] : candidates) {
        while (!parents.empty() && first > parents.back())
            parents.pop_back();
        if (parents.empty() || last <= parents.back()) {
            result.insert(first, last);
            parents.push_back(last);
        }
    }
    return result;
}

class FoldTask final : public QObject, public QRunnable {
    Q_OBJECT
public:
    quint64 revision;
    QString text;
    sc::Dialect dialect;
    lex::Dialect lexicalDialect;
    sc::SqlExtension extension;
    std::shared_ptr<std::atomic_bool> cancel;
    std::shared_ptr<QMap<int, int>> result = std::make_shared<QMap<int, int>>();
    void run() override {
        try {
            *result = findFolds(text.toUtf8(), dialect, lexicalDialect, extension, cancel);
        } catch (const std::exception &) {
            result->clear();
        }
        emit finished();
    }
signals:
    void finished();
};
}

class SqlLineGutter final : public QWidget {
public:
    explicit SqlLineGutter(SqlTextView &view) : QWidget(&view), view_(view) {
        setObjectName("sqlLineNumbers");
        setAccessibleName("SQL 行号与代码折叠");
    }
    QSize sizeHint() const override { return {view_.gutterWidth(), 0}; }
protected:
    void paintEvent(QPaintEvent *event) override { view_.paintGutter(event); }
    void mousePressEvent(QMouseEvent *event) override {
        const auto block = view_.blockAtY(event->pos().y());
        if (!block.isValid() || event->button() != Qt::LeftButton) {
            event->ignore();
            return;
        }
        if (event->pos().x() >= width() - foldColumnWidth)
            view_.toggleFold(block.blockNumber());
        else
            view_.markerClicked(block, event->modifiers());
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        event->setAccepted(event->button() == Qt::LeftButton);
    }
    bool event(QEvent *event) override {
        if (event->type() != QEvent::ToolTip)
            return QWidget::event(event);
        auto *help = static_cast<QHelpEvent *>(event);
        const auto block = view_.blockAtY(help->pos().y());
        QString tip;
        if (block.isValid()) {
            if (help->pos().x() >= width() - foldColumnWidth) {
                const auto first = block.blockNumber();
                const auto last = view_.collapsedEnds_.value(first, -1);
                if (last >= 0)
                    tip = QString("展开代码块（已隐藏 %1 行）").arg(last - first);
                else if (view_.folds_.contains(first))
                    tip = "折叠代码块";
            } else {
                tip = view_.markerTooltip(block);
            }
        }
        if (tip.isEmpty()) {
            QToolTip::hideText();
            event->ignore();
        } else {
            QToolTip::showText(help->globalPos(), tip, this);
        }
        return true;
    }
private:
    SqlTextView &view_;
};

SqlTextView::SqlTextView(QWidget *parent)
    : QPlainTextEdit(parent), gutter_(new SqlLineGutter(*this)) {
    auto* sqlDocument = new QTextDocument(this);
    sqlDocument->setDocumentLayout(new SqlDocumentLayout(sqlDocument));
    setDocument(sqlDocument);
    foldTimer_.setSingleShot(true);
    connect(&foldTimer_, &QTimer::timeout, this, &SqlTextView::computeFolds);
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (dy)
            gutter_->scroll(0, dy);
        else
            gutter_->update(0, rect.y(), gutter_->width(), rect.height());
        if (rect.contains(viewport()->rect()))
            updateMargins();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (!updatingVisibility_)
            revealSqlLine(textCursor().block());
    });
    observeSqlDocument();
    updateMargins();
}

SqlTextView::~SqlTextView() {
    disconnect(structureChanged_);
    disconnect(countChanged_);
    if (foldCancel_)
        foldCancel_->store(true);
}

void SqlTextView::showEvent(QShowEvent *event) {
    QPlainTextEdit::showEvent(event);
    if (foldingEnabled_ && !foldsCurrent_ && !foldBusy_)
        foldTimer_.start(0);
}

void SqlTextView::setPlainText(const QString &text) {
    expandAll();
    QPlainTextEdit::setPlainText(text);
}

void SqlTextView::observeSqlDocument() {
    disconnect(structureChanged_);
    disconnect(countChanged_);
    countChanged_ = connect(document(), &QTextDocument::blockCountChanged,
                            this, &SqlTextView::updateMargins);
    structureChanged_ = connect(document(), &QTextDocument::contentsChange, this,
        [this](int position, int removed, int added) {
            if ((!removed && !added) || updatingVisibility_)
                return;
            const auto before = collapsed_.size();
            collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [&](const auto &fold) {
                return !fold.first.isValid() || !fold.last.isValid() ||
                    (position <= fold.last.position() + fold.last.length() &&
                     position + std::max(removed, added) >= fold.first.position());
            }), collapsed_.end());
            if (before != collapsed_.size() || !collapsed_.isEmpty()) {
                // QTextDocument is still delivering its text edit signals.
                QTimer::singleShot(0, this, [this] { applyFolds(); });
            }
            invalidateFolds();
        });
    invalidateFolds();
}

void SqlTextView::setFoldDialect(sc::Dialect dialect, lex::Dialect lexicalDialect,
                                 sc::SqlExtension extension, bool enabled) {
    if (dialect_ == dialect && lexicalDialect_ == lexicalDialect && extension_ == extension &&
        foldingEnabled_ == enabled)
        return;
    dialect_ = dialect;
    lexicalDialect_ = lexicalDialect;
    extension_ = extension;
    foldingEnabled_ = enabled;
    expandAll();
    invalidateFolds();
}

void SqlTextView::disableFolding() {
    foldingEnabled_ = false;
    expandAll();
    invalidateFolds();
}

void SqlTextView::invalidateFolds() {
    ++foldRevision_;
    foldsCurrent_ = false;
    folds_.clear();
    if (foldCancel_)
        foldCancel_->store(true);
    foldTimer_.stop();
    if (foldingEnabled_ && document()->characterCount() <= maxFoldBytes + 1 &&
        blockCount() > 1 && blockCount() <= maxFoldLines && isVisible())
        foldTimer_.start(160);
    gutter_->update();
}

void SqlTextView::computeFolds() {
    if (foldBusy_ || !foldingEnabled_ || !isVisible() || blockCount() <= 1 ||
        blockCount() > maxFoldLines || document()->characterCount() > maxFoldBytes + 1)
        return;
    auto *task = new FoldTask;
    task->revision = foldRevision_;
    task->text = toPlainText();
    task->dialect = dialect_;
    task->lexicalDialect = lexicalDialect_;
    task->extension = extension_;
    task->cancel = std::make_shared<std::atomic_bool>(false);
    connect(task, &FoldTask::finished, this, [this, stamp = task->revision, result = task->result] {
        foldBusy_ = false;
        foldCancel_.reset();
        if (stamp != foldRevision_) {
            if (!foldTimer_.isActive())
                foldTimer_.start(0);
            return;
        }
        folds_ = *result;
        foldsCurrent_ = true;
        collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [this](const auto &fold) {
            return !fold.first.isValid() || !fold.last.isValid() ||
                folds_.value(fold.first.blockNumber(), -1) != fold.last.blockNumber();
        }), collapsed_.end());
        applyFolds();
    }, Qt::QueuedConnection);
    foldCancel_ = task->cancel;
    foldBusy_ = true;
    if (!foldPool().tryStart(task)) {
        foldCancel_.reset();
        foldBusy_ = false;
        delete task;
        foldTimer_.start(120);
    }
}

void SqlTextView::applyFolds() {
    const QScopedValueRollback<bool> guard(updatingVisibility_, true);
    collapsedEnds_.clear();
    for (const auto &fold : collapsed_)
        if (fold.first.isValid() && fold.last.isValid() &&
            fold.first.blockNumber() < fold.last.blockNumber())
            collapsedEnds_.insert(fold.first.blockNumber(), fold.last.blockNumber());

    if (!hidden_.isEmpty() || !collapsedEnds_.isEmpty()) {
        for (auto &block : hidden_)
            if (block.isValid()) {
                block.setVisible(true);
                block.setLineCount(block.layout() ? qMax(1, block.layout()->lineCount()) : 1);
            }
        hidden_.clear();
        int hiddenThrough = -1;
        for (auto fold = collapsedEnds_.cbegin(); fold != collapsedEnds_.cend(); ++fold) {
            const auto first = qMax(fold.key(), hiddenThrough) + 1;
            auto block = document()->findBlockByNumber(first);
            for (; block.isValid() && block.blockNumber() <= fold.value(); block = block.next()) {
                block.setVisible(false);
                block.setLineCount(0);
                hidden_.push_back(block);
            }
            hiddenThrough = qMax(hiddenThrough, fold.value());
        }
        // Keep the caret visible without discarding a selection that may be run or copied.
        const auto cursor = textCursor();
        if (!cursor.hasSelection() && !cursor.block().isVisible()) {
            auto block = cursor.block();
            while (block.isValid() && !block.isVisible())
                block = block.previous();
            if (block.isValid())
                setTextCursor(QTextCursor(block));
        }
        document()->markContentsDirty(0, document()->characterCount());
        if (auto *layout = qobject_cast<QPlainTextDocumentLayout *>(document()->documentLayout())) {
            layout->requestUpdate();
            emit layout->documentSizeChanged(layout->documentSize());
        }
        viewport()->update();
    }
    gutter_->update();
}

void SqlTextView::toggleFold(int first) {
    auto active = std::find_if(collapsed_.begin(), collapsed_.end(), [=](const auto &fold) {
        return fold.first.blockNumber() == first;
    });
    if (active != collapsed_.end())
        collapsed_.erase(active);
    else if (const auto last = folds_.value(first, -1); last >= 0)
        collapsed_.append({document()->findBlockByNumber(first), document()->findBlockByNumber(last)});
    else
        return;
    applyFolds();
}

void SqlTextView::expandAll() {
    if (collapsed_.isEmpty() && hidden_.isEmpty())
        return;
    collapsed_.clear();
    applyFolds();
}

void SqlTextView::revealSqlLine(const QTextBlock &block) {
    if (!block.isValid() || block.isVisible() || updatingVisibility_)
        return;
    const int line = block.blockNumber();
    collapsed_.erase(std::remove_if(collapsed_.begin(), collapsed_.end(), [line](const auto &fold) {
        return fold.first.blockNumber() < line && fold.last.blockNumber() >= line;
    }), collapsed_.end());
    applyFolds();
}

int SqlTextView::foldAtLine(int line) const {
    if (collapsedEnds_.contains(line))
        return line;
    auto fold = folds_.upperBound(line);
    while (fold != folds_.cbegin()) {
        --fold;
        if (fold.value() >= line)
            return fold.key();
    }
    return -1;
}

void SqlTextView::addFoldActions(QMenu &menu, const QContextMenuEvent &event) {
    if (folds_.isEmpty() && collapsed_.isEmpty())
        return;
    menu.addSeparator();
    const auto block = event.reason() == QContextMenuEvent::Mouse ? blockAtY(event.pos().y()) : textCursor().block();
    const auto line = block.isValid() ? foldAtLine(block.blockNumber()) : -1;
    const bool collapsed = collapsedEnds_.contains(line);
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::addIconAction(menu, collapsed ? Icon::Unfold : Icon::Fold,
                   collapsed ? "展开当前代码块" : "折叠当前代码块", this,
                   [this, line] { if (line >= 0) toggleFold(line); })->setEnabled(line >= 0);
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Fold, "折叠全部代码块", this, [this] {
        collapsed_.clear();
        for (auto fold = folds_.cbegin(); fold != folds_.cend(); ++fold)
            collapsed_.append({document()->findBlockByNumber(fold.key()),
                               document()->findBlockByNumber(fold.value())});
        applyFolds();
    })->setEnabled(!folds_.isEmpty());
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Unfold, "展开全部代码块", this, [this] { expandAll(); })->setEnabled(!collapsed_.isEmpty());
}

int SqlTextView::gutterWidth() const {
    const int lines = gutterBlockCountHint_ ? gutterBlockCountHint_ : blockCount();
    return markerWidth() + foldColumnWidth + 12 +
        fontMetrics().horizontalAdvance('9') * QString::number(lines).size();
}

void SqlTextView::updateMargins() {
    const int width = gutterWidth();
    if (viewportMargins().left() != width)
        setViewportMargins(width, 0, 0, 0);
    const auto area = viewport()->geometry();
    gutter_->setGeometry(area.left() - width, area.top(), width, area.height());
}

void SqlTextView::changeEvent(QEvent *event) {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        updateMargins();
}

void SqlTextView::paintEvent(QPaintEvent *event) {
    QPlainTextEdit::paintEvent(event);
    const auto selection = textCursor();
    if (!selection.hasSelection())
        return;
    const int start = selection.selectionStart();
    const int end = selection.selectionEnd();
    const auto context = getPaintContext();
    if (context.selections.isEmpty() || context.selections.back().cursor != selection)
        return;
    const auto &format = context.selections.back().format;
    const bool fullWidth = format.boolProperty(QTextFormat::FullWidthSelection);
    QPainter painter(viewport());
    painter.setClipRegion(event->region());

    for (auto block = firstVisibleBlock(); block.isValid() && block.position() < end;
         block = nextVisibleBlock(block)) {
        const auto bounds = blockBoundingGeometry(block).translated(contentOffset());
        if (bounds.top() > event->rect().bottom()) break;
        if (block.position() + block.length() <= start || bounds.bottom() < event->rect().top())
            continue;
        const auto next = nextVisibleBlock(block);
        if (!next.isValid() || end <= next.position() || !block.layout() || !block.layout()->lineCount())
            continue;
        // Qt paints the selection to the text line's edge. The SQL layout may
        // reserve extra descent for CJK glyphs, which needs the same fill.
        const auto line = block.layout()->lineAt(block.layout()->lineCount() - 1);
        const auto bottom = qCeil(bounds.top() + line.y() + line.height());
        const auto nextTop = qCeil(bounds.bottom());
        if (nextTop <= bottom) continue;
        const auto from = qMax(line.textStart(), start - block.position());
        const auto caret = bounds.left() + line.cursorToX(from);
        const auto text = line.naturalTextRect().translated(bounds.topLeft());
        const bool showsSeparators = block.layout()->textOption().flags().testFlag(QTextOption::ShowLineAndParagraphSeparators);
        const qreal newlineWidth = showsSeparators ? 0 : line.height() / 4;
        const bool rtl = block.textDirection() == Qt::RightToLeft;
        const qreal left = rtl ? (fullWidth ? 0 : text.left()) : caret;
        const qreal right = rtl && from > line.textStart() ? caret :
            fullWidth && !rtl ? viewport()->width() : text.right() + newlineWidth;
        if (right > left)
            painter.fillRect(QRectF(left, bottom, right - left, nextTop - bottom), format.background());
    }
}

void SqlTextView::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    updateMargins();
}

QWidget *SqlTextView::sqlGutter() const { return gutter_; }

QColor SqlTextView::paintLineMarker(QPainter &, const QTextBlock &, int) {
    return QColor("#9aa8b6");
}

QTextBlock SqlTextView::nextVisibleBlock(QTextBlock block) const {
    if (const auto last = collapsedEnds_.value(block.blockNumber(), -1); last >= 0)
        return document()->findBlockByNumber(last + 1);
    do {
        block = block.next();
    } while (block.isValid() && !block.isVisible());
    return block;
}

QTextBlock SqlTextView::blockAtY(int y) const {
    auto block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    for (; block.isValid() && top <= y; block = nextVisibleBlock(block)) {
        top += qRound(blockBoundingRect(block).height());
        if (y < top)
            return block;
    }
    return {};
}

int SqlTextView::lineAtViewportY(int y) const {
    const auto block = blockAtY(y);
    return block.isValid() ? block.blockNumber() + 1 : blockCount();
}

void SqlTextView::paintGutter(QPaintEvent *event) {
    QPainter painter(gutter_);
    painter.fillRect(event->rect(), QColor("#f8fafc"));
    painter.setFont(font());
    auto block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    for (; block.isValid() && top <= event->rect().bottom(); block = nextVisibleBlock(block)) {
        const int height = qRound(blockBoundingRect(block).height());
        if (block.isVisible() && top + height >= event->rect().top()) {
            const auto trim = gutter_->width() - foldColumnWidth;
            painter.setPen(paintLineMarker(painter, block, top));
            painter.drawText(0, top, trim - 4, fontMetrics().height(), Qt::AlignRight,
                             QString::number(block.blockNumber() + 1));
            const auto line = block.blockNumber();
            if (collapsedEnds_.contains(line) || folds_.contains(line)) {
                const qreal x = trim + foldColumnWidth / 2.0;
                const qreal y = top + fontMetrics().height() / 2.0;
                const QPointF collapsed[]{{x - 2, y - 4}, {x - 2, y + 4}, {x + 3, y}};
                const QPointF expanded[]{{x - 4, y - 2}, {x + 4, y - 2}, {x, y + 3}};
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor("#49647d"));
                painter.drawPolygon(collapsedEnds_.contains(line) ? collapsed : expanded, 3);
            }
        }
        top += height;
    }
}

#include "sql_text_view.moc"
