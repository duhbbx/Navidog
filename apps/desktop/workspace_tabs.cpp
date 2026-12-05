#include "workspace_tabs.hpp"
#include "components.hpp"

#include <QCursor>
#include <QHeaderView>
#include <QKeyEvent>
#include <QScreen>
#include <QSet>
#include <QShortcut>
#include <algorithm>
#include <optional>

namespace navidog::ui {
namespace {
constexpr auto pinnedProperty = "workspaceTabPinned";
constexpr auto titleProperty = "workspacePinnedTitle";
constexpr auto recentProperty = "workspaceTabRecency";
constexpr auto unsavedSuffix = " *";

class WorkspaceTabStyle final : public QProxyStyle {
    static constexpr int closeTrailingPadding = 1;
    static QStyle* freshBase() {
        auto* base=QStyleFactory::create(QApplication::style()->objectName());
        return base?base:QStyleFactory::create("Fusion");
    }
public:
    WorkspaceTabStyle():QProxyStyle(freshBase()){}
    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
                    const QWidget* widget = nullptr) const override {
        const int size = QProxyStyle::pixelMetric(metric, option, widget);
        return metric == PM_TabCloseIndicatorWidth ? size + closeTrailingPadding : size;
    }
    int styleHint(StyleHint hint,const QStyleOption* option=nullptr,const QWidget* widget=nullptr,QStyleHintReturn* result=nullptr) const override {
        if(hint==QStyle::SH_TabBar_CloseButtonPosition)return QTabBar::RightSide;
        return QProxyStyle::styleHint(hint,option,widget,result);
    }
    void drawPrimitive(PrimitiveElement element,const QStyleOption* option,QPainter* painter,const QWidget* widget=nullptr) const override {
        if(element!=QStyle::PE_IndicatorTabClose || !option || !painter) {
            QProxyStyle::drawPrimitive(element,option,painter,widget);return;
        }
        // The macOS style hides the selected-tab glyph against our light theme.
        // Keep Qt's native button and hit testing, with a visible themed glyph.
        painter->save();painter->setRenderHint(QPainter::Antialiasing);
        // Reserve room after the glyph and hover background inside Qt's close button.
        auto iconArea = QRectF(option->rect);
        if (option->direction == Qt::RightToLeft)
            iconArea.adjust(closeTrailingPadding, 0, 0, 0);
        else
            iconArea.adjust(0, 0, -closeTrailingPadding, 0);
        const auto center = iconArea.center();
        if(option->state & QStyle::State_MouseOver) {
            painter->setPen(Qt::NoPen);painter->setBrush(QColor("#dce6ef"));
            painter->drawRoundedRect(QRectF(center.x()-8,center.y()-8,16,16),3,3);
        }
        painter->setPen(QPen(QColor(option->state & QStyle::State_Enabled?"#526579":"#9ca9b6"),1.4,Qt::SolidLine,Qt::RoundCap));
        painter->drawLine(center+QPointF(-3.5,-3.5),center+QPointF(3.5,3.5));
        painter->drawLine(center+QPointF(-3.5,3.5),center+QPointF(3.5,-3.5));painter->restore();
    }
};
class WorkspaceTabBar final : public QTabBar {
public:
    explicit WorkspaceTabBar(QWidget* parent) : QTabBar(parent), dropMarker_(new QFrame(this)) {
        auto* closeStyle = new WorkspaceTabStyle;
        closeStyle->setParent(this);
        setStyle(closeStyle);
        setObjectName("workspaceTabBar");
        setExpanding(false);
        setMovable(true);
        setMouseTracking(true);
        setElideMode(Qt::ElideMiddle);
        setUsesScrollButtons(true);
        dropMarker_->setAttribute(Qt::WA_TransparentForMouseEvents);
        dropMarker_->setStyleSheet("QFrame { background:#3674b8; border:0; }");
        dropMarker_->hide();
    }

    int preferredWidth(int index) const { return tabSizeHint(index).width(); }

    void updateCloseButtons(int hoverIndex) {
        for (int i = 0; i < count(); ++i)
            if (auto* button = tabButton(i, QTabBar::RightSide))
                button->setVisible(isTabVisible(i) &&
                                   (!hoverClose || i == currentIndex() || i == hoverIndex));
    }

    bool hoverClose = true;

protected:
    QSize tabSizeHint(int index) const override {
        auto size = QTabBar::tabSizeHint(index);
        if (tabData(index).toBool())
            size.setWidth(qMin(size.width(), qMax(28, iconSize().width() + 14)));
        else if (property("compactWorkspaceTabs").toBool())
            size.setWidth(qMin(size.width(), 224));
        return size;
    }

    QSize minimumTabSizeHint(int index) const override {
        return QTabBar::minimumTabSizeHint(index).boundedTo(tabSizeHint(index));
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && tabAt(event->pos()) >= 0)
            dragOrigin_ = event->pos();
        QTabBar::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        QTabBar::mouseMoveEvent(event);
        const int index = tabAt(event->pos());
        updateCloseButtons(index);
        const bool dragging = event->buttons().testFlag(Qt::LeftButton) && dragOrigin_ &&
                              (event->pos() - *dragOrigin_).manhattanLength() >= QApplication::startDragDistance();
        if (dragging && index >= 0) {
            const auto destination = tabRect(index);
            const int edge = event->pos().x() < destination.center().x() ? destination.left() : destination.right();
            dropMarker_->setGeometry(qBound(0, edge, width() - 2), 2, 2, qMax(1, height() - 4));
            dropMarker_->show();
            dropMarker_->raise();
        } else {
            dropMarker_->hide();
        }
    }

    void leaveEvent(QEvent* event) override {
        QTabBar::leaveEvent(event);
        updateCloseButtons(-1);
        dropMarker_->hide();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        dragOrigin_.reset();
        dropMarker_->hide();
        const int index = tabAt(event->pos());
        if (event->button() == Qt::MiddleButton && index >= 0) {
            if (!tabData(index).toBool())
                emit tabCloseRequested(index);
            event->accept();
            return;
        }
        QTabBar::mouseReleaseEvent(event);
    }

private:
    QFrame* dropMarker_;
    std::optional<QPoint> dragOrigin_;
};

bool matchesTab(const QString& title, const QString& context, const QString& needle) {
    if (needle.isEmpty() || title.contains(needle, Qt::CaseInsensitive) ||
        context.contains(needle, Qt::CaseInsensitive))
        return true;
    qsizetype from = 0;
    for (QChar character : needle.toCaseFolded()) {
        const auto next = title.indexOf(character, from, Qt::CaseInsensitive);
        if (next < 0)
            return false;
        from = next + 1;
    }
    return true;
}
} // namespace

WorkspaceTabs::WorkspaceTabs(QWidget* parent) : QTabWidget(parent) {
    auto* bar = new WorkspaceTabBar(this);
    setTabBar(bar);
    setIconSize({15, 15});
    setTabsClosable(true);
    bar->setExpanding(false);
    leftTools_ = new QWidget(this);
    rightTools_ = new QWidget(this);
    for (auto* tools : {leftTools_, rightTools_}) {
        auto* layout = new QHBoxLayout(tools);
        layout->setContentsMargins(2, 0, 2, 0);
        layout->setSpacing(1);
    }
    setCornerWidget(leftTools_, Qt::TopLeftCorner);
    setCornerWidget(rightTools_, Qt::TopRightCorner);
    newQuery_ = new Button("新建查询", "workspaceNewTab", QuickActionIcon::NewQuery);
    newQuery_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    newQuery_->setAccessibleName("新建查询");
    newQuery_->setToolTip("新建查询");
    overflow_ = new Button({}, "workspaceTabPicker", QuickActionIcon::Down);
    overflow_->setAccessibleName("已收起的标签页");
    overflow_->hide();
    static_cast<QHBoxLayout*>(rightTools_->layout())->addWidget(overflow_);
    connect(newQuery_, &QToolButton::clicked, this, &WorkspaceTabs::newQueryRequested);
    connect(overflow_, &QToolButton::clicked, this, [this] { showTabPicker(false); });
    connect(this, &QTabWidget::currentChanged, this, [this](int index) {
        if (auto* pane = widget(index); pane && !restoring_)
            pane->setProperty(recentProperty, ++clock_);
        scheduleLayout();
    });
    connect(bar, &QTabBar::tabMoved, this, [this] { scheduleLayout(); });
    applyPreferences(settings_);
}

void WorkspaceTabs::applyPreferences(const WorkspaceTabSettings& settings) {
    settings_ = settings;
    auto* bar = static_cast<WorkspaceTabBar*>(tabBar());
    bar->hoverClose = settings_.hoverClose;
    bar->setProperty("compactWorkspaceTabs", settings_.compact);
    bar->style()->unpolish(bar);
    bar->style()->polish(bar);
    leftTools_->layout()->removeWidget(newQuery_);
    rightTools_->layout()->removeWidget(newQuery_);
    auto* controls = settings_.newButtonOnLeft ? leftTools_ : rightTools_;
    static_cast<QHBoxLayout*>(controls->layout())->insertWidget(0, newQuery_);
    leftTools_->setVisible(settings_.newButtonOnLeft);
    newQuery_->show();
    scheduleLayout();
}

int WorkspaceTabs::insertWorkspace(QWidget* pane, const QIcon& icon, const QString& title) {
    if (restoring_ || settings_.insertion == WorkspaceTabSettings::Insertion::End)
        return addTab(pane, icon, title);
    const int afterPins = pinnedCount();
    const int position = settings_.insertion == WorkspaceTabSettings::Insertion::Start
        ? afterPins : qMax(afterPins, currentIndex() + 1);
    return insertTab(position, pane, icon, title);
}

void WorkspaceTabs::setCurrentIndex(int index) {
    if (index < 0 || index >= count())
        return;
    if (!isTabVisible(index))
        setTabVisible(index, true);
    QTabWidget::setCurrentIndex(index);
}

void WorkspaceTabs::setCurrentWidget(QWidget* pane) {
    setCurrentIndex(indexOf(pane));
}

void WorkspaceTabs::setTabText(int index, const QString& title) {
    if (auto* pane = widget(index); pane && isPinned(index)) {
        pane->setProperty(titleProperty, title);
        tabBar()->setAccessibleTabName(index, title);
    } else {
        QTabWidget::setTabText(index, title);
    }
    scheduleLayout();
}

QString WorkspaceTabs::tabText(int index) const {
    const auto* pane = widget(index);
    return pane && isPinned(index) ? pane->property(titleProperty).toString() : QTabWidget::tabText(index);
}

bool WorkspaceTabs::isPinned(int index) const {
    const auto* pane = widget(index);
    return pane && pane->property(pinnedProperty).toBool();
}

void WorkspaceTabs::setPinned(int index, bool pinned) {
    auto* pane = widget(index);
    if (!pane || isPinned(index) == pinned)
        return;
    const auto title = tabText(index);
    const int start = pinnedCount();
    pane->setProperty(pinnedProperty, pinned);
    tabBar()->setTabData(index, pinned);
    if (pinned) {
        if (!isTabVisible(index))
            setTabVisible(index, true);
        pane->setProperty(titleProperty, title);
        if (auto* close = tabBar()->tabButton(index, QTabBar::RightSide)) {
            tabBar()->setTabButton(index, QTabBar::RightSide, nullptr);
            close->deleteLater();
        }
        if (tabIcon(index).isNull())
            setTabIcon(index, quickActionIcon(QuickActionIcon::Document, false));
        QTabWidget::setTabText(index, {});
        tabBar()->setAccessibleTabName(index, title);
    } else {
        QTabWidget::setTabText(index, title);
        tabBar()->setAccessibleTabName(index, {});
        addCloseButton(index);
    }
    if (!restoring_)
        tabBar()->moveTab(index, pinned ? start : start - 1);
    scheduleLayout();
}

int WorkspaceTabs::pinnedCount() const {
    int countPinned = 0;
    for (int i = 0; i < count(); ++i)
        countPinned += isPinned(i);
    return countPinned;
}

void WorkspaceTabs::setRestoring(bool restoring) {
    restoring_ = restoring;
    if (!restoring && currentWidget())
        currentWidget()->setProperty(recentProperty, ++clock_);
    scheduleLayout();
}

void WorkspaceTabs::restoreTabState(int index, bool pinned, qulonglong recent) {
    if (auto* pane = widget(index)) {
        pane->setProperty(recentProperty, recent);
        clock_ = qMax(clock_, recent);
        setPinned(index, pinned);
    }
}

qulonglong WorkspaceTabs::lastUsed(int index) const {
    const auto* pane = widget(index);
    return pane ? pane->property(recentProperty).toULongLong() : 0;
}

void WorkspaceTabs::addCloseButton(int index) {
    auto* button = tabBar()->tabButton(index, QTabBar::RightSide);
    if (!button) {
        auto* close = new Button("关闭标签页", "closeWorkspaceTab", QuickActionIcon::Close, tabBar());
        close->setToolButtonStyle(Qt::ToolButtonIconOnly);
        close->setIconSize({12, 12});
        close->setFixedSize(19, 19);
        const QPointer<QWidget> pane(widget(index));
        connect(close, &QToolButton::clicked, this, [this, pane] {
            if (pane && indexOf(pane) >= 0)
                emit tabCloseRequested(indexOf(pane));
        });
        tabBar()->setTabButton(index, QTabBar::RightSide, close);
        button = close;
    }
    button->setObjectName("closeWorkspaceTab");
    button->setAccessibleName("关闭标签页");
    button->setToolTip("关闭此标签页");
}

void WorkspaceTabs::resizeEvent(QResizeEvent* event) {
    QTabWidget::resizeEvent(event);
    scheduleLayout();
}

void WorkspaceTabs::tabInserted(int index) {
    addCloseButton(index);
    scheduleLayout();
}

void WorkspaceTabs::tabRemoved(int) {
    scheduleLayout();
}

void WorkspaceTabs::scheduleLayout() {
    if (layoutPending_)
        return;
    layoutPending_ = true;
    QTimer::singleShot(0, this, [this] {
        layoutPending_ = false;
        fitTabs();
        if (picker_ && picker_->isVisible())
            rebuildPicker();
    });
}

void WorkspaceTabs::fitTabs() {
    if (restoring_)
        return;
    auto* bar = static_cast<WorkspaceTabBar*>(tabBar());
    int nextPinned = 0;
    for (int i = 0; i < count(); ++i) {
        if (!isPinned(i))
            continue;
        if (i != nextPinned)
            bar->moveTab(i, nextPinned);
        ++nextPinned;
    }

    const auto* rightLayout = rightTools_->layout();
    const auto margins = rightLayout->contentsMargins();
    const int controlsWidth = settings_.newButtonOnLeft
        ? leftTools_->sizeHint().width() : newQuery_->sizeHint().width();
    int remaining = contentsRect().width() - controlsWidth - margins.left() - margins.right() - 8;
    QList<int> candidates;
    QList<int> widths;
    int candidateWidth = 0;
    const auto isUnsaved = [this](int index) { return tabText(index).endsWith(unsavedSuffix); };
    QSet<int> visible;
    for (int i = 0; i < count(); ++i) {
        const int width = bar->preferredWidth(i);
        widths.append(width);
        if (!settings_.foldInactive || i == currentIndex() || isPinned(i)) {
            visible.insert(i);
            remaining -= width;
        } else {
            candidates.append(i);
            candidateWidth += width;
        }
    }
    // Check whether every tab fits before reserving room for the overflow button.
    if (!candidates.isEmpty() && candidateWidth > remaining) {
        std::stable_sort(candidates.begin(), candidates.end(), [&](int a, int b) {
            if (settings_.keepEditedVisible && isUnsaved(a) != isUnsaved(b))
                return isUnsaved(a);
            return lastUsed(a) > lastUsed(b);
        });
        const int gap = settings_.newButtonOnLeft ? 0 : rightLayout->spacing();
        int reserved = 0;
        for (;;) {
            QList<int> fitted;
            int available = remaining - reserved;
            for (int index : candidates) {
                if (widths[index] <= available) {
                    fitted.append(index);
                    available -= widths[index];
                }
            }
            overflow_->setText(QString::number(candidates.size() - fitted.size()));
            const int buttonWidth = overflow_->sizeHint().width() + gap;
            if (buttonWidth <= reserved) {
                for (int index : fitted)
                    visible.insert(index);
                break;
            }
            // The count can gain another digit after the button takes space.
            reserved = buttonWidth;
        }
    } else
        for (int index : candidates)
            visible.insert(index);
    // Restore newly eligible tabs first so Qt always has an available selection.
    for (int i = 0; i < count(); ++i)
        if (visible.contains(i) && !isTabVisible(i))
            setTabVisible(i, true);
    for (int i = 0; i < count(); ++i)
        if (!visible.contains(i) && isTabVisible(i))
            setTabVisible(i, false);
    bar->updateCloseButtons(bar->tabAt(bar->mapFromGlobal(QCursor::pos())));
    const auto hidden = count() - visible.size();
    overflow_->setVisible(hidden > 0);
    if (hidden > 0) {
        const auto summary = QString("%1 个已收起的标签页").arg(hidden);
        overflow_->setToolTip(summary);
        overflow_->setAccessibleName(summary);
    } else if (picker_ && !pickerAllTabs_)
        picker_->close();
}

void WorkspaceTabs::showTabPicker(bool allTabs) {
    if (count() == 0 || (!allTabs && overflow_->isHidden()))
        return;
    if (picker_) {
        picker_->close();
        return;
    }
    pickerAllTabs_ = allTabs;
    picker_ = new QFrame(this, Qt::Popup);
    picker_->setObjectName("workspaceTabsPopup");
    picker_->setAttribute(Qt::WA_DeleteOnClose);
    picker_->setStyleSheet(
        "QFrame#workspaceTabsPopup { background:#fff; border:1px solid #cbd8e4; border-radius:6px; }"
        "QTreeWidget#workspaceTabChoices { background:#fff; }"
        "QTreeWidget#workspaceTabChoices::item { padding:3px 2px; }");
    auto* layout = new QVBoxLayout(picker_);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    search_ = new TextInput(picker_);
    search_->setObjectName("workspaceTabSearch");
    const auto searchLabel = allTabs ? "搜索标签页" : "搜索已收起的标签页";
    search_->setPlaceholderText(searchLabel);
    search_->setAccessibleName(searchLabel);
    search_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    layout->addWidget(search_);
    choices_ = new QTreeWidget(picker_);
    choices_->setObjectName("workspaceTabChoices");
    choices_->setAccessibleName("标签页列表");
    choices_->setHeaderHidden(true);
    choices_->setColumnCount(2);
    choices_->setRootIsDecorated(false);
    choices_->setUniformRowHeights(true);
    choices_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    choices_->header()->setStretchLastSection(false);
    choices_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    choices_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    choices_->header()->resizeSection(1, 28);
    layout->addWidget(choices_, 1);
    connect(search_, &QLineEdit::textChanged, picker_, [this] { rebuildPicker(); });
    connect(search_, &QLineEdit::returnPressed, picker_, [this] { choosePickerRow(false); });
    connect(choices_, &QTreeWidget::itemActivated, picker_, [this](QTreeWidgetItem*, int column) {
        if (column == 0) choosePickerRow(false);
    });
    connect(choices_, &QTreeWidget::itemClicked, picker_, [this](QTreeWidgetItem*, int column) {
        choosePickerRow(column == 1);
    });
    auto* moveDown = new QShortcut(QKeySequence(Qt::Key_Down), search_);
    moveDown->setContext(Qt::WidgetShortcut);
    connect(moveDown, &QShortcut::activated, picker_, [this] { choices_->setFocus(); });
    auto* closeRow = new QShortcut(QKeySequence(Qt::Key_Delete), choices_);
    closeRow->setContext(Qt::WidgetShortcut);
    connect(closeRow, &QShortcut::activated, picker_, [this] { choosePickerRow(true); });

    rebuildPicker();
    const QWidget* anchorWidget = overflow_->isVisible() ? static_cast<QWidget*>(overflow_) : tabBar();
    const QPoint anchor = anchorWidget->mapToGlobal(anchorWidget->rect().bottomRight());
    const auto* screen = QGuiApplication::screenAt(anchor);
    const QRect area = screen ? screen->availableGeometry() : QRect(anchor - QPoint(420, 450), QSize(860, 900));
    const int width = qMin(356, area.width());
    const int height = qMin(420, qMax(116, choices_->topLevelItemCount() * 27 + 42));
    picker_->resize(width, qMin(height, area.height()));
    const int x = qBound(area.left(), anchor.x() - width + 1, area.right() - width + 1);
    const int below = anchor.y() + 2;
    const int above = anchorWidget->mapToGlobal(QPoint(0, 0)).y() - picker_->height() - 2;
    const int y = qBound(area.top(), below + picker_->height() <= area.bottom() + 1 ? below : above,
                         area.bottom() - picker_->height() + 1);
    picker_->move(x, y);
    picker_->show();
    search_->setFocus();
}

void WorkspaceTabs::rebuildPicker() {
    auto* selection = choices_->currentItem();
    QPointer<QWidget> selected = selection
        ? pickerPanes_.value(selection->data(0, Qt::UserRole).toInt()) : QPointer<QWidget>{};
    choices_->clear();
    pickerPanes_.clear();
    const auto needle = search_->text().trimmed();
    for (int i = 0; i < count(); ++i) {
        if (!pickerAllTabs_ && isTabVisible(i))
            continue;
        const auto title = tabText(i);
        if (!matchesTab(title, tabToolTip(i), needle))
            continue;
        auto* item = new QTreeWidgetItem(choices_);
        item->setText(0, title);
        item->setIcon(0, tabIcon(i));
        auto tooltip = tabToolTip(i).isEmpty() ? title : tabToolTip(i);
        const bool unsaved = title.endsWith(unsavedSuffix);
        if (unsaved) {
            tooltip += "\n未保存修改";
            item->setData(0, Qt::AccessibleDescriptionRole, "未保存修改");
        }
        item->setToolTip(0, tooltip);
        item->setToolTip(1, isPinned(i) ? "已固定" : "关闭标签页");
        item->setIcon(1, quickActionIcon(isPinned(i) ? QuickActionIcon::Protection : QuickActionIcon::Close, false));
        item->setData(0, Qt::UserRole, int(pickerPanes_.size()));
        pickerPanes_.append(widget(i));
        auto font = item->font(0);
        font.setBold(i == currentIndex());
        font.setItalic(unsaved);
        item->setFont(0, font);
        if (widget(i) == selected || (!selected && needle.isEmpty() && i == currentIndex()))
            choices_->setCurrentItem(item);
    }
    if (!choices_->currentItem() && choices_->topLevelItemCount())
        choices_->setCurrentItem(choices_->topLevelItem(0));
    if (pickerPanes_.isEmpty()) {
        auto* empty = new QTreeWidgetItem(choices_);
        empty->setText(0, "未找到匹配的标签页");
        empty->setFlags(Qt::NoItemFlags);
    }
}

void WorkspaceTabs::choosePickerRow(bool close) {
    auto* item = choices_->currentItem();
    if (!item || !item->data(0, Qt::UserRole).isValid())
        return;
    const auto pane = pickerPanes_.value(item->data(0, Qt::UserRole).toInt());
    const int index = pane ? indexOf(pane) : -1;
    if (index < 0)
        return;
    if (close) {
        if (!isPinned(index))
            emit tabCloseRequested(index);
        return;
    }
    picker_->close();
    setCurrentIndex(index);
}

} // namespace navidog::ui
