#pragma once

#include "workspace_tab_settings.hpp"
#include <QList>
#include <QPointer>
#include <QTabWidget>

class QFrame;
class QLineEdit;
class QResizeEvent;
class QToolButton;
class QTreeWidget;

namespace quesail::ui {

class WorkspaceTabs final : public QTabWidget {
    Q_OBJECT
public:
    explicit WorkspaceTabs(QWidget* parent = nullptr);
    void applyPreferences(const WorkspaceTabSettings& settings);
    int insertWorkspace(QWidget* pane, const QIcon& icon, const QString& title);
    void setCurrentIndex(int index);
    void setCurrentWidget(QWidget* pane);
    void setTabText(int index, const QString& title);
    QString tabText(int index) const;
    bool isPinned(int index) const;
    void setPinned(int index, bool pinned);
    void setRestoring(bool restoring);
    void restoreTabState(int index, bool pinned, qulonglong lastUsed);
    qulonglong lastUsed(int index) const;
    void showTabPicker(bool allTabs = true);

signals:
    void newQueryRequested();

protected:
    void resizeEvent(QResizeEvent*) override;
    void tabInserted(int index) override;
    void tabRemoved(int index) override;

private:
    void addCloseButton(int index);
    void scheduleLayout();
    void fitTabs();
    void rebuildPicker();
    void choosePickerRow(bool close);
    int pinnedCount() const;

    WorkspaceTabSettings settings_;
    QWidget* leftTools_;
    QWidget* rightTools_;
    QToolButton* newQuery_;
    QToolButton* overflow_;
    QPointer<QFrame> picker_;
    QLineEdit* search_ = nullptr;
    QTreeWidget* choices_ = nullptr;
    QList<QPointer<QWidget>> pickerPanes_;
    qulonglong clock_ = 0;
    bool layoutPending_ = false;
    bool restoring_ = false;
    bool pickerAllTabs_ = true;
};

} // namespace quesail::ui
