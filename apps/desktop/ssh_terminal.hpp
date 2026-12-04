#pragma once

#include <QPlainTextEdit>
#include <QTextCharFormat>
#include <QTimer>
#include <functional>
#include <memory>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringDecoder>
#else
#include <QTextCodec>
#endif

class SshTerminal final : public QPlainTextEdit {
public:
    explicit SshTerminal(QWidget* parent);
    std::function<void(int, int)> resized;

    QSize cells() const;
    void output(const QByteArray &bytes);
    void reset();
    void setSender(std::function<void(QByteArray)> send);

protected:
    bool event(QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    void pasteText();
    void restartBlink();
    void controlSequence(QChar command, QTextCursor &cursor);
    void graphicRendition(const QVector<int>& values);
    QTextCharFormat format() const;
    void setColumn(QTextCursor &cursor, int column) const;

    enum class Escape { None, Start, Csi, Intermediate, String, StringEnd };
    Escape escape_ = Escape::None;
    QString parameters_;
    bool discardedParameters_ = false;
    QTextCursor position_, savedPosition_;
    QTextCharFormat style_;
    bool reverse_ = false, cursorVisible_ = true, blinking_ = true, cursorOn_ = true;
    bool applicationCursor_ = false, bracketedPaste_ = false;
    QTimer blink_;
    std::function<void(QByteArray)> send_;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QStringDecoder decoder_{QStringDecoder::Utf8};
#else
    std::unique_ptr<QTextDecoder> decoder_{QTextCodec::codecForName("UTF-8")->makeDecoder()};
#endif
};
