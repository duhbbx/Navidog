#include "ssh_terminal.hpp"
#include <QUrl>
#include <QDir>
#include "application_settings.hpp"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QInputMethodEvent>
#include <QInputMethod>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QWheelEvent>
#include <vterm.h>
#include <deque>
#include <limits>
#include <utility>

namespace {
constexpr int maxColumns = 300;
constexpr int maxRows = 120;
constexpr int maxHistoryCharacters = 1024 * 1024;
constexpr int maxMatches = 1000;
const QRgb ansiPalette[] = {
    0x202833, 0xb53f49, 0x277a47, 0x98631d, 0x246bb0, 0x804e9a, 0x16807d, 0xc4cdd6,
    0x667789, 0xe16269, 0x52a86a, 0xc48d3e, 0x518bd1, 0xa772c5, 0x39a6a7, 0xf1f4f8,
};

VTermModifier modifiers(Qt::KeyboardModifiers keys) {
#ifdef Q_OS_MAC
    const bool control = keys.testFlag(Qt::MetaModifier);
#else
    const bool control = keys.testFlag(Qt::ControlModifier);
#endif
    return VTermModifier((control ? VTERM_MOD_CTRL : 0) |
        (keys.testFlag(Qt::ShiftModifier) ? VTERM_MOD_SHIFT : 0) |
        (keys.testFlag(Qt::AltModifier) ? VTERM_MOD_ALT : 0));
}

VTermKey terminalKey(int key) {
    if (Qt::Key_F1 <= key && key <= Qt::Key_F35) return VTermKey(VTERM_KEY_FUNCTION(key - Qt::Key_F1 + 1));
    switch (key) {
    case Qt::Key_Return: case Qt::Key_Enter: return VTERM_KEY_ENTER;
    case Qt::Key_Tab: case Qt::Key_Backtab: return VTERM_KEY_TAB;
    case Qt::Key_Backspace: return VTERM_KEY_BACKSPACE;
    case Qt::Key_Escape: return VTERM_KEY_ESCAPE;
    case Qt::Key_Up: return VTERM_KEY_UP;
    case Qt::Key_Down: return VTERM_KEY_DOWN;
    case Qt::Key_Left: return VTERM_KEY_LEFT;
    case Qt::Key_Right: return VTERM_KEY_RIGHT;
    case Qt::Key_Insert: return VTERM_KEY_INS;
    case Qt::Key_Delete: return VTERM_KEY_DEL;
    case Qt::Key_Home: return VTERM_KEY_HOME;
    case Qt::Key_End: return VTERM_KEY_END;
    case Qt::Key_PageUp: return VTERM_KEY_PAGEUP;
    case Qt::Key_PageDown: return VTERM_KEY_PAGEDOWN;
    default: return VTERM_KEY_NONE;
    }
}

void appendCodepoint(QString &text, uint32_t value) {
    if (value <= 0xffff) text.append(QChar(ushort(value)));
    else if (value <= 0x10ffff) {
        text.append(QChar(QChar::highSurrogate(value)));
        text.append(QChar(QChar::lowSurrogate(value)));
    }
}
}

class SshTerminal::Emulator {
public:
    struct Run { QString text; QTextCharFormat format; };
    using Line = QVector<Run>;
    struct Buffer { QTextDocument *document; int rows = 0; };

    explicit Emulator(SshTerminal *terminal)
        : normal{makeDocument(terminal)}, alternate{makeDocument(terminal)}, terminal_(terminal) {
        reset(terminal->cells());
    }
    ~Emulator() { vterm_free(term); }

    void reset(const QSize &size) {
        if (term) vterm_free(term);
        term = vterm_new(size.height(), size.width());
        vterm_set_utf8(term, 1);
        state = vterm_obtain_state(term);
        screen = vterm_obtain_screen(term);
        cursorVisible = cursorBlink = true;
        alternateActive = false;
        mouseMode = VTERM_PROP_MOUSE_NONE;
        cursorShape = VTERM_PROP_CURSORSHAPE_BAR_LEFT;
        normal.document->clear();
        alternate.document->clear();
        normal.rows = alternate.rows = 0;
        pending.clear();
        directoryReport_.clear();
        receivingDirectory_ = false;
        clearHistory = false;
        dirtyRow = 0;
        vterm_output_set_callback(term, [](const char *bytes, size_t size, void *context) {
            auto *self = static_cast<Emulator *>(context);
            if (auto &send = self->terminal_->send_) send(QByteArray(bytes, int(size)));
        }, this);
        static const VTermScreenCallbacks callbacks = {
            [](VTermRect rect, void *context) {
                auto *self = static_cast<Emulator *>(context);
                self->dirtyRow = qMin(self->dirtyRow, rect.start_row);
                return 1;
            }, nullptr, nullptr,
            [](VTermProp prop, VTermValue *value, void *context) {
                auto *self = static_cast<Emulator *>(context);
                switch (prop) {
                case VTERM_PROP_CURSORVISIBLE: self->cursorVisible = value->boolean; break;
                case VTERM_PROP_CURSORBLINK: self->cursorBlink = value->boolean; break;
                case VTERM_PROP_CURSORSHAPE: self->cursorShape = value->number; break;
                case VTERM_PROP_ALTSCREEN: self->alternateActive = value->boolean; self->dirtyRow = 0; break;
                case VTERM_PROP_MOUSE: self->mouseMode = value->number; break;
                default: break;
                }
                return 1;
            }, nullptr, nullptr,
            [](int cols, const VTermScreenCell *cells, void *context) {
                auto *self = static_cast<Emulator *>(context);
                if (self->pending.size() >= 6000) self->pending.pop_front();
                self->pending.push_back(self->formatLine(cells, cols, 0));
                self->dirtyRow = 0;
                return 1;
            }, nullptr,
            [](void *context) {
                auto *self = static_cast<Emulator *>(context);
                self->pending.clear();
                self->clearHistory = true;
                self->dirtyRow = 0;
                return 1;
            }
        };
        vterm_screen_set_callbacks(screen, &callbacks, this);
        static const VTermStateFallbacks fallbacks = {
            nullptr, nullptr,
            [](int command, VTermStringFragment fragment, void *context) {
                if (command != 7) return 0;
                static_cast<Emulator *>(context)->reportDirectory(fragment);
                return 1;
            },
            nullptr, nullptr, nullptr, nullptr
        };
        vterm_screen_set_unrecognised_fallbacks(screen, &fallbacks, this);
        vterm_screen_enable_altscreen(screen, 1);
        vterm_screen_set_damage_merge(screen, VTERM_DAMAGE_ROW);
        vterm_screen_reset(screen, 1);
        for (int index = 0; index < int(sizeof(ansiPalette) / sizeof(*ansiPalette)); ++index) {
            const auto color = ansiPalette[index];
            VTermColor value;
            vterm_color_rgb(&value, qRed(color), qGreen(color), qBlue(color));
            vterm_state_set_palette_color(state, index, &value);
        }
    }

    void reportDirectory(VTermStringFragment fragment) {
        if (fragment.initial) {
            directoryReport_.clear();
            receivingDirectory_ = true;
        }
        if (!receivingDirectory_) return;
        if (fragment.len > size_t(8192 - directoryReport_.size())) {
            receivingDirectory_ = false;
            return;
        }
        directoryReport_.append(fragment.str, int(fragment.len));
        if (!fragment.final) return;
        receivingDirectory_ = false;
        const auto url = QUrl::fromEncoded(directoryReport_, QUrl::StrictMode);
        const auto path = url.path(QUrl::FullyDecoded);
        if (!url.isValid() || url.scheme() != "file" || url.hasFragment() || url.hasQuery() ||
            !url.userInfo().isEmpty() || url.port() != -1 || !path.startsWith('/') ||
            path.startsWith("//")) return;
        for (auto character : path)
            if (character.category() == QChar::Other_Control) return;
        if (auto &callback = terminal_->directoryReported) callback(url.host(), QDir::cleanPath(path));
    }

    Line formatLine(const VTermScreenCell *cells, int columns, int minimum) const {
        while (columns > minimum) {
            const auto &cell = cells[columns - 1];
            if (cell.chars[0] || !VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) || cell.attrs.reverse) break;
            --columns;
        }
        Line line;
        for (int col = 0; col < columns; ++col) {
            const auto &cell = cells[col];
            if (cell.chars[0] == std::numeric_limits<uint32_t>::max()) continue;
            QTextCharFormat format;
            const auto color = [this](VTermColor value) {
                vterm_screen_convert_color_to_rgb(screen, &value);
                return QColor(value.rgb.red, value.rgb.green, value.rgb.blue);
            };
            const bool defaultFg = VTERM_COLOR_IS_DEFAULT_FG(&cell.fg);
            const bool defaultBg = VTERM_COLOR_IS_DEFAULT_BG(&cell.bg);
            if (cell.attrs.reverse) {
                format.setForeground(defaultBg ? terminal_->palette().base() : QBrush(color(cell.bg)));
                format.setBackground(defaultFg ? terminal_->palette().text() : QBrush(color(cell.fg)));
            } else {
                if (!defaultFg) format.setForeground(color(cell.fg));
                if (!defaultBg) format.setBackground(color(cell.bg));
            }
            if (cell.attrs.bold) format.setFontWeight(QFont::Bold);
            if (cell.attrs.italic) format.setFontItalic(true);
            if (cell.attrs.underline) format.setFontUnderline(true);
            if (cell.attrs.strike) format.setFontStrikeOut(true);
            if (line.isEmpty() || line.last().format != format) line.append({{}, format});
            auto &text = line.last().text;
            if (cell.attrs.conceal || !cell.chars[0]) text += cell.width > 1 ? QString(cell.width, ' ') : QStringLiteral(" ");
            else for (const auto value : cell.chars) {
                if (!value) break;
                appendCodepoint(text, value);
            }
        }
        return line;
    }

    Buffer normal, alternate;
    VTerm *term = nullptr;
    VTermState *state = nullptr;
    VTermScreen *screen = nullptr;
    std::deque<Line> pending;
    bool alternateActive = false, clearHistory = false, cursorVisible = true, cursorBlink = true;
    int dirtyRow = 0, mouseMode = 0, cursorShape = 0;
private:
    static QTextDocument *makeDocument(SshTerminal *parent) {
        auto *document = new QTextDocument(parent);
        document->setDocumentLayout(new QPlainTextDocumentLayout(document));
        document->setDefaultFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        document->setUndoRedoEnabled(false);
        return document;
    }
    SshTerminal *terminal_;
    QByteArray directoryReport_;
    bool receivingDirectory_ = false;
};

SshTerminal::SshTerminal(QWidget* parent) : QPlainTextEdit(parent), blink_(this), highlightTimer_(this) {
    setObjectName("sshTerminal");
    setAccessibleName("SSH 终端");
    setReadOnly(true);
    setTabChangesFocus(false);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    const auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    setFont(fixed);
    setStyleSheet(QString("QPlainTextEdit#sshTerminal { font-family: \"%1\"; }").arg(QFontInfo(fixed).family()));
    setMouseTracking(true);
    setCursorWidth(0);
    blink_.setObjectName("sshCursorBlink");
    connect(&blink_, &QTimer::timeout, this, [this] {
        cursorOn_ = !cursorOn_;
        viewport()->update(cursorRect(position_).adjusted(0, 0, 12, 0));
    });
    highlightTimer_.setSingleShot(true);
    highlightTimer_.setInterval(130);
    connect(&highlightTimer_, &QTimer::timeout, this, [this] { updateHighlights(); });
    emulator_ = std::make_unique<Emulator>(this);
    render();
}

SshTerminal::~SshTerminal() = default;

QSize SshTerminal::cells() const {
    const auto metrics = fontMetrics();
    const auto margin = int(document()->documentMargin() * 2);
    return {qBound(1, (viewport()->width() - margin) / qMax(1, metrics.horizontalAdvance('M')), maxColumns),
            qBound(1, (viewport()->height() - margin) / qMax(1, metrics.height()), maxRows)};
}

void SshTerminal::setSender(std::function<void(QByteArray)> send) {
    send_ = std::move(send);
    setAttribute(Qt::WA_InputMethodEnabled, bool(send_));
    if (!send_) preedit_.clear();
    if (hasFocus()) QGuiApplication::inputMethod()->update(Qt::ImEnabled | Qt::ImCursorRectangle);
    restartBlink();
}

void SshTerminal::setCursorAppearance(SshCursorStyle style, bool blinking) {
    cursorStyle_ = style;
    blinkEnabled_ = blinking;
    restartBlink();
}

QVariant SshTerminal::inputMethodQuery(Qt::InputMethodQuery query) const {
    switch (query) {
    case Qt::ImEnabled: return bool(send_);
    case Qt::ImCursorRectangle: {
        auto rect = cursorRect(position_);
        rect.setWidth(qMax(2, rect.width()));
        rect.translate(viewport()->mapTo(this, QPoint{}));
        rect.translate(fontMetrics().horizontalAdvance(preedit_.left(preeditCursor_)), 0);
        return rect;
    }
    case Qt::ImSurroundingText: case Qt::ImCurrentSelection: return QString{};
    case Qt::ImCursorPosition: case Qt::ImAnchorPosition: case Qt::ImAbsolutePosition: return 0;
    default: return QPlainTextEdit::inputMethodQuery(query);
    }
}

void SshTerminal::restartBlink() {
    cursorOn_ = true;
    const int period = QApplication::cursorFlashTime();
    if (send_ && hasFocus() && emulator_->cursorVisible && blinkEnabled_ && emulator_->cursorBlink && period > 0)
        blink_.start(qMax(120, period / 2));
    else
        blink_.stop();
    viewport()->update();
}

void SshTerminal::render() {
    auto &engine = *emulator_;
    auto &buffer = engine.alternateActive ? engine.alternate : engine.normal;
    const bool changedScreen = document() != buffer.document;
    if (changedScreen) setDocument(buffer.document);
    auto *doc = buffer.document;
    const auto vertical = verticalScrollBar()->value();
    const bool follow = changedScreen || (!textCursor().hasSelection() && vertical == verticalScrollBar()->maximum());
    int rows = 0, cols = 0;
    vterm_get_size(engine.term, &rows, &cols);
    VTermPos caret;
    vterm_state_get_cursorpos(engine.state, &caret);
    const bool appendHistory = !engine.alternateActive && (!engine.pending.empty() || engine.clearHistory);
    VTermScreenCell cells[maxColumns]{};
    auto readRow = [&](int row) {
        for (int col = 0; col < cols; ++col)
            vterm_screen_get_cell(engine.screen, {row,col}, &cells[col]);
    };
    int visibleRows = rows;
    // Shell scrollback excludes unused trailing rows. Alternate screens keep their full grid.
    if (!engine.alternateActive) while (visibleRows > caret.row + 1) {
        readRow(visibleRows - 1);
        const auto line = engine.formatLine(cells, cols, 0);
        if (!line.isEmpty()) break;
        --visibleRows;
    }
    const int historyRows = buffer.rows ? doc->blockCount() - buffer.rows : 0;
    const int first = changedScreen || appendHistory || !buffer.rows ? 0 :
        qMin(engine.dirtyRow, qMin(visibleRows, buffer.rows) - 1);
    QTextCursor edit(doc);
    edit.beginEditBlock();
    if (engine.clearHistory && !engine.alternateActive) {
        edit.select(QTextCursor::Document);
        edit.removeSelectedText();
        engine.clearHistory = false;
    } else if (auto block = doc->findBlockByNumber(historyRows + first); block.isValid()) {
        edit.setPosition(block.position());
        edit.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        edit.removeSelectedText();
    }
    const auto appendLine = [&edit](const Emulator::Line &line) {
        for (const auto &run : line) edit.insertText(run.text, run.format);
    };
    if (!engine.alternateActive) {
        for (const auto &line : engine.pending) {
            appendLine(line);
            edit.insertBlock();
        }
        engine.pending.clear();
    }
    for (int row = first; row < visibleRows; ++row) {
        if (row != first) edit.insertBlock();
        readRow(row);
        appendLine(engine.formatLine(cells, cols, row == caret.row ? caret.col : 0));
    }
    buffer.rows = visibleRows;
    const int excess = doc->characterCount() - maxHistoryCharacters;
    if (excess > 0) {
        QTextCursor trim(doc);
        trim.setPosition(doc->findBlock(excess).position());
        trim.movePosition(QTextCursor::Start, QTextCursor::KeepAnchor);
        trim.removeSelectedText();
    }
    engine.dirtyRow = rows;
    edit.endEditBlock();
    const int screenStart = doc->blockCount() - buffer.rows;
    const auto cursorBlock = doc->findBlockByNumber(screenStart + qBound(0, caret.row, visibleRows - 1));
    readRow(caret.row);
    int offset = 0;
    const auto prefix = engine.formatLine(cells, qBound(0, caret.col, cols), qBound(0, caret.col, cols));
    for (const auto &run : prefix) offset += run.text.size();
    position_ = QTextCursor(cursorBlock);
    position_.setPosition(cursorBlock.position() + qMin(offset, cursorBlock.length() - 1));
    if (follow) {
        setTextCursor(position_);
        ensureCursorVisible();
    } else verticalScrollBar()->setValue(vertical);
    if (!searchText_.isEmpty() && !highlightTimer_.isActive()) highlightTimer_.start();
    if (send_ && hasFocus()) QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
    restartBlink();
}

void SshTerminal::output(const QByteArray &bytes) {
    vterm_input_write(emulator_->term, bytes.constData(), size_t(bytes.size()));
    vterm_screen_flush_damage(emulator_->screen);
    render();
}

void SshTerminal::reset() {
    emulator_->reset(cells());
    render();
}

void SshTerminal::setSearch(QString text, bool regularExpression, bool caseSensitive) {
    searchText_ = std::move(text);
    searchRegex_ = regularExpression;
    searchCase_ = caseSensitive;
    updateHighlights();
}

void SshTerminal::updateHighlights() {
    matches_.clear();
    if (!searchText_.isEmpty()) {
        const auto pattern = searchRegex_ ? "(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=1000)" + searchText_
                                         : QRegularExpression::escape(searchText_);
        const QRegularExpression regex(pattern, searchCase_ ? QRegularExpression::NoPatternOption :
                                       QRegularExpression::CaseInsensitiveOption);
        if (regex.isValid()) {
            QTextCursor current(document());
            QColor tint = palette().highlight().color();
            tint.setAlpha(90);
            while (matches_.size() < maxMatches) {
                auto match = document()->find(regex, current);
                if (match.isNull()) break;
                if (!match.hasSelection()) {
                    current = match;
                    if (!current.movePosition(QTextCursor::NextCharacter)) break;
                    continue;
                }
                QTextEdit::ExtraSelection selection;
                selection.cursor = match;
                selection.format.setBackground(tint);
                matches_.append(selection);
                current = match;
            }
        }
    }
    setExtraSelections(matches_);
}

int SshTerminal::findNext(bool backwards) {
    updateHighlights();
    if (matches_.isEmpty()) return 0;
    const int position = backwards ? textCursor().selectionStart() : textCursor().selectionEnd();
    auto cursor = backwards ? matches_.last().cursor : matches_.first().cursor;
    if (backwards) {
        for (auto entry = matches_.crbegin(); entry != matches_.crend(); ++entry)
            if (entry->cursor.selectionEnd() <= position) { cursor = entry->cursor; break; }
    } else {
        for (const auto &entry : std::as_const(matches_))
            if (entry.cursor.selectionStart() >= position) { cursor = entry.cursor; break; }
    }
    setTextCursor(cursor);
    ensureCursorVisible();
    return matches_.size();
}

bool SshTerminal::event(QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Find) && searchRequested) { searchRequested(); return true; }
        if (send_ && (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)) {
            keyPressEvent(key);
            return true;
        }
    } else if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent*>(event);
        if (key->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier) &&
            (key->key() == Qt::Key_K || key->key() == Qt::Key_L)) return QPlainTextEdit::event(event);
        if ((searchRequested && key->matches(QKeySequence::Find)) || (send_ &&
            (terminalKey(key->key()) != VTERM_KEY_NONE || (modifiers(key->modifiers()) & VTERM_MOD_CTRL) ||
             key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Paste)))) {
            event->accept();
            return true;
        }
    }
    return QPlainTextEdit::event(event);
}

void SshTerminal::paintEvent(QPaintEvent* event) {
    QPlainTextEdit::paintEvent(event);
    if (!send_ || !hasFocus()) return;
    auto caret = cursorRect(position_);
    caret.setWidth(2);
    if (!viewport()->rect().intersects(caret)) return;
    QPainter painter(viewport());
    if (!preedit_.isEmpty()) {
        const auto metrics = fontMetrics();
        auto area = caret;
        area.setWidth(metrics.horizontalAdvance(preedit_) + 2);
        painter.fillRect(area, palette().base());
        auto composingFont = font();
        composingFont.setUnderline(true);
        painter.setFont(composingFont);
        painter.setPen(palette().text().color());
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, preedit_);
        area.setLeft(caret.x() + metrics.horizontalAdvance(preedit_.left(preeditCursor_)));
        area.setWidth(2);
        painter.fillRect(area, palette().text());
        return;
    }
    if (!cursorOn_ || !emulator_->cursorVisible || textCursor().hasSelection()) return;
    const int width = fontMetrics().horizontalAdvance('M');
    int shape = emulator_->cursorShape;
    switch (cursorStyle_) {
    case SshCursorStyle::Remote: break;
    case SshCursorStyle::Block: shape = VTERM_PROP_CURSORSHAPE_BLOCK; break;
    case SshCursorStyle::Bar: shape = VTERM_PROP_CURSORSHAPE_BAR_LEFT; break;
    case SshCursorStyle::Underline: shape = VTERM_PROP_CURSORSHAPE_UNDERLINE; break;
    }
    switch (shape) {
    case VTERM_PROP_CURSORSHAPE_BLOCK:
        caret.setWidth(width);
        painter.fillRect(caret, QColor(palette().text().color().red(), palette().text().color().green(), palette().text().color().blue(), 100));
        break;
    case VTERM_PROP_CURSORSHAPE_UNDERLINE:
        painter.fillRect(QRect(caret.x(), caret.bottom() - 1, width, 2), palette().text());
        break;
    default: painter.fillRect(QRect(caret.x(), caret.y(), 2, caret.height()), palette().text()); break;
    }
}

void SshTerminal::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    if (!emulator_) return;
    const auto size = cells();
    int rows = 0, cols = 0;
    vterm_get_size(emulator_->term, &rows, &cols);
    if (rows == size.height() && cols == size.width()) return;
    vterm_set_size(emulator_->term, size.height(), size.width());
    vterm_screen_flush_damage(emulator_->screen);
    if (resized) resized(size.width(), size.height());
    render();
}

void SshTerminal::focusInEvent(QFocusEvent* event) {
    QPlainTextEdit::focusInEvent(event);
    if (emulator_) {
        vterm_state_focus_in(emulator_->state);
        restartBlink();
    }
}

void SshTerminal::focusOutEvent(QFocusEvent* event) {
    QPlainTextEdit::focusOutEvent(event);
    if (emulator_) vterm_state_focus_out(emulator_->state);
    blink_.stop();
    preedit_.clear();
    viewport()->update();
}

void SshTerminal::keyPressEvent(QKeyEvent* event) {
    if (!send_) { QPlainTextEdit::keyPressEvent(event); return; }
    if (event->matches(QKeySequence::Copy) && textCursor().hasSelection()) { copy(); return; }
    if (event->matches(QKeySequence::Paste)) { pasteText(); return; }
#ifdef Q_OS_MAC
    if (event->matches(QKeySequence::SelectAll)) { selectAll(); return; }
    if (event->modifiers().testFlag(Qt::ControlModifier)) { event->ignore(); return; }
#endif
    const auto mod = modifiers(event->modifiers());
    const auto key = terminalKey(event->key());
    if (key != VTERM_KEY_NONE) vterm_keyboard_key(emulator_->term, key, mod);
    else if ((mod & VTERM_MOD_CTRL) && event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
        vterm_keyboard_unichar(emulator_->term, uint32_t('a' + event->key() - Qt::Key_A), mod);
    else for (const auto codepoint : event->text().toUcs4())
        vterm_keyboard_unichar(emulator_->term, codepoint, mod);
    setTextCursor(position_);
    ensureCursorVisible();
    restartBlink();
    event->accept();
}

void SshTerminal::inputMethodEvent(QInputMethodEvent* event) {
    if (!send_) { event->ignore(); return; }
    preedit_ = event->preeditString();
    preeditCursor_ = preedit_.size();
    for (const auto &attribute : event->attributes())
        if (attribute.type == QInputMethodEvent::Cursor)
            preeditCursor_ = qBound(0, attribute.start, int(preedit_.size()));
    if (!event->commitString().isEmpty()) send_(event->commitString().toUtf8());
    QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
    event->accept();
    restartBlink();
}

void SshTerminal::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu;
    auto *copyAction = menu.addAction("复制");
    copyAction->setEnabled(textCursor().hasSelection());
    connect(copyAction, &QAction::triggered, this, &QPlainTextEdit::copy);
    auto *pasteAction = menu.addAction("粘贴到终端");
    pasteAction->setEnabled(bool(send_));
    connect(pasteAction, &QAction::triggered, this, [this] { pasteText(); });
    auto *findAction = menu.addAction("查找…");
    connect(findAction, &QAction::triggered, this, [this] { if (searchRequested) searchRequested(); });
    menu.exec(event->globalPos());
}

void SshTerminal::pasteText() {
    if (!send_) return;
    auto text = QApplication::clipboard()->text();
    text.replace("\r\n", "\n");
    text.replace('\n', '\r');
    text.remove(QChar(27));
    pasteBytes(text.left(128 * 1024).toUtf8());
}

bool SshTerminal::insertCommand(const QString &command, bool execute) {
    if (!send_ || command.trimmed().isEmpty() || command.size() > 4096) return false;
    for (const auto character : command)
        if (character.category() == QChar::Other_Control || character == QChar::LineSeparator ||
            character == QChar::ParagraphSeparator) return false;
    pasteBytes(command.toUtf8());
    if (execute) send_(QByteArray(1, '\r'));
    return true;
}

void SshTerminal::pasteBytes(const QByteArray &bytes) {
    vterm_keyboard_start_paste(emulator_->term);
    send_(bytes);
    vterm_keyboard_end_paste(emulator_->term);
    restartBlink();
}

bool SshTerminal::sendMouse(QMouseEvent* event, bool pressed) {
    if (!send_ || !emulator_->mouseMode || event->modifiers().testFlag(Qt::ShiftModifier)) return false;
    const auto point = event->pos();
    const auto mod = modifiers(event->modifiers());
    const auto line = cursorForPosition(point).block().blockNumber();
    const int row = line - (document()->blockCount() - (emulator_->alternateActive ? emulator_->alternate.rows : emulator_->normal.rows));
    if (row < 0) return false;
    const int col = qBound(0, (point.x() - int(document()->documentMargin()) + horizontalScrollBar()->value()) /
                           qMax(1, fontMetrics().horizontalAdvance('M')), cells().width() - 1);
    vterm_mouse_move(emulator_->term, row, col, mod);
    const int button = event->button() == Qt::LeftButton ? 1 : event->button() == Qt::MiddleButton ? 2 :
                       event->button() == Qt::RightButton ? 3 : 0;
    if (button) vterm_mouse_button(emulator_->term, button, pressed, mod);
    event->accept();
    return true;
}

void SshTerminal::mousePressEvent(QMouseEvent* event) {
    if (!sendMouse(event, true)) QPlainTextEdit::mousePressEvent(event);
}
void SshTerminal::mouseReleaseEvent(QMouseEvent* event) {
    if (!sendMouse(event, false)) QPlainTextEdit::mouseReleaseEvent(event);
}
void SshTerminal::mouseMoveEvent(QMouseEvent* event) {
    if (!sendMouse(event, false)) QPlainTextEdit::mouseMoveEvent(event);
}
void SshTerminal::wheelEvent(QWheelEvent* event) {
    if (!send_ || !emulator_->mouseMode || event->modifiers().testFlag(Qt::ShiftModifier)) {
        QPlainTextEdit::wheelEvent(event);
        return;
    }
    const int direction = event->angleDelta().y();
    const int count = qBound(1, qAbs(direction) / 120, 12);
    const auto mod = modifiers(event->modifiers());
    for (int i = 0; direction && i < count; ++i)
        vterm_mouse_button(emulator_->term, direction > 0 ? 4 : 5, true, mod);
    event->accept();
}
