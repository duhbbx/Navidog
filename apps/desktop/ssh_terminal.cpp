#include "ssh_terminal.hpp"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QTextBlock>
#include <utility>

namespace {
constexpr int maxColumn = 16383;

QColor terminalColor(int index) {
    const QRgb basic[] = {
        0x202833, 0xb53f49, 0x277a47, 0x98631d, 0x246bb0, 0x804e9a, 0x16807d, 0xc4cdd6,
        0x667789, 0xe16269, 0x52a86a, 0xc48d3e, 0x518bd1, 0xa772c5, 0x39a6a7, 0xf1f4f8,
    };
    if (index < 0 || index > 255) return {};
    if (index < 16) return QColor::fromRgb(basic[index]);
    if (index >= 232) {
        const int shade = 8 + (index - 232) * 10;
        return QColor(shade, shade, shade);
    }
    const int levels[] = {0, 95, 135, 175, 215, 255};
    const int cube = index - 16;
    return QColor(levels[cube / 36], levels[cube / 6 % 6], levels[cube % 6]);
}

bool controlKey(const QKeyEvent &event) {
#ifdef Q_OS_MAC
    return event.modifiers().testFlag(Qt::MetaModifier);
#else
    return event.modifiers().testFlag(Qt::ControlModifier);
#endif
}
}

SshTerminal::SshTerminal(QWidget* parent) : QPlainTextEdit(parent), blink_(this) {
    setObjectName("sshTerminal");
    setAccessibleName("SSH 终端");
    setReadOnly(true);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setTabChangesFocus(false);
    setUndoRedoEnabled(false);
    const auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    setFont(fixed);
    setStyleSheet(QString("QPlainTextEdit#sshTerminal { font-family: \"%1\"; padding: 6px; }")
                  .arg(fixed.family()));
    setMaximumBlockCount(6000);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    position_ = QTextCursor(document());
    blink_.setObjectName("sshCursorBlink");
    connect(&blink_, &QTimer::timeout, this, [this] {
        cursorOn_ = !cursorOn_;
        viewport()->update(cursorRect(position_).adjusted(0, 0, 3, 0));
    });
}

QSize SshTerminal::cells() const {
    const auto metrics = fontMetrics();
    const int cellWidth = qMax(1, metrics.horizontalAdvance('M'));
    const int lineHeight = qMax(1, metrics.lineSpacing());
    return {qMax(1, viewport()->width() / cellWidth), qMax(1, viewport()->height() / lineHeight)};
}

void SshTerminal::setSender(std::function<void(QByteArray)> send) {
    send_ = std::move(send);
    restartBlink();
}

void SshTerminal::restartBlink() {
    cursorOn_ = true;
    const int period = QApplication::cursorFlashTime();
    if (send_ && hasFocus() && cursorVisible_ && blinking_ && period > 0)
        blink_.start(qMax(120, period / 2));
    else
        blink_.stop();
    viewport()->update();
}

QTextCharFormat SshTerminal::format() const {
    auto format = style_;
    if (reverse_) {
        const auto text = format.hasProperty(QTextFormat::ForegroundBrush) ? format.foreground() : palette().text();
        const auto background = format.hasProperty(QTextFormat::BackgroundBrush) ? format.background() : palette().base();
        format.setForeground(background);
        format.setBackground(text);
    }
    return format;
}

void SshTerminal::graphicRendition(const QVector<int>& values) {
    for (int i = 0; i < values.size(); ++i) {
        const int value = values.at(i);
        if (value == 0) {
            style_ = {};
            reverse_ = false;
        } else if (value == 1 || value == 22) style_.setFontWeight(value == 1 ? QFont::Bold : QFont::Normal);
        else if (value == 3 || value == 23) style_.setFontItalic(value == 3);
        else if (value == 4 || value == 24) style_.setFontUnderline(value == 4);
        else if (value == 7 || value == 27) reverse_ = value == 7;
        else if (value == 9 || value == 29) style_.setFontStrikeOut(value == 9);
        else if (value == 39) style_.clearForeground();
        else if (value == 49) style_.clearBackground();
        else if (value >= 30 && value <= 37) style_.setForeground(terminalColor(value - 30));
        else if (value >= 40 && value <= 47) style_.setBackground(terminalColor(value - 40));
        else if (value >= 90 && value <= 97) style_.setForeground(terminalColor(value - 82));
        else if (value >= 100 && value <= 107) style_.setBackground(terminalColor(value - 92));
        else if ((value == 38 || value == 48) && i + 1 < values.size()) {
            const int type = values.at(++i);
            QColor color;
            if (type == 5 && i + 1 < values.size())
                color = terminalColor(values.at(++i));
            else if (type == 2 && i + 3 < values.size()) {
                const int r = values.at(i + 1), g = values.at(i + 2), b = values.at(i + 3);
                color = QColor(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255));
                i += 3;
            }
            if (color.isValid()) {
                if (value == 38) style_.setForeground(color);
                else style_.setBackground(color);
            }
        }
    }
}

void SshTerminal::setColumn(QTextCursor &cursor, int column) const {
    column = qBound(0, column, maxColumn);
    const auto block = cursor.block();
    const int length = block.length() - 1;
    cursor.setPosition(block.position() + qMin(length, column));
    if (column > length) cursor.insertText(QString(column - length, ' '), format());
}

void SshTerminal::controlSequence(QChar command, QTextCursor &cursor) {
    const bool privateMode = parameters_.startsWith('?');
    QVector<int> values;
    const auto fields = (privateMode ? parameters_.mid(1) : parameters_).split(';');
    for (const auto &field : fields) {
        bool valid = false;
        const int value = field.toInt(&valid);
        if (!valid && !field.isEmpty()) return;
        values << qBound(0, value, maxColumn);
    }
    const int count = qMax(1, values.value(0));
    const int column = cursor.positionInBlock();
    const int endOfLine = cursor.block().position() + cursor.block().length() - 1;

    if (privateMode) {
        if (command != 'h' && command != 'l') return;
        const bool enabled = command == 'h';
        for (const int value : values) {
            if (value == 1) applicationCursor_ = enabled;
            else if (value == 12) blinking_ = enabled;
            else if (value == 25) cursorVisible_ = enabled;
            else if (value == 2004) bracketedPaste_ = enabled;
        }
        return;
    }

    switch (command.unicode()) {
    case 'm': graphicRendition(values); break;
    case 'A': case 'B': {
        const int last = document()->blockCount() - 1;
        const int first = qMax(0, last - cells().height() + 1);
        const auto row = qBound(first, cursor.blockNumber() + (command == 'A' ? -count : count), last);
        cursor.setPosition(document()->findBlockByNumber(row).position());
        setColumn(cursor, column);
        break;
    }
    case 'C': setColumn(cursor, column + count); break;
    case 'D': setColumn(cursor, column - count); break;
    case 'G': setColumn(cursor, count - 1); break;
    case 'H': case 'f': {
        const int first = qMax(0, document()->blockCount() - cells().height());
        const int row = qMin(document()->blockCount() - 1, first + count - 1);
        cursor.setPosition(document()->findBlockByNumber(row).position());
        setColumn(cursor, qMax(1, values.value(1)) - 1);
        break;
    }
    case 'K':
        if (values.value(0) == 0) {
            cursor.setPosition(endOfLine, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        } else {
            cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
            if (values.value(0) == 2) {
                cursor.setPosition(cursor.block().position());
                cursor.setPosition(endOfLine, QTextCursor::KeepAnchor);
                cursor.removeSelectedText();
                setColumn(cursor, column);
            } else if (values.value(0) == 1) {
                cursor.insertText(QString(column, ' '), format());
            }
        }
        break;
    case 'J':
        if (values.value(0) == 2 || values.value(0) == 3) cursor.select(QTextCursor::Document);
        else if (values.value(0) == 0) cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        if (cursor.hasSelection()) cursor.removeSelectedText();
        break;
    case 'P': case 'X': {
        const int position = cursor.position();
        const int amount = qMin(count, endOfLine - position);
        cursor.setPosition(position + amount, QTextCursor::KeepAnchor);
        if (command == 'P') cursor.removeSelectedText();
        else cursor.insertText(QString(amount, ' '), format());
        cursor.setPosition(position);
        break;
    }
    case '@': {
        const int position = cursor.position();
        const int remaining = qMax(0, maxColumn + 1 - cursor.block().length());
        cursor.insertText(QString(qMin(count, remaining), ' '), format());
        cursor.setPosition(position);
        break;
    }
    case 's': savedPosition_ = cursor; break;
    case 'u': if (!savedPosition_.isNull()) cursor = savedPosition_; break;
    default: break;
    }
}

void SshTerminal::output(const QByteArray &bytes) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QString decoded = decoder_(bytes);
#else
    const QString decoded = decoder_->toUnicode(bytes);
#endif
    QTextCursor cursor(position_);
    cursor.beginEditBlock();
    QString text;
    int pendingColumn = cursor.positionInBlock();
    auto flush = [&] {
        if (text.isEmpty()) return;
        if (cursor.positionInBlock() < cursor.block().length() - 1) {
            const int count = qMin(int(text.size()), cursor.block().length() - 1 - cursor.positionInBlock());
            int end = cursor.position() + count;
            if (document()->characterAt(end).isLowSurrogate()) ++end;
            cursor.setPosition(end, QTextCursor::KeepAnchor);
        }
        cursor.insertText(text, format());
        text.clear();
        pendingColumn = cursor.positionInBlock();
    };
    for (const auto ch : decoded) {
        if (escape_ == Escape::Start) {
            if (ch == '[') {
                parameters_.clear();
                discardedParameters_ = false;
                escape_ = Escape::Csi;
            } else if (ch == ']' || ch == 'P' || ch == '_' || ch == '^' || ch == 'X') {
                escape_ = Escape::String;
            } else {
                if (ch == '7') savedPosition_ = cursor;
                if (ch == '8' && !savedPosition_.isNull()) cursor = savedPosition_;
                escape_ = ch.unicode() >= 0x20 && ch.unicode() <= 0x2f ? Escape::Intermediate : Escape::None;
            }
            continue;
        }
        if (escape_ == Escape::String || escape_ == Escape::StringEnd) {
            if (ch == QChar(7) || (escape_ == Escape::StringEnd && ch == '\\')) escape_ = Escape::None;
            else escape_ = ch == QChar(27) ? Escape::StringEnd : Escape::String;
            continue;
        }
        if (escape_ == Escape::Csi || escape_ == Escape::Intermediate) {
            const auto value = ch.unicode();
            if (value >= (escape_ == Escape::Csi ? 0x40 : 0x30) && value <= 0x7e) {
                if (escape_ == Escape::Csi && !discardedParameters_) controlSequence(ch, cursor);
                escape_ = Escape::None;
                pendingColumn = cursor.positionInBlock();
            } else if (ch == QChar(27)) escape_ = Escape::Start;
            else if (parameters_.size() < 96) parameters_ += ch;
            else discardedParameters_ = true;
            continue;
        }
        if (ch.unicode() >= 0x20 && ch.unicode() != 0x7f) {
            text += ch;
            if (++pendingColumn >= maxColumn && !ch.isHighSurrogate()) {
                flush();
                cursor.movePosition(QTextCursor::EndOfBlock);
                cursor.insertBlock();
                pendingColumn = 0;
            }
            continue;
        }
        flush();
        if (ch == '\n') {
            if (cursor.block().next().isValid()) cursor.movePosition(QTextCursor::NextBlock);
            else {
                cursor.movePosition(QTextCursor::EndOfBlock);
                cursor.insertBlock();
            }
        } else if (ch == '\r') cursor.movePosition(QTextCursor::StartOfBlock);
        else if (ch == '\b' && cursor.positionInBlock() > 0) cursor.movePosition(QTextCursor::PreviousCharacter);
        else if (ch == '\t') setColumn(cursor, (cursor.positionInBlock() / 8 + 1) * 8);
        else if (ch == QChar(27)) escape_ = Escape::Start;
        pendingColumn = cursor.positionInBlock();
    }
    flush();
    cursor.endEditBlock();
    position_ = cursor;
    constexpr int maximumCharacters = 1024 * 1024;
    if (document()->characterCount() > maximumCharacters) {
        QTextCursor trim(document());
        trim.setPosition(document()->characterCount() - maximumCharacters);
        trim.movePosition(QTextCursor::Start, QTextCursor::KeepAnchor);
        trim.removeSelectedText();
    }
    if (!textCursor().hasSelection()) {
        setTextCursor(position_);
        ensureCursorVisible();
    }
    restartBlink();
}

void SshTerminal::reset() {
    clear();
    position_ = QTextCursor(document());
    savedPosition_ = {};
    escape_ = Escape::None;
    parameters_.clear();
    style_ = {};
    reverse_ = applicationCursor_ = bracketedPaste_ = false;
    cursorVisible_ = blinking_ = true;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    decoder_.resetState();
#else
    decoder_.reset(QTextCodec::codecForName("UTF-8")->makeDecoder());
#endif
    restartBlink();
}

bool SshTerminal::event(QEvent* event) {
    if (send_ && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Tab) {
        keyPressEvent(static_cast<QKeyEvent*>(event));
        return true;
    }
    if (send_ && event->type() == QEvent::ShortcutOverride) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Delete ||
            key->key() == Qt::Key_Tab || key->matches(QKeySequence::Copy) ||
            key->matches(QKeySequence::Paste) || key->matches(QKeySequence::SelectAll) ||
            (controlKey(*key) && key->key() >= Qt::Key_A && key->key() <= Qt::Key_Z)) {
            event->accept();
            return true;
        }
    }
    return QPlainTextEdit::event(event);
}

void SshTerminal::paintEvent(QPaintEvent* event) {
    QPlainTextEdit::paintEvent(event);
    if (!send_ || !hasFocus() || !cursorOn_ || !cursorVisible_ || textCursor().hasSelection()) return;
    const auto caret = cursorRect(position_);
    if (!viewport()->rect().intersects(caret)) return;
    QPainter painter(viewport());
    painter.fillRect(QRect(caret.x(), caret.y(), 2, caret.height()), palette().text());
}

void SshTerminal::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    const auto size = cells();
    if (resized) resized(size.width(), size.height());
}

void SshTerminal::focusInEvent(QFocusEvent* event) {
    QPlainTextEdit::focusInEvent(event);
    restartBlink();
}

void SshTerminal::focusOutEvent(QFocusEvent* event) {
    QPlainTextEdit::focusOutEvent(event);
    blink_.stop();
    viewport()->update();
}

void SshTerminal::keyPressEvent(QKeyEvent* event) {
    if (!send_) { QPlainTextEdit::keyPressEvent(event); return; }
    if (event->matches(QKeySequence::Copy) && textCursor().hasSelection()) { copy(); return; }
    if (event->matches(QKeySequence::Paste)) { pasteText(); return; }
    if (event->matches(QKeySequence::SelectAll)) { selectAll(); return; }

    QByteArray data;
    const bool control = controlKey(*event);
    if (control && event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
        data += char(event->key() - Qt::Key_A + 1);
    else {
        const auto arrow = applicationCursor_ ? QByteArray("\x1bO") : QByteArray("\x1b[");
        switch (event->key()) {
        case Qt::Key_Return: case Qt::Key_Enter: data = "\r"; break;
        case Qt::Key_Backspace: data = "\x7f"; break;
        case Qt::Key_Tab: data = "\t"; break;
        case Qt::Key_Escape: data = "\x1b"; break;
        case Qt::Key_Up: data = arrow + 'A'; break;
        case Qt::Key_Down: data = arrow + 'B'; break;
        case Qt::Key_Right: data = arrow + 'C'; break;
        case Qt::Key_Left: data = arrow + 'D'; break;
        case Qt::Key_Home: data = arrow + 'H'; break;
        case Qt::Key_End: data = arrow + 'F'; break;
        case Qt::Key_Delete: data = "\x1b[3~"; break;
        default:
            if (!control && !(event->modifiers() & Qt::ControlModifier)) data = event->text().toUtf8();
            break;
        }
    }
    if (!data.isEmpty()) {
        send_(std::move(data));
        restartBlink();
    }
    event->accept();
}

void SshTerminal::inputMethodEvent(QInputMethodEvent* event) {
    if (send_ && !event->commitString().isEmpty()) send_(event->commitString().toUtf8());
    else QPlainTextEdit::inputMethodEvent(event);
}

void SshTerminal::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu;
    auto* copyAction = menu.addAction("复制");
    copyAction->setEnabled(textCursor().hasSelection());
    connect(copyAction, &QAction::triggered, this, &QPlainTextEdit::copy);
    auto* pasteAction = menu.addAction("粘贴到终端");
    pasteAction->setEnabled(bool(send_));
    connect(pasteAction, &QAction::triggered, this, [this] { pasteText(); });
    menu.exec(event->globalPos());
}

void SshTerminal::pasteText() {
    if (!send_) return;
    auto text = QApplication::clipboard()->text();
    text.replace("\r\n", "\n");
    text.replace('\n', '\r');
    auto bytes = text.toUtf8();
    if (bracketedPaste_) bytes = "\x1b[200~" + bytes + "\x1b[201~";
    send_(std::move(bytes));
    restartBlink();
}
