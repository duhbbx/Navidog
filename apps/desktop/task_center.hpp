#pragma once

#include "navidog/background_tasks.hpp"
#include <QPointer>
#include <QWidget>

class QDialog;
class QProgressBar;
class QPlainTextEdit;
class QStatusBar;
class QTableView;
class QLabel;
class MainWindow;

namespace navidog::ui {
class PushButton;
class Select;
class TaskListModel;

BackgroundTasks* backgroundTasksFor(const QWidget*);
void rememberTaskDialog(const QString&, QDialog&);

class TaskCenter final : public QObject {
    Q_OBJECT
public:
    TaskCenter(BackgroundTasks&, QStatusBar&, QWidget& window);
    void show();
    void rememberDialog(const QString&, QDialog&, bool keepFinished = false);

private:
    BackgroundTasks& tasks_;
    PushButton* entry_;
    QDialog* dialog_;
    QTableView* grid_;
    TaskListModel* model_;
    QLabel *count_, *detailTitle_;
    QPlainTextEdit* detail_;
    QProgressBar* progress_;
    Select* artifacts_;
    PushButton *reopen_, *stop_, *openFile_, *openFolder_, *clear_;
    struct TaskWindow {
        QPointer<QDialog> dialog;
        bool keepFinished = false;
    };
    QHash<QString, TaskWindow> dialogs_;

    QString selectedId() const;
    void refresh(const QString& id);
    void refreshSelection();
    void openArtifact(bool directory);
    void reopen();
};

}
