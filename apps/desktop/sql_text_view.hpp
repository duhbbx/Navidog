#pragma once

#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <QMap>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <memory>

class QMenu;
class QPainter;
class QContextMenuEvent;
class SqlLineGutter;

class SqlTextView : public QPlainTextEdit {
public:
    explicit SqlTextView(QWidget *parent = nullptr);
    ~SqlTextView() override;
    int gutterWidth() const;
    void setPlainText(const QString &);

protected:
    void changeEvent(QEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void showEvent(QShowEvent *) override;
    void updateMargins();
    void setGutterBlockCountHint(int count) { gutterBlockCountHint_ = count; }
    void observeSqlDocument();
    void setFoldDialect(quesail::sql::compiler::Dialect, quesail::sql::Dialect,
                        quesail::sql::compiler::SqlExtension, bool enabled = true);
    void disableFolding();
    void addFoldActions(QMenu &, const QContextMenuEvent &);
    void revealSqlLine(const QTextBlock &);
    QTextBlock nextVisibleBlock(QTextBlock) const;
    int lineAtViewportY(int) const;
    QWidget *sqlGutter() const;
    virtual int markerWidth() const { return 0; }
    virtual QColor paintLineMarker(QPainter &, const QTextBlock &, int top);
    virtual void markerClicked(const QTextBlock &, Qt::KeyboardModifiers) {}
    virtual QString markerTooltip(const QTextBlock &) const { return {}; }

private:
    friend class SqlLineGutter;
    struct Collapsed { QTextBlock first, last; };
    SqlLineGutter *gutter_;
    QTimer foldTimer_;
    QMetaObject::Connection structureChanged_, countChanged_;
    QMap<int, int> folds_, collapsedEnds_;
    QVector<Collapsed> collapsed_;
    QVector<QTextBlock> hidden_;
    std::shared_ptr<std::atomic_bool> foldCancel_;
    quint64 foldRevision_ = 0;
    int gutterBlockCountHint_ = 0;
    bool foldingEnabled_ = true, foldBusy_ = false, updatingVisibility_ = false;
    bool foldsCurrent_ = false;
    quesail::sql::compiler::Dialect dialect_ = quesail::sql::compiler::Dialect::PostgreSQL;
    quesail::sql::Dialect lexicalDialect_ = quesail::sql::Dialect::PostgreSQL;
    quesail::sql::compiler::SqlExtension extension_ = quesail::sql::compiler::SqlExtension::None;

    void invalidateFolds();
    void computeFolds();
    void applyFolds();
    void toggleFold(int);
    void expandAll();
    int foldAtLine(int) const;
    QTextBlock blockAtY(int) const;
    void paintGutter(QPaintEvent *);
};
