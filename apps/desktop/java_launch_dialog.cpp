#include "java_launch_dialog.hpp"
#include "database_action_form.hpp"
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QStandardItemModel>
#include <QSignalBlocker>
#include <QSet>

JavaLaunchDialog::JavaLaunchDialog(QWidget* parent) : Dialog(parent) {
    setObjectName("javaLaunchDialog");
    setProperty("databaseAction", true);
    setWindowTitle("Java 启动配置");
    resize(820, 690);
    namespace form = quesail::ui::databaseActionForm;
    auto* outer = form::layout(*this, windowTitle(),
        "用于 Quesail 启动的 JDBC Java 辅助进程", "sliders-horizontal");
    auto* tabs = new QTabWidget;
    tabs->setObjectName("javaLaunchTabs");
    auto* memory = new QWidget;
    auto* content = new QVBoxLayout(memory);
    content->setContentsMargins(0, 10, 0, 0);
    content->setSpacing(12);
    auto* heap = form::panel(content);
    heap->addWidget(quesail::ui::connectionForm::iconHeading(
        "sliders-horizontal", "堆内存", "databaseActionSection"));
    auto* sizes = new QHBoxLayout;
    const auto field = [&](const QString& title, const char* name, int minimum) {
        auto* layout = new QFormLayout;
        layout->setSpacing(8);
        auto* input = new quesail::ui::NumberInput;
        input->setObjectName(name);
        input->setAccessibleName(title);
        input->setRange(minimum, 1048576);
        input->setSuffix(" MiB");
        input->setKeyboardTracking(false);
        layout->addRow(title, input);
        sizes->addLayout(layout, 1);
        return input;
    };
    initial_ = field("初始堆（-Xms）", "javaInitialHeap", 0);
    initial_->setSpecialValueText("自动");
    maximum_ = field("最大堆（-Xmx）", "javaMaximumHeap", 16);
    heap->addLayout(sizes);
    heap->addWidget(form::message("最大堆是每个 Java 辅助进程的上限，不是启动时一次性占用；多个进程分别计算。"));
    auto* parameters = form::panel(content, "databaseActionPanel", 1);
    parameters->addWidget(quesail::ui::connectionForm::iconHeading(
        "file-code", "额外 JVM 参数", "databaseActionSection"));
    parameters->addWidget(form::message("每行一个完整参数，含空格的值无需额外引号。堆大小请在上方设置；日志请输出到 stderr 或文件（如 -Xlog:gc:stderr）。"));
    options_ = new quesail::ui::MultiLineInput;
    options_->setObjectName("javaVmOptions");
    options_->setAccessibleName("额外 JVM 参数");
    options_->setPlaceholderText("-Duser.timezone=Asia/Shanghai\n-XX:+UseG1GC");
    options_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    parameters->addWidget(options_, 1);
    tabs->addTab(memory, "内存与参数");

    auto* environment = new QWidget;
    auto* environmentLayout = new QVBoxLayout(environment);
    environmentLayout->setContentsMargins(0, 10, 0, 0);
    environmentLayout->setSpacing(8);
    environmentLayout->addWidget(form::message(
        "默认继承 Quesail 的环境。同名变量覆盖继承值；勾选“不传入”可移除该变量。不会修改系统环境。"));
    environmentLayout->addWidget(form::message(
        "Java 路径由运行时来源决定。JAVA_TOOL_OPTIONS、JDK_JAVA_OPTIONS、_JAVA_OPTIONS 也会被 JVM 读取，可能覆盖内存设置。"));
    environment_ = new quesail::ui::ObjectGrid;
    environment_->setObjectName("javaEnvironment");
    environment_->setAccessibleName("Java 环境变量");
    variables_ = new QStandardItemModel(0, 3, this);
    variables_->setHorizontalHeaderLabels({"变量名", "值", "不传入"});
    environment_->setModel(variables_);
    environment_->setSelectionBehavior(QAbstractItemView::SelectRows);
    environment_->setSelectionMode(QAbstractItemView::SingleSelection);
    environment_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked |
                                  QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
    environment_->verticalHeader()->hide();
    environment_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    environment_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    environment_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
    environment_->setColumnWidth(0, 210);
    environment_->setColumnWidth(2, 80);
    environment_->setMinimumHeight(190);
    environmentLayout->addWidget(environment_, 1);
    auto* variableActions = new QHBoxLayout;
    auto* add = new quesail::ui::PushButton("添加变量");
    add->setObjectName("addJavaEnvironment");
    auto* remove = new quesail::ui::PushButton("删除所选");
    remove->setObjectName("removeJavaEnvironment");
    variableActions->addWidget(add);
    variableActions->addWidget(remove);
    variableActions->addStretch();
    environmentLayout->addLayout(variableActions);
    tabs->addTab(environment, "环境变量");
    outer->addWidget(tabs, 1);

    auto* effective = form::panel(outer);
    effective->addWidget(quesail::ui::connectionForm::iconHeading(
        "file-code", "通用 JVM 参数预览", "databaseActionSection"));
    preview_ = new quesail::ui::MultiLineInput;
    preview_->setObjectName("javaLaunchPreview");
    preview_->setAccessibleName("JVM 参数预览");
    preview_->setReadOnly(true);
    preview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview_->setFixedHeight(76);
    effective->addWidget(preview_);
    effective->addWidget(form::message("驱动所需的兼容参数会额外保留；JDBC 连接属性仍在连接的高级设置中配置。"));
    effective->addWidget(form::message("保存后，新建的 Java 辅助进程使用此配置；已有连接继续使用原配置，重新连接后生效。"));
    message_ = form::message({});
    message_->setObjectName("javaLaunchMessage");
    outer->addWidget(message_);
    auto* footer = new QHBoxLayout;
    auto* defaults = new quesail::ui::PushButton("恢复默认");
    defaults->setObjectName("resetJavaLaunch");
    auto* cancel = new quesail::ui::PushButton("取消");
    save_ = new quesail::ui::PushButton("保存配置");
    save_->setObjectName("saveJavaLaunchSettings");
    footer->addWidget(defaults);
    footer->addStretch();
    footer->addWidget(cancel);
    footer->addWidget(save_);
    outer->addLayout(footer);
    for (auto* button : {add, remove, defaults, cancel, save_}) button->setAutoDefault(false);
    connect(initial_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { updatePreview(); });
    connect(maximum_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { updatePreview(); });
    connect(options_, &QPlainTextEdit::textChanged, this, [this] { updatePreview(); });
    connect(variables_, &QStandardItemModel::itemChanged, this, [this] { updatePreview(); });
    connect(add, &QPushButton::clicked, this, [this] {
        if (variables_->rowCount() >= 128) return;
        addVariable();
        const auto index = variables_->index(variables_->rowCount() - 1, 0);
        environment_->setCurrentIndex(index);
        environment_->edit(index);
        updatePreview();
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        const auto index = environment_->currentIndex();
        if (index.isValid()) variables_->removeRow(index.row());
        updatePreview();
    });
    connect(defaults, &QPushButton::clicked, this, [this] { load({}); });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save_, &QPushButton::clicked, this, &JavaLaunchDialog::accept);
    load(quesail::javaLaunchSettings());
}

void JavaLaunchDialog::addVariable(const QString& name, const QString& value, bool remove) {
    auto* omitted = new QStandardItem;
    omitted->setCheckable(true);
    omitted->setCheckState(remove ? Qt::Checked : Qt::Unchecked);
    omitted->setEditable(false);
    variables_->appendRow({new QStandardItem(name), new QStandardItem(value), omitted});
}

quesail::JavaLaunchSettings JavaLaunchDialog::settings() const {
    quesail::JavaLaunchSettings out;
    out.initialHeapMiB = initial_->value();
    out.maximumHeapMiB = maximum_->value();
    for (auto option : options_->toPlainText().split('\n')) {
        option = option.trimmed();
        if (!option.isEmpty()) out.vmOptions << option;
    }
    for (int row = 0; row < variables_->rowCount(); ++row) {
        const auto name = variables_->index(row, 0).data().toString().trimmed();
        if (variables_->index(row, 2).data(Qt::CheckStateRole).toInt() == Qt::Checked)
            out.removedEnvironment << name;
        else
            out.environment.insert(name, variables_->index(row, 1).data().toString());
    }
    return out;
}

void JavaLaunchDialog::load(const quesail::JavaLaunchSettings& value) {
    const QSignalBlocker initial(initial_), maximum(maximum_), options(options_), variables(variables_);
    initial_->setValue(value.initialHeapMiB);
    maximum_->setValue(value.maximumHeapMiB);
    options_->setPlainText(value.vmOptions.join('\n'));
    variables_->removeRows(0, variables_->rowCount());
    for (auto it = value.environment.cbegin(); it != value.environment.cend(); ++it)
        addVariable(it.key(), it.value());
    for (const auto& name : value.removedEnvironment) addVariable(name, {}, true);
    updatePreview();
}

void JavaLaunchDialog::updatePreview() {
    const auto value = settings();
    auto error = quesail::javaLaunchSettingsError(value);
    QSet<QString> names;
    for (int row = 0; row < variables_->rowCount(); ++row) {
        auto name = variables_->index(row, 0).data().toString().trimmed();
#ifdef Q_OS_WIN
        name = name.toUpper();
#endif
        if (names.contains(name)) error = "环境变量名不能重复。";
        names.insert(name);
    }
    message_->setText(error);
    message_->setVisible(!error.isEmpty());
    save_->setEnabled(error.isEmpty());
    preview_->setPlainText(error.isEmpty() ? quesail::javaLaunchVmOptions(value).join('\n') : QString{});
}

void JavaLaunchDialog::accept() {
    initial_->interpretText();
    maximum_->interpretText();
    updatePreview();
    if (!save_->isEnabled()) return;
    if (!quesail::saveJavaLaunchSettings(settings())) {
        message_->setText("无法保存 Java 启动配置，请检查本地设置文件的写入权限。");
        message_->show();
        return;
    }
    Dialog::accept();
}
