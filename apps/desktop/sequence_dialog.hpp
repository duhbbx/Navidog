#pragma once
#include "components.hpp"
#include "quesail/sequence_design.hpp"
#include <QMap>
class SqlReadOnlyView;
class QFormLayout;

class SequenceDialog final : public quesail::ui::Dialog {
    Q_OBJECT
  public:
    SequenceDialog(const quesail::ConnectionProfile &,
                   const quesail::CatalogNode &, bool existing,
                   QWidget *parent = nullptr);
    quesail::CatalogNode desiredNode() const;
    const quesail::SourceDefinition &baseline() const { return baseline_; }
    QString previewSql() const { return sql_; }
    bool changedServer() const { return changed_; }
    void acceptDefinition(const quesail::SourceDefinition &);
    void loadFailed(const QString &);
    void setBusy(bool);
    void showResult(const quesail::SourceDesignResult &);
    void accept() override;
    void reject() override;
  signals:
    void reloadRequested();
    void executeRequested();
    void cancelRequested();

  private:
    quesail::ConnectionProfile profile_;
    quesail::SourceDefinition baseline_;
    quesail::CatalogNode node_;
    QJsonObject values_;
    QString sql_, submittedSql_;
    bool loaded_, busy_ = false, rebuilding_ = false, changed_ = false,
                  reloadRequired_ = false;
    quesail::ui::TextInput *name_;
    QWidget *fieldsPanel_;
    QFormLayout *fields_;
    QMap<QString, QWidget *> inputs_;
    SqlReadOnlyView *preview_;
    QLabel *message_;
    quesail::ui::PushButton *execute_, *reload_, *close_, *copy_;
    QJsonObject values() const;
    bool editable() const;
    void rebuildFields();
    void updatePreview();
};
