#pragma once
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/types.hpp"
#include <QFormLayout>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QMap>
#include <functional>
class SqlEditor;
class ConnectionOptionsEditor final:public QObject {
public:
    explicit ConnectionOptionsEditor(QWidget* parent);
    QWidget *advancedPage,*sslPage,*sshPage,*httpPage,*notesPage;
    QFormLayout *advancedForm, *sessionForm, *sshForm;
    quesail::ui::CheckBox *tls,*savePassword,*externalAuthentication;
    quesail::ui::Select *oracleAddress,*oracleRole;
    QRadioButton *serviceName,*sid;
    QString hostKey;
    bool sshEnabled() const;
    std::function<void()> changed;
    std::function<quesail::ui::ExportContext()> outputContext;
    void setProfile(const quesail::ConnectionProfile&);
    void setSshDefaults(const quesail::SshSessionOptions &);
    void setJdbcDriverJar(const QString&);
    void apply(quesail::ConnectionProfile&)const;
    void updateKind(quesail::DatabaseKind);
    void resetHostKey();
private:
    quesail::DatabaseKind kind_=quesail::DatabaseKind::SQLite;
    QMap<QString,quesail::ui::TextInput*> text_;
    QMap<QString,quesail::ui::Select*> select_;
    QMap<QString,quesail::ui::NumberInput*> number_;
    QMap<QString,quesail::ui::CheckBox*> check_;
    QMap<QString,QWidget*> rows_;
    QPlainTextEdit *notes_, *sshStartup_;
    SqlEditor *initialSql_;
    QFormLayout *behaviorForm_, *sslForm_, *sshAuthForm_, *sshSessionForm_;
    quesail::SshSessionOptions sshDefaults_;
    QLabel *sshHeading_;
    void optionalNumber(QFormLayout*, const QString& flag, const QString& key,
                        const QString& label, int minimum, int maximum);
    quesail::ui::TextInput* input(QFormLayout*,QString key,QString label,bool password=false);
    quesail::ui::TextInput* file(QFormLayout*,QString key,QString label,bool directory=false);
    quesail::ui::CheckBox* check(QFormLayout*,QString key,QString label);
    quesail::ui::NumberInput* number(QFormLayout*,QString key,QString label,int min,int max);
    quesail::ui::Select* select(QFormLayout*,QString key,QString label,const QStringList&,bool editable=false);
    void watch(QWidget*);
    void updateEnabled();
    void notify();
    void showSshSessionOptions(const quesail::SshSessionOptions &);
};
