#pragma once
#include "components.hpp"
#include "connection_options_editor.hpp"
#include "quesail/query_service.hpp"
#include <QLabel>
#include <QFormLayout>
#include <QStackedWidget>
#include <QTabWidget>
#include <QMap>

class ConnectionStatusLabel;

// A draft wizard: testing creates an isolated connection; saving never connects.
class ConnectionDialog final : public quesail::ui::Dialog {
public:
    enum { ManageDrivers = 2 };
    quesail::DatabaseKind driverKind() const { return kind_; }
    void resumeAfterDriverManagement(const QString& jar);
    ConnectionDialog(const quesail::ConnectionProfile&,bool editing,const QVector<quesail::ConnectionGroup>&,quesail::QueryService&,QWidget* parent=nullptr,bool chooseTypeFirst=false);
    quesail::ConnectionProfile profile() const;
    void setSshDefaults(const quesail::SshSessionOptions &);
    void configureSshRoutes(const QVector<quesail::ConnectionProfile> &, const QString &id,
        std::function<bool(quesail::ConnectionProfile &, bool)>,
        std::function<bool(const QString &, const QString &)>);
    void reject() override;
private:
    QLineEdit* mongoAuthDatabase_ = nullptr;
    quesail::ConnectionProfile original_;
    QVector<quesail::ConnectionGroup> groups_;
    quesail::QueryService& service_;
    QString testId_, databaseListId_;
    std::optional<quesail::ConnectionProfile> testedProfile_, databaseListProfile_;
    bool testing_=false,editing_=false,driverReady_=false;
    quesail::DatabaseKind kind_=quesail::DatabaseKind::Unknown;
    quesail::DatabaseKind pendingKind_=quesail::DatabaseKind::Unknown;
    QMap<int,quesail::ConnectionProfile> drafts_;
    quesail::ui::TextInput *name_,*host_,*database_,*initialDatabase_,*user_,*password_;
    quesail::ui::Select *version_,*group_,*oceanBaseMode_,*h2Mode_;
    quesail::ui::NumberInput* port_;
    quesail::ui::CheckBox *tls_,*readOnly_,*passwordless_;
    quesail::ui::Button *redisUri_, *generalDatabases_, *initialDatabases_;
    quesail::ui::Select *redisMode_;
    quesail::ui::TextInput *redisMaster_, *redisSeeds_, *redisSentinelUser_, *redisSentinelPassword_;
    quesail::ui::CheckBox *redisSentinelAuth_;
    quesail::ui::PushButton *browse_,*test_,*back_,*save_,*drivers_,*next_=nullptr;
    QLabel *badge_,*title_,*driverNote_,*databaseLabel_;
    ConnectionStatusLabel* result_;
    QWidget *generalPage_,*advancedPage_,*databasePage_,*sslPage_,*path_,*endpoint_;
    ConnectionOptionsEditor* extra_=nullptr;
    quesail::SshSessionOptions sshDefaults_;
    QWidget* oracleIdentity_;
    QStackedWidget* pages_;
    QWidget *picker_=nullptr,*settings_=nullptr;
    QTabWidget* tabs_;
    QFormLayout *general_, *credentials_;
    quesail::ui::Select *sshEnvironment_=nullptr;
    quesail::ui::PushButton *editSshRoute_=nullptr;
    QStringList sshJumpIds_;
    QMap<QString, QString> sshRouteChoices_;
    std::function<bool(quesail::ConnectionProfile &, bool)> resolveSshRoute_;
    std::function<bool(const QString &, const QString &)> trustSshHop_;
    void editSshRoute();
    void updateSshRouteLabel();
    void buildPicker();
    void buildSettings();
    void chooseDriver(quesail::DatabaseKind);
    void updateDriver();
    void showSettings();
    void showPicker();
    bool validate(bool requireName=true);
    void loadInitialDatabases();
    void setTesting(bool);
    void setResult(const QString&, const QString& color = {});
};
