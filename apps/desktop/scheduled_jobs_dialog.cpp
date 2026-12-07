#include "scheduled_jobs_dialog.hpp"
#include "editor.hpp"

#include <QFormLayout>
#include <QHeaderView>
#include "message_dialog.hpp"
#include <QStandardItemModel>
#include <QUuid>
#include <exception>
#include <limits>

using namespace quesail;
namespace ui = quesail::ui;
namespace {
using Action = ScheduledJobAction;
using Kind = DatabaseKind;

ui::TextInput *input(const char *objectName, const QString &placeholder = {}) {
    auto *field = new ui::TextInput;
    field->setObjectName(QString::fromLatin1(objectName));
    field->setPlaceholderText(placeholder);
    return field;
}

QString displayName(const ScheduledJob &job) {
    return job.name.isEmpty() ? "#" + job.key : job.name;
}
}

ScheduledJobsPane::ScheduledJobsPane(ConnectionProfile profile, QueryService &service,
                                     EventProfileProvider auth, QWidget *parent)
    : WorkspacePane(parent), profile_(std::move(profile)), service_(service), authenticate_(std::move(auth)) {
    profileId = profile_.id;
    database = profile_.database;
    setObjectName("scheduledJobsPane");
    auto *layout = new QVBoxLayout(this);
    auto *context = new QLabel(profile_.name + (database.isEmpty() ? QString{} : " · " + database));
    context->setTextFormat(Qt::PlainText);
    layout->addWidget(context);
    auto *tools = new QHBoxLayout;
    ui::compactToolbarRow(tools, 0, 0, 0);
    create_ = new ui::Button("新建任务", "newScheduledJob");
    edit_ = new ui::Button("查看 / 编辑", "editScheduledJob");
    toggle_ = new ui::Button("启用", "toggleScheduledJob");
    remove_ = new ui::Button("删除", "removeScheduledJob");
    reload_ = new ui::Button("刷新", "refreshScheduledJobs");
    for (auto *button : {create_, edit_, toggle_, remove_})
        tools->addWidget(button);
    toggle_->setVisible(supportsScheduledJobToggle(profile_.driver));
    tools->addStretch();
    tools->addWidget(reload_);
    layout->addLayout(tools);
    table_ = new ui::ObjectGrid;
    table_->setObjectName("scheduledJobsTable");
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    model_ = new QStandardItemModel(table_);
    QStringList columns{"任务", "所有者", "状态"};
    if (usesOracleScheduler(profile_.driver) || profile_.driver == Kind::Kingbase)
        columns << "运行状态" << "下次执行" << "计划";
    else if (supportsPgCron(profile_.driver))
        columns << "执行数据库" << "计划";
    else if (profile_.driver == Kind::Db2)
        columns << "计划";
    model_->setHorizontalHeaderLabels(columns);
    table_->setModel(model_);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->resizeSection(0, 190);
    table_->horizontalHeader()->resizeSection(1, 130);
    table_->verticalHeader()->hide();
    layout->addWidget(table_, 1);
    connect(reload_, &QToolButton::clicked, this, &ScheduledJobsPane::refresh);
    connect(create_, &QToolButton::clicked, this, [this] { if (editRequested) editRequested({}); });
    const auto read = [this] {
        if (edit_->isEnabled())
            submit({Action::Read, currentJob(), {}});
    };
    connect(edit_, &QToolButton::clicked, this, read);
    connect(table_, &QTableView::doubleClicked, this, read);
    connect(table_->selectionModel(), &QItemSelectionModel::currentChanged, this, &ScheduledJobsPane::updateButtons);
    connect(toggle_, &QToolButton::clicked, this, [this] {
        requestControl(currentJob().enabled ? Action::Disable : Action::Enable);
    });
    connect(remove_, &QToolButton::clicked, this, [this] { requestControl(Action::Remove); });
    feedback_ = new QLabel;
    feedback_->setObjectName("scheduledJobsFeedback");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    feedback_->setWordWrap(true);
    layout->addWidget(feedback_);
    connect(&service_, &QueryService::scheduledJobsCompleted, this,
        [this](const QString &id, const ScheduledJobResult &result) {
            if (busy_ && id == requestId_) completed(result);
        });
    updateButtons();
}

void ScheduledJobsPane::refresh() { submit({}); }

ScheduledJob ScheduledJobsPane::currentJob() const {
    return jobs_.value(table_->currentIndex().row());
}

void ScheduledJobsPane::setJobs(QVector<ScheduledJob> jobs, bool truncated) {
    model_->removeRows(0, model_->rowCount());
    jobs_ = std::move(jobs);
    for (const auto &job : jobs_) {
        const auto status = profile_.driver == Kind::Db2 ? job.state : job.enabled ? QString("启用") : QString("停用");
        QStringList fields{displayName(job), job.owner, status};
        if (usesOracleScheduler(profile_.driver) || profile_.driver == Kind::Kingbase)
            fields << job.state << job.nextRun << job.schedule;
        else if (supportsPgCron(profile_.driver))
            fields << job.database << job.schedule;
        else if (profile_.driver == Kind::Db2)
            fields << job.schedule;
        QList<QStandardItem *> row;
        for (const auto &text : fields)
            row << new QStandardItem(text);
        model_->appendRow(row);
    }
    if (!jobs_.isEmpty())
        table_->selectRow(0);
    feedback_->setText(truncated ? "仅显示前 500 项任务。" : jobs_.isEmpty() ? "当前没有可见的任务。" : QString{});
    updateButtons();
}

void ScheduledJobsPane::submit(ScheduledJobRequest request) {
    if (busy_)
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target) return;
    requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    pending_ = request.action;
    if (!service_.scheduledJobs(*target, request, requestId_)) {
        feedback_->setText("有数据库操作正在运行，请稍后重试。");
        return;
    }
    busy_ = true;
    feedback_->setText(pending_ == Action::List || pending_ == Action::Read ? "正在读取任务…" : "正在保存任务…");
    updateButtons();
}

void ScheduledJobsPane::completed(const ScheduledJobResult &result) {
    busy_ = false;
    updateButtons();
    if (!result.error.isEmpty() || result.cancelled) {
        feedback_->setText(result.cancelled ? "任务操作已停止。" : result.error);
        return;
    }
    if (pending_ == Action::List) {
        loaded_ = true;
        setJobs(result.jobs, result.truncated);
    } else if (pending_ == Action::Read) {
        if (editRequested && !result.jobs.isEmpty()) editRequested(result.jobs.front());
    } else {
        refresh();
    }
}

void ScheduledJobsPane::updateButtons() {
    const auto job = currentJob();
    const auto hasSelection = !job.key.isEmpty();
    const auto canWrite = !busy_ && !profile_.readOnly;
    reload_->setEnabled(!busy_);
    create_->setEnabled(canWrite && loaded_);
    edit_->setEnabled(!busy_ && hasSelection);
    toggle_->setText(job.enabled ? "停用" : "启用");
    toggle_->setEnabled(supportsScheduledJobToggle(profile_.driver) && canWrite && hasSelection);
    remove_->setEnabled(canWrite && hasSelection);
}

void ScheduledJobsPane::requestControl(Action action) {
    const auto job = currentJob();
    if (job.key.isEmpty() || busy_ || profile_.readOnly)
        return;
    const QString label = action == Action::Remove ? "删除" : action == Action::Enable ? "启用" : "停用";
    if (quesail::ui::MessageDialog::question(this, label + "任务", QString("确定%1任务「%2」？").arg(label, displayName(job)),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
        submit({action, job, {}});
    }
}

QJsonObject ScheduledJobsPane::sessionState() const {
    return {{"kind", "scheduledJobs"}, {"profileId", profileId}, {"database", database},
            {"schema", property("eventSchema").toString()}};
}

namespace {
QJsonObject jobFields(const ScheduledJob &j) {
    return {{"key", j.key}, {"name", j.name}, {"owner", j.owner}, {"database", j.database},
            {"body", j.body}, {"schedule", j.schedule}, {"start", j.startAt}, {"end", j.endAt}, {"comment", j.comment},
            {"enabled", j.enabled}, {"preserve", j.preserve}, {"editable", j.editable}, {"once", j.once},
            {"days", j.intervalDays}, {"stepId", j.stepId}, {"scheduleId", j.scheduleId},
            {"program", j.program}, {"programSchema", j.programSchema}, {"revision", j.revision},
            {"stepName", j.stepName}, {"scheduleName", j.scheduleName}, {"maxInvocations", j.maxInvocations}};
}

ScheduledJob readJob(const QJsonObject &o) {
    ScheduledJob j;
    j.key = o["key"].toString();
    j.name = o["name"].toString();
    j.owner = o["owner"].toString();
    j.database = o["database"].toString();
    j.body = o["body"].toString();
    j.schedule = o["schedule"].toString();
    j.startAt = o["start"].toString();
    j.endAt = o["end"].toString();
    j.comment = o["comment"].toString();
    j.enabled = o["enabled"].toBool();
    j.preserve = o["preserve"].toBool(true);
    j.editable = o["editable"].toBool(true);
    j.once = o["once"].toBool();
    j.intervalDays = o["days"].toInt(1);
    j.stepId = o["stepId"].toInt();
    j.scheduleId = o["scheduleId"].toInt();
    j.program = o["program"].toString();
    j.programSchema = o["programSchema"].toString();
    j.revision = o["revision"].toString();
    j.stepName = o["stepName"].toString();
    j.scheduleName = o["scheduleName"].toString();
    j.maxInvocations = o["maxInvocations"].toInt(-1);
    return j;
}
}

ScheduledJobEditor::ScheduledJobEditor(ConnectionProfile profile, ScheduledJob original,
                                       QueryService &service, EventProfileProvider auth, QWidget *parent)
    : EventEditorPane(parent), profile_(std::move(profile)), service_(service), authenticate_(std::move(auth)),
      original_(std::move(original)) {
    profileId = profile_.id;
    database = profile_.database;
    setObjectName("scheduledJobPane");
    auto *layout = new QVBoxLayout(this);
    auto *context = new QLabel(profile_.name + (database.isEmpty() ? QString{} : " · " + database));
    context->setTextFormat(Qt::PlainText);
    layout->addWidget(context);
    layout->addWidget(createEditor(), 1);
    feedback_ = new QLabel;
    feedback_->setObjectName("scheduledJobFeedback");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    layout->addWidget(feedback_);
    auto initial = original_;
    if (initial.key.isEmpty()) {
        initial.database = database;
        if (supportsPgCron(profile_.driver))
            initial.schedule = "0 2 * * *";
    }
    loadFields(initial);
    initialFields_ = jobFields(editRequest().draft);
    connect(&service_, &QueryService::scheduledJobsCompleted, this,
        [this](const QString &id, const ScheduledJobResult &result) {
            if (!saving_ || id != requestId_) return;
            saving_ = false;
            if (result.error.isEmpty() && !result.cancelled) {
                saved_ = true;
                if (saved) saved();
                return;
            }
            editor_->setEnabled(true);
            back_->setEnabled(true);
            updatePreview();
            feedback_->setText(result.cancelled ? "任务保存已停止。" : result.error);
        });
}

QWidget *ScheduledJobEditor::createEditor() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    editor_ = new QTabWidget;
    editor_->setObjectName("scheduledJobEditor");
    layout->addWidget(editor_, 1);
    const auto kind = profile_.driver;
    const auto oracle = usesOracleScheduler(kind);
    const auto db2 = kind == Kind::Db2;
    const auto kingbase = kind == Kind::Kingbase;
    const auto dameng = kind == Kind::Dameng;
    auto *definition = new QWidget;
    auto *definitionLayout = new QVBoxLayout(definition);
    auto *identity = new QFormLayout;
    name_ = input("scheduledJobName");
    database_ = input("scheduledJobDatabase");
    program_ = input("scheduledJobProgram");
    programSchema_ = input("scheduledJobProgramSchema");
    identity->addRow("任务名称", name_);
    if (!supportsPgCron(kind) && kind != Kind::SQLServer) {
        database_->setParent(definition);
        database_->hide();
    } else {
        identity->addRow("执行数据库", database_);
    }
    if (db2) identity->addRow("存储过程 Schema", programSchema_);
    if (db2 || kingbase) identity->addRow(db2 ? "存储过程名称" : "已有调度程序", program_);
    for (auto *field : {program_, programSchema_})
        if (!field->parent()) { field->setParent(definition); field->hide(); }
    definitionLayout->addLayout(identity);
    body_ = new SqlEditor;
    body_->setObjectName("scheduledJobBody");
    body_->setDiagnosticContext(kind, profile_.database, {}, false);
    body_->setSqlToolsEnabled(false, false);
    body_->setPlaceholderText(db2 ? "可选，例如 VALUES (1)" :
        oracle ? "例如 BEGIN refresh_summary; END;" : "输入到点时执行的 SQL");
    auto *bodyLabel = new QLabel(db2 ? "存储过程参数查询（可选，返回一行）" :
        oracle ? "PL/SQL 内容" : "SQL 内容");
    bodyLabel->setBuddy(body_);
    definitionLayout->addWidget(bodyLabel);
    definitionLayout->addWidget(body_, 1);
    if (kingbase && original_.key.isEmpty()) {
        bodyLabel->hide();
        body_->hide();
        definitionLayout->addStretch();
    }
    editor_->addTab(definition, "定义");

    auto *timing = new QWidget;
    auto *form = new QFormLayout(timing);
    schedule_ = input("scheduledJobSchedule", kingbase ? QString{} : supportsPgCron(kind) || db2
        ? "0 2 * * *" : "FREQ=DAILY;BYHOUR=2;BYMINUTE=0;BYSECOND=0");
    const QString timeFormat = oracle ? "YYYY-MM-DD HH:mm:ss +HH:mm" : "YYYY-MM-DD HH:mm:ss";
    start_ = input("scheduledJobStart", timeFormat);
    end_ = input("scheduledJobEnd", dameng ? "YYYY-MM-DD" : timeFormat);
    enabled_ = new ui::CheckBox("允许按计划运行");
    enabled_->setObjectName("scheduledJobEnabled");
    preserve_ = new ui::CheckBox("执行完成后保留");
    frequency_ = new ui::Select;
    frequency_->setObjectName("scheduledJobFrequency");
    frequency_->addItem("按天执行", false);
    frequency_->addItem("单次执行", true);
    days_ = new ui::NumberInput;
    days_->setObjectName("scheduledJobIntervalDays");
    days_->setRange(1, dameng ? 100 : 365);
    runs_ = new ui::NumberInput;
    runs_->setObjectName("scheduledJobMaxInvocations");
    runs_->setRange(-1, std::numeric_limits<int>::max());
    runs_->setSpecialValueText("不限");
    if (supportsPgCron(kind)) {
        form->addRow("Cron 表达式", schedule_);
    } else if (oracle) {
        form->addRow("重复规则（留空为单次）", schedule_);
        form->addRow("开始时间", start_);
        form->addRow("结束时间（可选）", end_);
        form->addRow("完成策略", preserve_);
    } else if (kingbase) {
        form->addRow("已有计划名称", schedule_);
    } else if (db2) {
        form->addRow("Cron 表达式（留空为单次）", schedule_);
        form->addRow("开始时间（服务器本地时间）", start_);
        form->addRow("结束时间（可选）", end_);
        form->addRow("Cron 最大执行次数（0 表示暂停）", runs_);
    } else {
        form->addRow("调度方式", frequency_);
        form->addRow("间隔天数", days_);
        form->addRow("开始时间（服务器本地时间）", start_);
        if (dameng) form->addRow("结束日期（仅按天执行时使用）", end_);
    }
    if (!db2) form->addRow("状态", enabled_);
    const QVector<QWidget *> timingFields{schedule_, start_, end_, preserve_, frequency_, days_, runs_, enabled_};
    for (auto *field : timingFields) {
        if (!field->parent()) {
            field->setParent(timing);
            field->hide();
        }
    }
    editor_->addTab(timing, "计划");

    auto *comments = new QWidget;
    auto *commentForm = new QFormLayout(comments);
    comment_ = input("scheduledJobComment", "可选注释");
    commentForm->addRow("注释", comment_);
    editor_->addTab(comments, "注释");
    editor_->setTabVisible(editor_->indexOf(comments), !supportsPgCron(kind));

    auto *sql = new QWidget;
    auto *sqlLayout = new QVBoxLayout(sql);
    auto *previewToolbar = new QHBoxLayout;
    previewToolbar->addStretch();
    copy_ = new ui::Button("复制 SQL", "copyScheduledJobSql");
    previewToolbar->addWidget(copy_);
    sqlLayout->addLayout(previewToolbar);
    preview_ = new SqlReadOnlyView;
    preview_->setObjectName("scheduledJobSqlPreview");
    preview_->setDatabaseKind(kind);
    preview_->setFormattingEnabled(false);
    preview_->setPlaceholderText("填写任务定义和计划后预览 SQL。");
    sqlLayout->addWidget(preview_, 1);
    editor_->addTab(sql, "SQL 预览");

    auto *actions = new QHBoxLayout;
    actions->addStretch();
    back_ = new ui::PushButton("取消");
    save_ = new ui::PushButton("保存");
    save_->setObjectName("saveScheduledJob");
    save_->setProperty("primary", true);
    actions->addWidget(back_);
    actions->addWidget(save_);
    layout->addLayout(actions);
    connect(back_, &QPushButton::clicked, this, [this] { if (closeRequested) closeRequested(); });
    connect(save_, &QPushButton::clicked, this, &ScheduledJobEditor::save);
    connect(copy_, &QToolButton::clicked, preview_, &SqlReadOnlyView::copySql);
    for (auto *field : {name_, database_, schedule_, start_, end_, comment_, program_, programSchema_})
        connect(field, &QLineEdit::textChanged, this, &ScheduledJobEditor::updatePreview);
    for (auto *field : {enabled_, preserve_})
        connect(field, &QCheckBox::toggled, this, &ScheduledJobEditor::updatePreview);
    connect(body_, &QPlainTextEdit::textChanged, this, &ScheduledJobEditor::updatePreview);
    connect(frequency_, qOverload<int>(&QComboBox::currentIndexChanged), this, &ScheduledJobEditor::updatePreview);
    connect(days_, qOverload<int>(&QSpinBox::valueChanged), this, &ScheduledJobEditor::updatePreview);
    connect(runs_, qOverload<int>(&QSpinBox::valueChanged), this, &ScheduledJobEditor::updatePreview);
    return page;
}

void ScheduledJobEditor::loadFields(const ScheduledJob &job) {
    const bool existing = !original_.key.isEmpty();
    const bool writable = !profile_.readOnly && original_.editable;
    const auto kind = profile_.driver;
    feedback_->clear();
    editor_->setCurrentIndex(0);
    name_->setText(job.name);
    name_->setReadOnly(!writable || (existing && profile_.driver != Kind::SQLServer));
    database_->setText(job.database);
    schedule_->setText(job.schedule);
    start_->setText(job.startAt);
    end_->setText(job.endAt);
    comment_->setText(job.comment);
    program_->setText(job.program);
    programSchema_->setText(job.programSchema);
    enabled_->setChecked(job.enabled);
    preserve_->setChecked(job.preserve);
    frequency_->setCurrentIndex(frequency_->findData(job.once));
    days_->setValue(job.intervalDays);
    runs_->setValue(job.maxInvocations);
    body_->setPlainText(job.body);
    body_->setReadOnly(!writable || (kind == Kind::Db2 && existing) || kind == Kind::Kingbase);
    for (auto *field : {database_, schedule_, start_, end_, comment_})
        field->setReadOnly(!writable);
    for (auto *field : {program_, programSchema_})
        field->setReadOnly(!writable || existing);
    if (kind == Kind::Dameng && existing) comment_->setReadOnly(true);
    const QVector<QWidget *> choices{enabled_, preserve_, frequency_, runs_};
    for (auto *field : choices)
        field->setEnabled(writable);
    if ((usesOracleScheduler(kind) || kind == Kind::Dameng) && existing) {
        enabled_->setEnabled(false);
        enabled_->setToolTip("在任务列表中启用或停用现有任务。");
    } else {
        enabled_->setToolTip({});
    }
    updatePreview();
    name_->setFocus();
}

ScheduledJobRequest ScheduledJobEditor::editRequest() const {
    auto draft = original_;
    draft.name = name_->text().trimmed();
    draft.database = database_->text().trimmed();
    draft.body = body_->textSnapshot();
    draft.schedule = schedule_->text().trimmed();
    draft.startAt = start_->text().trimmed();
    draft.endAt = end_->text().trimmed();
    draft.comment = comment_->text();
    draft.program = program_->text().trimmed();
    draft.programSchema = programSchema_->text().trimmed();
    draft.maxInvocations = runs_->value();
    draft.enabled = enabled_->isChecked();
    draft.preserve = preserve_->isChecked();
    draft.once = frequency_->currentData().toBool();
    draft.intervalDays = days_->value();
    return {Action::Save, original_, std::move(draft)};
}

void ScheduledJobEditor::updatePreview() {
    if (!feedback_ || saving_)
        return;
    QString preview, error;
    const bool writable = !profile_.readOnly && original_.editable;
    days_->setEnabled(writable && !frequency_->currentData().toBool());
    if (profile_.driver == Kind::Dameng)
        end_->setEnabled(writable && !frequency_->currentData().toBool());
    if (profile_.driver == Kind::Db2)
        runs_->setEnabled(writable && !schedule_->text().trimmed().isEmpty());
    if (writable) {
        try {
            preview = scheduledJobSql(profile_.driver, editRequest());
        } catch (const std::exception &exception) {
            error = QString::fromUtf8(exception.what());
        }
    } else {
        error = profile_.readOnly ? "当前连接为只读。" : profile_.driver == Kind::Kingbase
            ? "现有 KingbaseES 任务可在列表中启用、停用或删除。"
            : "这个任务使用了表单未覆盖的步骤或调度类型。";
    }
    preview_->setSourceSql(preview);
    copy_->setEnabled(!preview.isEmpty());
    save_->setEnabled(writable && !preview.isEmpty());
    feedback_->setText(error);
}


void ScheduledJobEditor::save() {
    if (!save_->isEnabled() || saving_) return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target) return;
    requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!service_.scheduledJobs(*target, editRequest(), requestId_)) {
        feedback_->setText("有数据库操作正在运行，请稍后重试。");
        return;
    }
    saving_ = true;
    editor_->setEnabled(false);
    back_->setEnabled(false);
    save_->setEnabled(false);
    feedback_->setText("正在保存任务…");
}

QJsonObject ScheduledJobEditor::sessionState() const {
    return {{"kind", "scheduledJobEditor"}, {"profileId", profileId}, {"database", database},
            {"schema", property("eventSchema").toString()}, {"original", jobFields(original_)},
            {"eventDraft", jobFields(editRequest().draft)}, {"selectedPage", editor_->currentIndex()}};
}

ScheduledJob ScheduledJobEditor::restoredJob(const QJsonObject &state) {
    return readJob(state["original"].toObject());
}

void ScheduledJobEditor::restoreDraft(const QJsonObject &state) {
    loadFields(readJob(state["eventDraft"].toObject()));
    editor_->setCurrentIndex(qBound(0, state["selectedPage"].toInt(), editor_->count()-1));
}

bool ScheduledJobEditor::hasDraftChanges() const {
    return !saved_ && jobFields(editRequest().draft) != initialFields_;
}
