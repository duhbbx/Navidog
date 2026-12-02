#pragma once
#include "navidog/sql_analysis.hpp"
#include <QWidget>
#include <QHash>
#include <QJsonArray>
#include <functional>
class QTreeView;
class QStandardItemModel;
class QStandardItem;
class QLabel;
class SqlAstView final : public QWidget {
public:
  explicit SqlAstView(QWidget *parent = nullptr);
  ~SqlAstView() override;
  void prepareForClose();
  void setReport(const navidog::SqlExecutionAnalysis &);
  void reset();
  std::function<void(int, int, const QByteArray &)> sourceActivated;

private:
  QTreeView *tree_;
  QStandardItemModel *model_;
  QLabel *status_;
  struct Branch { QJsonValue value; int offset; };
  QHash<QStandardItem *, Branch> branches_;
  QJsonArray exported_;
  QByteArray sourceHash_;
  int nodes_ = 0;
  void appendValue(QStandardItem *, const QString &, const QJsonValue &, int offset);
  void expandBranch(QStandardItem *);
};
