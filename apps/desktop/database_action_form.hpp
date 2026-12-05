#pragma once

#include "connection_form.hpp"
#include "editor.hpp"

namespace navidog::ui::databaseActionForm {
inline QVBoxLayout* layout(Dialog& dialog, const QString& title, const QString& target = {},
                            const QString& icon = "database") {
    dialog.setStyleSheet(dialog.styleSheet() + R"(
        QDialog[databaseAction="true"] { background: #f1f6fa; }
        QLabel#databaseActionTitle { color: #172d46; font-size: 20px; font-weight: 650; }
        QLabel#databaseActionTarget { color: #355875; font-size: 14px; }
        QLabel#databaseActionSection { color: #172d46; font-size: 14px; font-weight: 600; }
        QLabel#databaseActionHint { color: #536a7e; }
        QLabel#databaseActionWarningText { color: #8d3331; }
        QFrame#connectionSection, QFrame#databaseActionPanel {
            background: #ffffff; border: 1px solid #d7e2eb; border-radius: 9px;
        }
        QFrame#databaseActionWarning { background: #fff3f1; border: 1px solid #eac8c5; border-radius: 9px; }
        QDialog[databaseAction="true"] QComboBox, QDialog[databaseAction="true"] QSpinBox,
        QLineEdit#confirmNamespaceDrop, QLineEdit[databaseActionInput="true"] {
            background: #fcfdff; border: 1px solid #bccfdf; border-radius: 6px; padding: 5px 10px; min-height: 22px;
        }
        QDialog[databaseAction="true"] QComboBox, QDialog[databaseAction="true"] QSpinBox { padding-right: 25px; }
        QDialog[databaseAction="true"] QComboBox::drop-down { border: 0; width: 22px; }
        QDialog[databaseAction="true"] QComboBox::down-arrow { image: none; width: 0; height: 0; }
        QDialog[databaseAction="true"] QComboBox:focus, QDialog[databaseAction="true"] QSpinBox:focus,
        QLineEdit#confirmNamespaceDrop:focus, QLineEdit[databaseActionInput="true"]:focus { border-color: #2277ad; }
        QDialog[databaseAction="true"] QComboBox:disabled, QDialog[databaseAction="true"] QSpinBox:disabled { background: #edf2f6; }
        QDialog[databaseAction="true"] QSpinBox::up-button, QDialog[databaseAction="true"] QSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: 0;
        }
        QDialog[databaseAction="true"] QSpinBox::up-button { subcontrol-position: top right; }
        QDialog[databaseAction="true"] QSpinBox::down-button { subcontrol-position: bottom right; }
        QDialog[databaseAction="true"] QSpinBox::up-arrow { image: url(:/connection/icons/chevron-up.png); width: 11px; height: 11px; }
        QDialog[databaseAction="true"] QSpinBox::down-arrow { image: url(:/connection/icons/chevron-down.png); width: 11px; height: 11px; }
        QDialog[databaseAction="true"] QToolButton {
            color: #355875; padding: 4px 7px; border: 1px solid transparent; border-radius: 5px;
        }
        QDialog[databaseAction="true"] QToolButton:hover { background: #edf5fc; border-color: #d7e2eb; }
        QDialog[databaseAction="true"] QToolButton:disabled { color: #7b8c9b; }
        QDialog[databaseAction="true"] QPushButton {
            padding: 6px 14px; min-height: 22px; border: 1px solid #c6d5e2; border-radius: 6px; background: #ffffff;
        }
        QDialog[databaseAction="true"] QPushButton:hover { background: #e6f0f8; }
        QDialog[databaseAction="true"] QPushButton:focus { border-color: #2277ad; }
        QPushButton#databasePropertiesSave { background: #f5faff; border-color: #a1bfd6; color: #204f75; }
        QPushButton#databasePropertiesSave:hover { background: #e6f1fa; }
        QPushButton#executeNamespaceCreate, QPushButton#executeSqlFiles, QPushButton#executeSequenceParameters, QPushButton#saveJavaLaunchSettings {
            background: #146397; border-color: #146397; color: white;
        }
        QPushButton#executeNamespaceCreate:hover, QPushButton#executeSqlFiles:hover, QPushButton#executeSequenceParameters:hover, QPushButton#saveJavaLaunchSettings:hover { background: #104f7a; }
        QPushButton#executeNamespaceDrop { background: #aa3834; border-color: #aa3834; color: white; }
        QPushButton#executeNamespaceDrop:hover { background: #912c29; }
        QDialog[databaseAction="true"] QPushButton:disabled, QPushButton#executeNamespaceDrop:disabled,
        QPushButton#databasePropertiesSave:disabled, QPushButton#executeNamespaceCreate:disabled, QPushButton#executeSequenceParameters:disabled, QPushButton#saveJavaLaunchSettings:disabled {
            background: #e7edf3; border-color: #d4dfe8; color: #60758a;
        }
    )");
    auto* outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(20, 17, 20, 16);
    outer->setSpacing(12);
    auto* header = new QVBoxLayout;
    header->setSpacing(3);
    header->addWidget(connectionForm::iconHeading(icon, title, "databaseActionTitle"));
    if (!target.isEmpty()) {
        auto* name = new QLabel(target);
        name->setObjectName("databaseActionTarget");
        name->setTextFormat(Qt::PlainText);
        name->setTextInteractionFlags(Qt::TextSelectableByMouse);
        name->setWordWrap(true);
        header->addWidget(name);
    }
    outer->addLayout(header);
    return outer;
}

inline QLabel* message(const QString& text, const char* role = "databaseActionHint") {
    auto* label = new QLabel(text);
    label->setObjectName(role);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

inline QVBoxLayout* panel(QVBoxLayout* outer, const char* role = "databaseActionPanel", int stretch = 0) {
    auto* frame = new QFrame;
    frame->setObjectName(role);
    auto* inside = new QVBoxLayout(frame);
    inside->setContentsMargins(13, 10, 13, 12);
    inside->setSpacing(6);
    outer->addWidget(frame, stretch);
    return inside;
}

inline SqlReadOnlyView* sqlPreview(QVBoxLayout* outer, DatabaseKind driver, const char* name) {
    auto* area = panel(outer, "databaseActionPanel", 1);
    const bool mongo = isMongoFamily(driver);
    const auto title = mongo ? "命令预览" : "SQL 预览";
    area->addWidget(connectionForm::iconHeading("file-code", title, "databaseActionSection"));
    auto* preview = new SqlReadOnlyView;
    preview->setObjectName(name);
    preview->setAccessibleName(title);
    preview->setDatabaseKind(driver);
    preview->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    preview->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    preview->setMinimumHeight(102);
    if (mongo) {
        preview->setFormattingEnabled(false);
        auto* row = new QHBoxLayout;
        compactToolbarRow(row);
        auto* copy = new Button("复制命令", "copyNamespaceCommand", QuickActionIcon::Copy);
        copy->setEnabled(false);
        QObject::connect(copy, &QToolButton::clicked, preview, &SqlReadOnlyView::copySql);
        QObject::connect(preview, &QPlainTextEdit::textChanged, copy,
            [preview, copy] { copy->setEnabled(!preview->document()->isEmpty()); });
        row->addWidget(copy);
        row->addStretch();
        area->addLayout(row);
        area->addWidget(preview, 1);
    } else {
        area->addWidget(preview->withActions(), 1);
    }
    return preview;
}
}
