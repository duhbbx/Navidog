#pragma once

#include "components.hpp"
#include <QScrollArea>
#include <QSplitter>

namespace quesail::ui {

class PreferenceSwitch final : public CheckBox {
public:
    explicit PreferenceSwitch(const QString& title = {}) {
        setText(title);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(38, 24);
    }

protected:
    bool hitButton(const QPoint& point) const override { return rect().contains(point); }

    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF track(2, 3, 34, 18);
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor("#5992c3"), 1.5));
            painter.drawRoundedRect(track.adjusted(-1.5, -1.5, 1.5, 1.5), 11, 11);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(isChecked() ? QColor(isEnabled() ? "#2774ae" : "#a4bfd4")
                                     : QColor(isEnabled() ? "#bdcad6" : "#dbe3eb"));
        painter.drawRoundedRect(track, 9, 9);
        painter.setBrush(Qt::white);
        painter.drawEllipse(QRectF(isChecked() ? 20 : 4, 5, 14, 14));
    }
};

class PreferenceForm final : public QVBoxLayout {
public:
    explicit PreferenceForm(QWidget* parent) : QVBoxLayout(parent) {
        setContentsMargins(2, 3, 10, 10);
        setSpacing(10);
        addStretch();
    }

    void section(const QString& title = {}) {
        if (!title.isEmpty()) {
            auto* heading = new QLabel(title);
            heading->setObjectName("preferenceSection");
            append(heading);
        }
        auto* group = new QFrame;
        group->setObjectName("preferenceGroup");
        rows_ = new QVBoxLayout(group);
        rows_->setContentsMargins(0, 0, 0, 0);
        rows_->setSpacing(0);
        append(group);
    }

    void addRow(const QString& title, QWidget* field, const QString& detail = {}, bool wide = false) {
        if (!rows_) section();
        auto* row = new QWidget;
        row->setObjectName(rows_->count() ? "preferenceNextRow" : "preferenceFirstRow");
        row->setAttribute(Qt::WA_StyledBackground);
        row->setProperty("preferenceTitle", title);
        row->setProperty("preferenceDetail", detail);
        auto* layout = wide ? static_cast<QBoxLayout*>(new QVBoxLayout(row))
                            : static_cast<QBoxLayout*>(new QHBoxLayout(row));
        layout->setContentsMargins(13, 8, 13, 8);
        layout->setSpacing(wide ? 7 : 16);
        auto* titleText = new QLabel(title);
        titleText->setObjectName("preferenceLabel");
        titleText->setWordWrap(true);
        titleText->setBuddy(field);
        if (field->accessibleName().isEmpty())
            field->setAccessibleName(title);
        if (auto* toggle = qobject_cast<QCheckBox*>(field))
            toggle->setText({});
        if (detail.isEmpty()) {
            layout->addWidget(titleText, wide ? 0 : 1);
        } else {
            auto* textLayout = new QVBoxLayout;
            textLayout->setSpacing(3);
            textLayout->addWidget(titleText);
            auto* help = new QLabel(detail);
            help->setObjectName("preferenceHelp");
            help->setWordWrap(true);
            textLayout->addWidget(help);
            layout->addLayout(textLayout, wide ? 0 : 1);
        }
        if (qobject_cast<QAbstractSpinBox*>(field)) {
            field->setFixedWidth(qobject_cast<QDoubleSpinBox*>(field) ? 128 : 112);
        } else if (qobject_cast<QComboBox*>(field)) {
            field->setMinimumWidth(144);
            field->setMaximumWidth(220);
        }
        layout->addWidget(field, 0, wide ? Qt::Alignment{} : Qt::AlignVCenter);
        rows_->addWidget(row);
        row->setFocusProxy(field);
    }

    void addRow(QCheckBox* toggle, const QString& detail = {}) { addRow(toggle->text(), toggle, detail); }

    void addNote(QLabel* note) {
        note->setObjectName("preferenceHelp");
        note->setWordWrap(true);
        append(note);
        rows_ = nullptr;
    }

private:
    void append(QWidget* widget) { insertWidget(count() - 1, widget); }
    QVBoxLayout* rows_ = nullptr;
};

inline QScrollArea* preferenceScroll(QWidget* content) {
    auto* scroll = new QScrollArea;
    scroll->setObjectName("preferenceScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    return scroll;
}

class PreferencePreviewSplit final : public QSplitter {
public:
    PreferencePreviewSplit() : QSplitter(Qt::Vertical) {
        setObjectName("preferencePreviewSplit");
        setChildrenCollapsible(false);
        setHandleWidth(10);
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        const auto orientation = event->size().width() >= 790 ? Qt::Horizontal : Qt::Vertical;
        if (orientation != this->orientation()) {
            setOrientation(orientation);
            setSizes(orientation == Qt::Horizontal ? QList<int>{440, 395} : QList<int>{310, 215});
        }
        QSplitter::resizeEvent(event);
    }
};

inline void applyPreferencesTheme(QDialog& dialog) {
    applyTheme(&dialog);
    dialog.setStyleSheet(dialog.styleSheet() + QStringLiteral(R"(
        QDialog#applicationSettings, QWidget#settingsContent { background:#fbfcfe; }
        QFrame#settingsSidebar { background:#eef3f8; border-right:1px solid #dbe5ee; }
        QListWidget#settingsCategories { border:0; background:transparent; outline:0; }
        QListWidget#settingsCategories::item { padding:9px 9px; margin:2px 0; border:1px solid transparent; border-radius:7px; }
        QListWidget#settingsCategories::item:hover { background:#e5edf5; }
        QListWidget#settingsCategories::item:selected { background:#d8eafb; border-color:#b7d6ef; color:#194c7c; }
        QLabel#settingsPageTitle { font-size:20px; font-weight:650; color:#18324b; }
        QLineEdit#settingsSearch { background:#f3f7fb; border:1px solid #d1dce8; border-radius:7px; padding:5px 8px; min-height:20px; }
        QLineEdit#settingsSearch:focus { border-color:#6094c3; background:#fff; }
        QScrollArea#preferenceScroll, QWidget#settingsPage { background:#fbfcfe; border:0; }
        QWidget#aiModelPreferences, QStackedWidget#aiSettingsStack { background:#fbfcfe; }
        QLabel#preferenceSection { font-size:13px; font-weight:650; color:#35516b; padding:1px 2px; }
        QLabel#preferenceLabel { font-weight:500; }
        QLabel#preferenceHelp, QLabel#mcpEffectivePermission { font-size:11px; color:#586e83; }
        QLabel#aiEmptyProfiles { background:#f3f7fb; color:#586e83; border:1px dashed #bdcedd; border-radius:7px; padding:10px; }
        QTreeWidget#aiProfileList, QTreeWidget#mcpToolList { background:#fff; border:1px solid #dbe5ee; border-radius:6px; }
        QTreeWidget#aiProfileList::item, QTreeWidget#mcpToolList::item { padding:3px 5px; }
        QTreeWidget#aiProfileList::item:selected, QTreeWidget#mcpToolList::item:selected { background:#d8eafb; color:#194c7c; }
        QTreeWidget#aiProfileList QHeaderView::section, QTreeWidget#mcpToolList QHeaderView::section { background:#eef3f8; color:#35516b; padding:5px 8px; border:0; border-bottom:1px solid #dbe5ee; }
        QPlainTextEdit#mcpConfigPreview { background:#f3f7fb; color:#18324b; }
        QLabel#preferenceHelp:disabled, QLabel#preferenceLabel:disabled { color:#8495a5; }
        QFrame#preferenceGroup, QFrame#settingsPreviewCard { background:#fff; border:1px solid #dbe5ed; border-radius:8px; }
        QFrame#preferenceGroup[authorizationTarget="true"] { border-color:#6094c3; }
        QLabel#mcpAuthorizationTarget { color:#194c7c; font-weight:500; }
        QWidget#preferenceNextRow { border-top:1px solid #edf1f6; }
        QFrame#settingsFooter { background:#f5f8fb; border-top:1px solid #dbe5ed; }
        QDialog#applicationSettings QSpinBox, QDialog#applicationSettings QDoubleSpinBox, QDialog#applicationSettings QComboBox { border:1px solid #cfdce8; border-radius:5px; min-height:20px; padding-left:8px; }
        QDialog#applicationSettings QSpinBox::up-button, QDialog#applicationSettings QDoubleSpinBox::up-button { border:0; width:21px; subcontrol-origin:border; subcontrol-position:top right; }
        QDialog#applicationSettings QSpinBox::down-button, QDialog#applicationSettings QDoubleSpinBox::down-button { border:0; width:21px; subcontrol-origin:border; subcontrol-position:bottom right; }
        QDialog#applicationSettings QSpinBox::up-arrow, QDialog#applicationSettings QDoubleSpinBox::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
        QDialog#applicationSettings QSpinBox::down-arrow, QDialog#applicationSettings QDoubleSpinBox::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
        QDialog#applicationSettings QComboBox:focus, QDialog#applicationSettings QSpinBox:focus, QDialog#applicationSettings QDoubleSpinBox:focus { border-color:#6094c3; }
        QTabWidget#formatCategoryTabs::pane { background:#fbfcfe; border:0; }
        QTabBar#preferenceFormatTabs::tab { background:#edf3f9; color:#3c5872; min-width:0; border:1px solid transparent; border-radius:5px; padding:6px 7px; margin-right:2px; }
        QTabBar#preferenceFormatTabs::tab:selected { background:#dcecfb; border-color:#c1dbf0; color:#205488; }
        QSplitter#preferencePreviewSplit::handle { background:transparent; }
        QListWidget#settingsSearchResults { background:#fff; border:1px solid #dbe5ed; border-radius:8px; outline:0; }
        QListWidget#settingsSearchResults::item { padding:9px 8px; margin:2px; border-radius:5px; }
        QListWidget#settingsSearchResults::item:selected { color:#194c7c; background:#dcecfb; }
        QFrame#settingsFooter QPushButton { background:#fff; border:1px solid #d2dfeb; border-radius:6px; min-width:62px; padding:6px 12px; }
        QFrame#settingsFooter QPushButton:hover { background:#e6f0fa; }
        QFrame#settingsFooter QPushButton[primary="true"] { background:#245f98; border-color:#245f98; color:#fff; }
        QFrame#settingsFooter QPushButton[primary="true"]:hover { background:#1d5387; }
    )"));
}

} // namespace quesail::ui
