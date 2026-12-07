#include "mysql_event_dialog.hpp"
#include "editor.hpp"
#include "quesail/query_service.hpp"

#include <QDateTimeEdit>
#include <QFormLayout>
#include <QGridLayout>
#include <QStackedWidget>
#include <QUuid>
#include <exception>

using namespace quesail;
namespace ui = quesail::ui;

namespace {

ui::TextInput *textInput(const char *name, const QString &value = {}, const QString &placeholder = {}) {
    auto *field = new ui::TextInput;
    field->setObjectName(QString::fromLatin1(name));
    field->setText(value);
    field->setPlaceholderText(placeholder);
    return field;
}

ui::Select *selection(const char *name) {
    auto *field = new ui::Select;
    field->setObjectName(QString::fromLatin1(name));
    return field;
}

QVBoxLayout *pageLayout(QWidget *page) {
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(16, 16, 16, 12);
    layout->setSpacing(12);
    return layout;
}

QWidget *eventTimeField(ui::TextInput *input, const QString &label) {
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(input, 1);
    row->setFocusProxy(input);
    input->setAccessibleName(label);
    auto *choose = new ui::Button("选择", input->objectName() + "Picker");
    choose->setAccessibleName("选择" + label);
    layout->addWidget(choose);
    QObject::connect(choose, &QToolButton::clicked, input, [input, label] {
        ui::Dialog picker(input->window());
        picker.setWindowTitle("选择" + label);
        auto *layout = new QFormLayout(&picker);
        auto date = QDate::fromString(input->text().left(10), Qt::ISODate);
        auto time = QTime::fromString(input->text().mid(11), "HH:mm:ss");
        auto *dateEdit = new QDateEdit(date.isValid() ? date : QDate::currentDate());
        dateEdit->setCalendarPopup(true);
        dateEdit->setDisplayFormat("yyyy-MM-dd");
        auto *timeEdit = new QTimeEdit(time.isValid() ? time : QTime::currentTime());
        timeEdit->setDisplayFormat("HH:mm:ss");
        layout->addRow("日期", dateEdit);
        layout->addRow("时间", timeEdit);
        auto *buttons = new ui::FormButtons;
        buttons->button(QDialogButtonBox::Save)->setText("应用");
        layout->addRow(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &picker, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &picker, &QDialog::reject);
        if (picker.exec() == QDialog::Accepted)
            input->setText(dateEdit->date().toString(Qt::ISODate) + ' ' + timeEdit->time().toString("HH:mm:ss"));
    });
    return row;
}

} // namespace

MysqlEventPane::MysqlEventPane(ConnectionProfile profile, MysqlEventDefinition original,
                                   QueryService &service, EventProfileProvider auth, QWidget *parent)
    : EventEditorPane(parent), profile_(std::move(profile)), original_(std::move(original)), service_(service),
      authenticate_(std::move(auth)),
      requestId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    const auto &initial = original_.draft;
    profileId = profile_.id;
    database = original_.database;
    setObjectName("mysqlEventPane");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);
    auto *target = new QLabel(this);
    target->setTextFormat(Qt::PlainText);
    target->setText(original_.schema.isEmpty() ? QString("数据库  %1").arg(original_.database)
                                               : QString("数据库  %1 / %2").arg(original_.database, original_.schema));
    layout->addWidget(target);
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName("mysqlEventTabs");
    layout->addWidget(tabs_, 1);

    auto *definition = new QWidget;
    auto *definitionLayout = pageLayout(definition);
    auto *identity = new QFormLayout;
    name_ = textInput("mysqlEventName", initial.name);
    identity->addRow("事件名称", name_);
    definitionLayout->addLayout(identity);
    body_ = new SqlEditor;
    body_->setObjectName("mysqlEventBody");
    body_->setDiagnosticContext(profile_.driver, profile_.database, original_.schema, false);
    body_->setSqlToolsEnabled(false, false);
    body_->setPlainText(initial.body);
    body_->setPlaceholderText("例如 CALL refresh_daily_summary();");
    auto *bodyLabel = new QLabel("事件内容");
    bodyLabel->setBuddy(body_);
    definitionLayout->addWidget(bodyLabel);
    definitionLayout->addWidget(body_, 1);
    tabs_->addTab(definition, "定义");

    auto *schedulePage = new QWidget;
    auto *scheduleLayout = pageLayout(schedulePage);
    auto *scheduleOptions = new QFormLayout;
    schedule_ = selection("mysqlEventSchedule");
    schedule_->addItem("定期执行（EVERY）", int(MysqlEventSchedule::Recurring));
    schedule_->addItem("执行一次（AT）", int(MysqlEventSchedule::Once));
    schedule_->setCurrentIndex(schedule_->findData(int(initial.schedule)));
    scheduleOptions->addRow("调度方式", schedule_);
    scheduleLayout->addLayout(scheduleOptions);
    scheduleFields_ = new QStackedWidget;
    auto *recurring = new QWidget;
    auto *fields = new QGridLayout(recurring);
    fields->setContentsMargins(0, 0, 0, 0);
    fields->setColumnStretch(0, 1);
    fields->setColumnStretch(1, 1);
    fields->setHorizontalSpacing(18);
    const auto addField = [fields](const QString &label, QWidget *field, int row, int column) {
        auto *name = new QLabel(label);
        name->setBuddy(field);
        fields->addWidget(name, row, column);
        fields->addWidget(field, row + 1, column);
    };
    interval_ = textInput("mysqlEventInterval", initial.interval);
    unit_ = selection("mysqlEventUnit");
    unit_->addItems(mysqlEventUnits(profile_.driver));
    if (!initial.unit.isEmpty() && unit_->findText(initial.unit) < 0)
        unit_->addItem(initial.unit);
    unit_->setCurrentText(initial.unit);
    addField("间隔值", interval_, 0, 0);
    addField("间隔单位", unit_, 0, 1);
    const QString dateFormat = "YYYY-MM-DD HH:mm:ss";
    starts_ = textInput("mysqlEventStarts", initial.starts, dateFormat);
    ends_ = textInput("mysqlEventEnds", initial.ends, dateFormat);
    addField("开始时间（可选）", eventTimeField(starts_, "开始时间"), 2, 0);
    addField("结束时间（可选）", eventTimeField(ends_, "结束时间"), 2, 1);
    scheduleFields_->addWidget(recurring);

    auto *once = new QWidget;
    auto *onceLayout = new QFormLayout(once);
    onceLayout->setContentsMargins(0, 0, 0, 0);
    executeAt_ = textInput("mysqlEventExecuteAt", initial.executeAt, dateFormat);
    onceLayout->addRow("执行时间", eventTimeField(executeAt_, "执行时间"));
    scheduleFields_->addWidget(once);
    scheduleFields_->setCurrentIndex(schedule_->currentIndex());
    scheduleLayout->addWidget(scheduleFields_);

    auto *policy = new QFormLayout;
    completion_ = selection("mysqlEventCompletion");
    completion_->addItem("执行完后保留", true);
    completion_->addItem("执行完后删除", false);
    completion_->setCurrentIndex(completion_->findData(initial.preserve));
    policy->addRow("完成策略", completion_);
    status_ = selection("mysqlEventStatus");
    status_->addItem("启用", int(MysqlEventStatus::Enabled));
    status_->addItem("停用", int(MysqlEventStatus::Disabled));
    if ((profile_.driver != DatabaseKind::OceanBase && profile_.driver != DatabaseKind::Dolt &&
         profile_.driver != DatabaseKind::GBase8a && !usesGaussEvents(profile_.driver)) ||
        initial.status == MysqlEventStatus::ReplicaDisabled)
        status_->addItem("在副本上停用", int(MysqlEventStatus::ReplicaDisabled));
    status_->setCurrentIndex(status_->findData(int(initial.status)));
    policy->addRow("状态", status_);
    auto *zone = new QLabel;
    zone->setTextFormat(Qt::PlainText);
    zone->setText(original_.timeZone);
    policy->addRow("时区", zone);
    scheduleLayout->addLayout(policy);
    scheduleLayout->addStretch();
    tabs_->addTab(schedulePage, "计划");

    auto *commentPage = new QWidget;
    auto *commentLayout = pageLayout(commentPage);
    auto *commentForm = new QFormLayout;
    comment_ = textInput("mysqlEventComment", initial.comment, "可选，最多 64 个字符");
    commentForm->addRow("事件注释", comment_);
    commentLayout->addLayout(commentForm);
    commentLayout->addStretch();
    tabs_->addTab(commentPage, "注释");

    auto *previewPage = new QWidget;
    auto *previewLayout = pageLayout(previewPage);
    auto *previewTools = new QHBoxLayout;
    copy_ = new ui::Button("复制 SQL", "copyMysqlEventSql");
    previewTools->addStretch();
    previewTools->addWidget(copy_);
    previewLayout->addLayout(previewTools);
    preview_ = new SqlReadOnlyView;
    preview_->setObjectName("mysqlEventSqlPreview");
    preview_->setDatabaseKind(profile_.driver);
    preview_->setFormattingEnabled(false);
    preview_->setPlaceholderText("填写事件定义和计划后预览 SQL。");
    previewLayout->addWidget(preview_, 1);
    tabs_->addTab(previewPage, "SQL 预览");
    connect(copy_, &QToolButton::clicked, preview_, &SqlReadOnlyView::copySql);

    feedback_ = new QLabel(this);
    feedback_->setObjectName("mysqlEventFeedback");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setStyleSheet("QLabel { color: #a4313f; }");
    feedback_->setWordWrap(true);
    feedback_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(feedback_);
    buttons_ = new ui::FormButtons(this);
    buttons_->button(QDialogButtonBox::Save)->setObjectName("saveMysqlEvent");
    layout->addWidget(buttons_);
    connect(buttons_, &QDialogButtonBox::accepted, this, &MysqlEventPane::save);
    connect(buttons_, &QDialogButtonBox::rejected, this, [this] { if (closeRequested) closeRequested(); });
    connect(schedule_, qOverload<int>(&QComboBox::currentIndexChanged), scheduleFields_, &QStackedWidget::setCurrentIndex);
    for (auto *field : {name_, comment_, interval_, starts_, ends_, executeAt_})
        connect(field, &QLineEdit::textChanged, this, &MysqlEventPane::updatePreview);
    for (auto *field : {schedule_, unit_, completion_, status_})
        connect(field, qOverload<int>(&QComboBox::currentIndexChanged), this, &MysqlEventPane::updatePreview);
    connect(body_, &QPlainTextEdit::textChanged, this, &MysqlEventPane::updatePreview);
    if (profile_.readOnly) {
        schedulePage->setEnabled(false);
        for (auto *field : {name_, comment_})
            field->setReadOnly(true);
        body_->setReadOnly(true);
    }
    connect(&service_, &QueryService::mysqlEventCompleted, this, [this](const QString &id, const MysqlEventResult &result) {
        if (id != requestId_ || !saving_)
            return;
        saving_ = false;
        if (result.error.isEmpty() && !result.cancelled) {
            saved_ = true;
            if (saved) saved();
            return;
        }
        tabs_->setEnabled(true);
        buttons_->button(QDialogButtonBox::Cancel)->setEnabled(true);
        updatePreview();
        feedback_->setText(result.cancelled ? "事件保存已停止。" : result.error);
    });
    updatePreview();
    name_->setFocus();
}

MysqlEventDraft MysqlEventPane::draft() const {
    MysqlEventDraft edited;
    edited.name = name_->text();
    edited.body = body_->textSnapshot();
    edited.comment = comment_->text();
    edited.schedule = static_cast<MysqlEventSchedule>(schedule_->currentData().toInt());
    edited.interval = interval_->text().trimmed();
    edited.unit = unit_->currentText();
    edited.executeAt = executeAt_->text().trimmed();
    edited.starts = starts_->text().trimmed();
    edited.ends = ends_->text().trimmed();
    edited.preserve = completion_->currentData().toBool();
    edited.status = static_cast<MysqlEventStatus>(status_->currentData().toInt());
    return edited;
}

void MysqlEventPane::updatePreview() {
    if (saving_)
        return;
    QString sql, error;
    try {
        sql = mysqlEventSql(profile_.driver, original_, draft());
        if (sql.isEmpty() && profile_.readOnly && !original_.draft.name.isEmpty()) {
            auto empty = original_;
            empty.draft = {};
            sql = mysqlEventSql(profile_.driver, empty, draft());
        }
    } catch (const std::exception &exception) {
        error = QString::fromUtf8(exception.what());
    }
    preview_->setSourceSql(sql);
    preview_->setPlaceholderText(!original_.draft.name.isEmpty() && error.isEmpty()
        ? "修改事件后预览 ALTER EVENT。" : "填写事件定义和计划后预览 SQL。");
    copy_->setEnabled(!sql.isEmpty());
    buttons_->button(QDialogButtonBox::Save)->setEnabled(!profile_.readOnly && !sql.isEmpty());
    feedback_->setText(error);
}

void MysqlEventPane::save() {
    if (saving_ || !buttons_->button(QDialogButtonBox::Save)->isEnabled())
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target)
        return;
    if (!service_.saveMysqlEvent(*target, original_, draft(), requestId_)) {
        feedback_->setText("此时有数据库操作正在运行，请稍后重试。");
        return;
    }
    saving_ = true;
    tabs_->setEnabled(false);
    buttons_->button(QDialogButtonBox::Save)->setEnabled(false);
    buttons_->button(QDialogButtonBox::Cancel)->setEnabled(false);
    feedback_->setText("正在保存事件…");
}

namespace {
QJsonObject eventDraftJson(const MysqlEventDraft &d) {
    return {{"name", d.name}, {"body", d.body}, {"comment", d.comment}, {"interval", d.interval},
            {"unit", d.unit}, {"executeAt", d.executeAt}, {"starts", d.starts}, {"ends", d.ends},
            {"once", d.schedule == MysqlEventSchedule::Once}, {"preserve", d.preserve}, {"status", int(d.status)}};
}

MysqlEventDraft readEventDraft(const QJsonObject &o) {
    MysqlEventDraft d;
    d.name = o["name"].toString();
    d.body = o["body"].toString();
    d.comment = o["comment"].toString();
    d.interval = o["interval"].toString("1");
    d.unit = o["unit"].toString("DAY");
    d.executeAt = o["executeAt"].toString();
    d.starts = o["starts"].toString();
    d.ends = o["ends"].toString();
    d.schedule = o["once"].toBool() ? MysqlEventSchedule::Once : MysqlEventSchedule::Recurring;
    d.preserve = o["preserve"].toBool(true);
    const auto status = o["status"].toInt(int(MysqlEventStatus::Disabled));
    if (status >= int(MysqlEventStatus::Enabled) && status <= int(MysqlEventStatus::ReplicaDisabled))
        d.status = static_cast<MysqlEventStatus>(status);
    return d;
}
}

QJsonObject MysqlEventPane::sessionState() const {
    return {{"kind", "mysqlEventEditor"}, {"profileId", profileId}, {"database", database}, {"schema", original_.schema},
            {"original", eventDraftJson(original_.draft)}, {"eventDraft", eventDraftJson(draft())},
            {"timeZone", original_.timeZone}, {"sqlMode", original_.sqlMode}, {"definer", original_.definer},
            {"replicaKeyword", original_.replicaKeyword}, {"selectedPage", tabs_->currentIndex()}};
}

MysqlEventDefinition MysqlEventPane::restoredDefinition(const QJsonObject &state) {
    MysqlEventDefinition definition;
    definition.database = state["database"].toString();
    definition.schema = state["schema"].toString();
    definition.draft = readEventDraft(state["original"].toObject());
    definition.timeZone = state["timeZone"].toString();
    definition.sqlMode = state["sqlMode"].toString();
    definition.definer = state["definer"].toString();
    definition.replicaKeyword = state["replicaKeyword"].toBool();
    return definition;
}

void MysqlEventPane::restoreDraft(const QJsonObject &state) {
    const auto d = readEventDraft(state["eventDraft"].toObject());
    name_->setText(d.name);
    body_->setPlainText(d.body);
    comment_->setText(d.comment);
    schedule_->setCurrentIndex(schedule_->findData(int(d.schedule)));
    unit_->setCurrentText(d.unit);
    interval_->setText(d.interval);
    executeAt_->setText(d.executeAt);
    starts_->setText(d.starts);
    ends_->setText(d.ends);
    completion_->setCurrentIndex(completion_->findData(d.preserve));
    status_->setCurrentIndex(status_->findData(int(d.status)));
    tabs_->setCurrentIndex(qBound(0, state["selectedPage"].toInt(), tabs_->count() - 1));
    updatePreview();
}

bool MysqlEventPane::hasDraftChanges() const {
    return !saved_ && eventDraftJson(draft()) != eventDraftJson(original_.draft);
}
