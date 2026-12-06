#include "message_dialog.hpp"

#include "components.hpp"
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QPlainTextEdit>
#include <QScreen>
#include <QScrollArea>

namespace navidog::ui {
namespace {

QString buttonLabel(QMessageBox::StandardButton button) {
    switch (button) {
    case QMessageBox::Ok: return "确定";
    case QMessageBox::Yes: return "确认";
    case QMessageBox::No: return "否";
    case QMessageBox::Save: return "保存";
    case QMessageBox::Discard: return "不保存";
    case QMessageBox::Cancel: return "取消";
    case QMessageBox::Close: return "关闭";
    default: return {};
    }
}

QPixmap messageIcon(QMessageBox::Icon icon) {
    const bool alert = icon == QMessageBox::Question || icon == QMessageBox::Warning ||
                       icon == QMessageBox::Critical;
    QPixmap tile(76, 76);
    tile.setDevicePixelRatio(2);
    tile.fill(Qt::transparent);
    QPainter painter(&tile);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(alert ? "#fff2d9" : "#e6f1fb"));
    painter.drawRoundedRect(QRectF(0, 0, 38, 38), 9, 9);
    if (alert) {
        painter.setPen(QPen(QColor("#a36014"), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        QPainterPath outline;
        outline.moveTo(17, 10.5);
        outline.quadTo(19, 7, 21, 10.5);
        outline.lineTo(29.5, 25);
        outline.quadTo(31.2, 28, 27.5, 28);
        outline.lineTo(10.5, 28);
        outline.quadTo(6.8, 28, 8.5, 25);
        outline.closeSubpath();
        painter.drawPath(outline);
        painter.drawLine(QPointF(19, 15.5), QPointF(19, 20.5));
        painter.drawPoint(QPointF(19, 24));
    } else {
        quickActionIcon(QuickActionIcon::Info, false, QColor("#245f96"))
            .paint(&painter, QRect(8, 8, 22, 22));
    }
    return tile;
}

QMessageBox::StandardButton runMessage(QMessageBox::Icon icon, QWidget* parent, const QString& title,
                                      const QString& text, QMessageBox::StandardButtons buttons,
                                      QMessageBox::StandardButton defaultButton) {
    MessageDialog dialog(icon, title, text, buttons, parent);
    if (defaultButton != QMessageBox::NoButton) dialog.setDefaultButton(defaultButton);
    return static_cast<QMessageBox::StandardButton>(dialog.exec());
}

} // namespace

MessageDialog::MessageDialog(QMessageBox::Icon icon, const QString& title, const QString& text,
                             QMessageBox::StandardButtons buttons, QWidget* parent)
    : QDialog(parent), text_(new QLabel(text)), informative_(new QLabel),
      body_(new QScrollArea(this)), details_(new QPlainTextEdit(this)),
      reveal_(new PushButton("显示详情")), buttons_(new QDialogButtonBox(this)) {
    setObjectName("messageDialog");
    setWindowTitle(title);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setStyleSheet(R"(
        QDialog { color:#20384f; background:#ffffff; }
        QWidget#messageHeader, QWidget#messageBody { background:#ffffff; }
        QLabel { background:transparent; color:#314b62; border:0; }
        QLabel#messageTitle { font-size:17px; font-weight:600; color:#20384f; }
        QLabel#messageDescription, QLabel#messageInformative { font-size:13px; }
        QLabel#messageInformative { color:#536b81; }
        QScrollArea#messageScroll { background:#ffffff; border:0; }
        QWidget#messageFooter { background:#f2f6fa; border-top:1px solid #d9e4ef; }
        QPushButton { background:#ffffff; border:1px solid #c7d6e5; border-radius:6px;
                      min-height:20px; min-width:60px; padding:5px 12px; color:#23435f; }
        QPushButton:hover { background:#e8f1f9; border-color:#abc4dc; }
        QPushButton:pressed { background:#dceaf7; }
        QPushButton[messagePrimary=true] { background:#245f96; border-color:#245f96; color:#ffffff; }
        QPushButton[messagePrimary=true]:hover { background:#1c4e7e; border-color:#1c4e7e; }
        QPushButton[messageDiscard=true] { color:#9a4529; }
        QPushButton:focus { border:2px solid #6e9dca; padding:4px 11px; }
        QPlainTextEdit { background:#f5f8fb; border:1px solid #d9e4ef; border-radius:6px; }
    )");

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->setSizeConstraint(QLayout::SetFixedSize);

    auto* header = new QWidget(this);
    header->setObjectName("messageHeader");
    auto* heading = new QHBoxLayout(header);
    heading->setContentsMargins(20, 17, 20, 8);
    heading->setSpacing(11);
    auto* artwork = new QLabel(header);
    artwork->setPixmap(messageIcon(icon));
    heading->addWidget(artwork);
    auto* titleLabel = new QLabel(title, header);
    titleLabel->setObjectName("messageTitle");
    titleLabel->setTextFormat(Qt::PlainText);
    titleLabel->setWordWrap(true);
    heading->addWidget(titleLabel, 1);
    layout->addWidget(header);

    auto* content = new QWidget;
    content->setObjectName("messageBody");
    auto* paragraphs = new QVBoxLayout(content);
    paragraphs->setContentsMargins(20, 0, 20, 17);
    paragraphs->setSpacing(8);
    text_->setObjectName("messageDescription");
    informative_->setObjectName("messageInformative");
    text_->setTextFormat(Qt::PlainText);
    informative_->setTextFormat(Qt::PlainText);
    for (auto* label : {text_, informative_}) {
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        paragraphs->addWidget(label);
    }
    informative_->hide();
    body_->setObjectName("messageScroll");
    body_->setWidget(content);
    body_->setWidgetResizable(true);
    body_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(body_);

    details_->setReadOnly(true);
    details_->setAccessibleName("详细信息");
    details_->setFixedHeight(145);
    auto* detailArea = new QWidget(this);
    auto* detailLayout = new QVBoxLayout(detailArea);
    detailLayout->setContentsMargins(20, 0, 20, 12);
    detailLayout->addWidget(details_);
    detailArea->hide();
    layout->addWidget(detailArea);

    auto* footer = new QWidget(this);
    footer->setObjectName("messageFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    auto* actions = new QHBoxLayout(footer);
    actions->setContentsMargins(14, 11, 14, 11);
    reveal_->setObjectName("showMessageDetails");
    reveal_->setAutoDefault(false);
    reveal_->hide();
    connect(reveal_, &QPushButton::clicked, this, [this, detailArea] {
        const bool expanded = detailArea->isHidden();
        detailArea->setVisible(expanded);
        reveal_->setText(expanded ? "收起详情" : "显示详情");
    });
    actions->addWidget(reveal_);
    actions->addStretch();
    actions->addWidget(buttons_);
    layout->addWidget(footer);

    buttons_->setStandardButtons(QDialogButtonBox::StandardButtons(static_cast<int>(buttons)));
    for (auto* candidate : buttons_->buttons()) {
        const auto standard = static_cast<QMessageBox::StandardButton>(buttons_->standardButton(candidate));
        const auto label = buttonLabel(standard);
        if (!label.isEmpty()) candidate->setText(label);
        if (standard == QMessageBox::Discard) candidate->setProperty("messageDiscard", true);
    }
    connect(buttons_, &QDialogButtonBox::clicked, this, [this](QAbstractButton* clicked) {
        clickedButton_ = clicked;
        const auto standard = buttons_->standardButton(clicked);
        done(standard == QDialogButtonBox::NoButton ? int(QDialog::Accepted) : int(standard));
    });
}

QMessageBox::StandardButton MessageDialog::question(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Question, parent, title, text, buttons, defaultButton);
}

QMessageBox::StandardButton MessageDialog::warning(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Warning, parent, title, text, buttons, defaultButton);
}

QMessageBox::StandardButton MessageDialog::information(QWidget* parent, const QString& title, const QString& text,
    QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton) {
    return runMessage(QMessageBox::Information, parent, title, text, buttons, defaultButton);
}

QPushButton* MessageDialog::addButton(const QString& text, QMessageBox::ButtonRole role) {
    auto* push = new PushButton(text, buttons_);
    buttons_->addButton(push, static_cast<QDialogButtonBox::ButtonRole>(role));
    return push;
}

QPushButton* MessageDialog::addButton(QMessageBox::StandardButton standard) {
    auto* push = buttons_->addButton(static_cast<QDialogButtonBox::StandardButton>(standard));
    const auto label = buttonLabel(standard);
    if (push && !label.isEmpty()) push->setText(label);
    return push;
}

QPushButton* MessageDialog::button(QMessageBox::StandardButton standard) const {
    return buttons_->button(static_cast<QDialogButtonBox::StandardButton>(standard));
}

void MessageDialog::setDefaultButton(QMessageBox::StandardButton standard) {
    setDefaultButton(button(standard));
}

void MessageDialog::setDefaultButton(QPushButton* button) {
    defaultButton_ = button;
    if (button) button->setDefault(true);
}

QString MessageDialog::text() const { return text_->text(); }
QString MessageDialog::detailedText() const { return details_->toPlainText(); }

void MessageDialog::setInformativeText(const QString& text) {
    informative_->setText(text);
    informative_->setVisible(!text.isEmpty());
}

void MessageDialog::setDetailedText(const QString& text) {
    details_->setPlainText(text);
    reveal_->setVisible(!text.isEmpty());
}

void MessageDialog::reject() {
    if (auto* cancel = button(QMessageBox::Cancel)) cancel->click();
    else QDialog::reject();
}

void MessageDialog::setVisible(bool visible) {
    if (!visible || isVisible()) {
        QDialog::setVisible(visible);
        return;
    }
    const auto* display = parentWidget() ? parentWidget()->screen() : QGuiApplication::primaryScreen();
    const auto available = display ? display->availableGeometry().size() : QSize(800, 600);
    const int width = qMin(available.width() - 24, qMax(466, layout()->minimumSize().width()));
    body_->setFixedWidth(width);
    const int paragraphWidth = width - 40;
    const int bodyHeight = text_->heightForWidth(paragraphWidth) + 17 +
        (informative_->isHidden() ? 0 : informative_->heightForWidth(paragraphWidth) + 8);
    body_->setFixedHeight(qBound(40, bodyHeight, qMax(40, available.height() / 2 - 80)));
    QPushButton* primary = nullptr;
    for (auto* candidate : buttons_->buttons()) {
        const auto role = buttons_->buttonRole(candidate);
        if (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole)
            primary = qobject_cast<QPushButton*>(candidate);
    }
    if (!primary && defaultButton_ == button(QMessageBox::Close)) primary = defaultButton_;
    if (primary && !primary->property("messagePrimary").toBool()) {
        primary->setProperty("messagePrimary", true);
        primary->style()->unpolish(primary);
        primary->style()->polish(primary);
    }
    if (!defaultButton_) defaultButton_ = button(QMessageBox::Cancel);
    if (!defaultButton_) defaultButton_ = primary;
    if (defaultButton_) {
        defaultButton_->setDefault(true);
        defaultButton_->setFocus();
    }
    layout()->activate();
    QDialog::setVisible(true);
}

} // namespace navidog::ui
