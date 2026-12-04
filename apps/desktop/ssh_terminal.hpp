#pragma once

#include <QPlainTextEdit>
#include <QTimer>
#include <functional>
#include <memory>

enum class SshCursorStyle;

class SshTerminal final : public QPlainTextEdit {
public:
    explicit SshTerminal(QWidget* parent);
    ~SshTerminal() override;
    std::function<void(int, int)> resized;
    std::function<void()> searchRequested;

    QSize cells() const;
    void output(const QByteArray &bytes);
    void reset();
    void setSender(std::function<void(QByteArray)> send);
    void setCursorAppearance(SshCursorStyle, bool blinking);
    void setSearch(QString text, bool regularExpression, bool caseSensitive);
    int findNext(bool backwards = false);
    QVariant inputMethodQuery(Qt::InputMethodQuery) const override;

protected:
    bool event(QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    class Emulator;
    std::unique_ptr<Emulator> emulator_;
    void pasteText();
    void restartBlink();
    void updateHighlights();
    void render();
    bool sendMouse(QMouseEvent*, bool pressed);

    QTextCursor position_;
    bool cursorOn_ = true, searchRegex_ = false, searchCase_ = false;
    QString searchText_;
    QString preedit_;
    int preeditCursor_ = 0;
    SshCursorStyle cursorStyle_{};
    bool blinkEnabled_ = true;
    QList<QTextEdit::ExtraSelection> matches_;
    QTimer blink_, highlightTimer_;
    std::function<void(QByteArray)> send_;
};
