#pragma once

#include "components.hpp"
#include <QAction>
#include <QFormLayout>
#include <QHideEvent>
#include <QScrollArea>

namespace navidog::ui::connectionForm {
inline QIcon icon(const QString& name) {
    return QIcon(QStringLiteral(":/connection/icons/") + name + QStringLiteral(".png"));
}

inline void buttonIcon(QAbstractButton* button, const QString& name) {
    button->setIcon(icon(name));
    button->setIconSize(QSize(16, 16));
}

inline QWidget* iconHeading(const QString& iconName, const QString& title,
                             const QString& styleRole = "connectionSectionTitle") {
    auto* widget = new QWidget;
    auto* layout = new QHBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* glyph = new QLabel;
    glyph->setPixmap(icon(iconName).pixmap(QSize(18, 18)));
    auto* label = new QLabel(title);
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(styleRole);
    layout->addWidget(glyph);
    layout->addWidget(label, 1);
    return widget;
}

// All form pages can scroll independently of the tabs and action bar.
inline QWidget* page(QVBoxLayout*& column, QWidget* parent = nullptr) {
    auto* area = new QScrollArea(parent);
    area->setObjectName("connectionFormScroll");
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* contents = new QWidget;
    contents->setObjectName("connectionFormCanvas");
    auto* outer = new QHBoxLayout(contents);
    outer->setContentsMargins(12, 14, 12, 14);
    auto* body = new QWidget;
    body->setMaximumWidth(724);
    body->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    column = new QVBoxLayout(body);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(12);
    column->setAlignment(Qt::AlignTop);
    outer->addWidget(body);
    area->setWidget(contents);
    return area;
}

inline QFormLayout* section(QVBoxLayout* column, const QString& title, const QString& glyph) {
    auto* card = new QFrame;
    card->setObjectName("connectionSection");
    auto* inside = new QVBoxLayout(card);
    inside->setContentsMargins(17, 13, 17, 14);
    inside->setSpacing(9);
    inside->addWidget(iconHeading(glyph, title));
    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(8);
    inside->addLayout(form);
    column->addWidget(card);
    return form;
}

inline void alignLabels(QWidget* root) {
    for (auto* form : root->findChildren<QFormLayout*>()) {
        for (int row = 0; row < form->rowCount(); ++row) {
            auto* item = form->itemAt(row, QFormLayout::LabelRole);
            if (item && item->widget()) item->widget()->setMinimumWidth(136);
        }
    }
}

inline void showRow(QFormLayout* form, QWidget* field, bool shown) {
    field->setVisible(shown);
    if (auto* label = form->labelForField(field)) label->setVisible(shown);
}

inline QHBoxLayout* inlineRow(QWidget* row) {
    auto* fields = new QHBoxLayout(row);
    fields->setContentsMargins(0, 0, 0, 0);
    fields->setSpacing(8);
    return fields;
}

class PasswordInput final : public TextInput {
public:
    explicit PasswordInput(QWidget* parent = nullptr) : TextInput(parent) {
        setEchoMode(QLineEdit::Password);
        reveal_ = addAction(icon("eye"), QLineEdit::TrailingPosition);
        reveal_->setText("显示密码");
        connect(reveal_, &QAction::triggered, this, [this] {
            const bool visible = echoMode() == QLineEdit::Password;
            setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
            reveal_->setIcon(icon(visible ? "eye-off" : "eye"));
            reveal_->setText(visible ? "隐藏密码" : "显示密码");
        });
    }

protected:
    void hideEvent(QHideEvent* event) override {
        mask();
        TextInput::hideEvent(event);
    }

    void changeEvent(QEvent* event) override {
        TextInput::changeEvent(event);
        if (event->type() == QEvent::EnabledChange && !isEnabled()) mask();
    }

private:
    void mask() {
        if (echoMode() == QLineEdit::Password) return;
        setEchoMode(QLineEdit::Password);
        reveal_->setIcon(icon("eye"));
        reveal_->setText("显示密码");
    }

    QAction* reveal_;
};
}
