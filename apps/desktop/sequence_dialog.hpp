#pragma once
#include "components.hpp"
#include "navidog/sequence_design.hpp"
#include <QMap>
class SqlReadOnlyView;
class QFormLayout;

class SequenceDialog final : public navidog::ui::Dialog {
    Q_OBJECT
  public:
    SequenceDialog(const navidog::ConnectionProfile &,
                   const navidog::CatalogNode &, bool existing,
                   QWidget *parent = nullptr);
    navidog::CatalogNode desiredNode() const;
    const navidog::SourceDefinition &baseline() const { return baseline_; }
    QString previewSql() const { return sql_; }
    bool changedServer() const { return changed_; }
    void acceptDefinition(const navidog::SourceDefinition &);
    void loadFailed(const QString &);
    void setBusy(bool);
    void showResult(const navidog::SourceDesignResult &);
    void accept() override;
    void reject() override;
  signals:
    void reloadRequested();
    void executeRequested();
    void cancelRequested();

  private:
    navidog::ConnectionProfile profile_;
    navidog::SourceDefinition baseline_;
    navidog::CatalogNode node_;
    QJsonObject values_;
    QString sql_, submittedSql_;
    bool loaded_, busy_ = false, rebuilding_ = false, changed_ = false,
                  reloadRequired_ = false;
    navidog::ui::TextInput *name_;
    QWidget *fieldsPanel_;
    QFormLayout *fields_;
    QMap<QString, QWidget *> inputs_;
    SqlReadOnlyView *preview_;
    QLabel *message_;
    navidog::ui::PushButton *execute_, *reload_, *close_, *copy_;
    QJsonObject values() const;
    bool editable() const;
    void rebuildFields();
    void updatePreview();
};
