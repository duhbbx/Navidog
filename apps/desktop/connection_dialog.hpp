#pragma once
#include "components.hpp"
#include "connection_options_editor.hpp"
#include "navidog/query_service.hpp"
#include <QLabel>
#include <QFormLayout>
#include <QStackedWidget>
#include <QTabWidget>
#include <QMap>

class ConnectionStatusLabel;

// A draft wizard: testing creates an isolated connection; saving never connects.
class ConnectionDialog final : public navidog::ui::Dialog {
public:
    enum { ManageDrivers = 2 };
    navidog::DatabaseKind driverKind() const { return kind_; }
    void resumeAfterDriverManagement(const QString& jar);
    ConnectionDialog(const navidog::ConnectionProfile&,bool editing,const QVector<navidog::ConnectionGroup>&,navidog::QueryService&,QWidget* parent=nullptr,bool chooseTypeFirst=false);
    navidog::ConnectionProfile profile() const;
    void setSshDefaults(const navidog::SshSessionOptions &);
    void configureSshRoutes(const QVector<navidog::ConnectionProfile> &, const QString &id,
        std::function<bool(navidog::ConnectionProfile &, bool)>,
        std::function<bool(const QString &, const QString &)>);
    void reject() override;
private:
    QLineEdit* mongoAuthDatabase_ = nullptr;
    navidog::ConnectionProfile original_;
    QVector<navidog::ConnectionGroup> groups_;
    navidog::QueryService& service_;
    QString testId_, databaseListId_;
    std::optional<navidog::ConnectionProfile> testedProfile_, databaseListProfile_;
    bool testing_=false,editing_=false,driverReady_=false;
    navidog::DatabaseKind kind_=navidog::DatabaseKind::Unknown;
    navidog::DatabaseKind pendingKind_=navidog::DatabaseKind::Unknown;
    QMap<int,navidog::ConnectionProfile> drafts_;
    navidog::ui::TextInput *name_,*host_,*database_,*initialDatabase_,*user_,*password_;
    navidog::ui::Select *version_,*group_,*oceanBaseMode_,*h2Mode_;
    navidog::ui::NumberInput* port_;
    navidog::ui::CheckBox *tls_,*readOnly_,*passwordless_;
    navidog::ui::Button *redisUri_, *generalDatabases_, *initialDatabases_;
    navidog::ui::Select *redisMode_;
    navidog::ui::TextInput *redisMaster_, *redisSeeds_, *redisSentinelUser_, *redisSentinelPassword_;
    navidog::ui::CheckBox *redisSentinelAuth_;
    navidog::ui::PushButton *browse_,*test_,*back_,*save_,*drivers_,*next_=nullptr;
    QLabel *badge_,*title_,*driverNote_,*databaseLabel_;
    ConnectionStatusLabel* result_;
    QWidget *generalPage_,*advancedPage_,*databasePage_,*sslPage_,*path_,*endpoint_;
    ConnectionOptionsEditor* extra_=nullptr;
    navidog::SshSessionOptions sshDefaults_;
    QWidget* oracleIdentity_;
    QStackedWidget* pages_;
    QWidget *picker_=nullptr,*settings_=nullptr;
    QTabWidget* tabs_;
    QFormLayout *general_, *credentials_;
    navidog::ui::Select *sshEnvironment_=nullptr;
    navidog::ui::PushButton *editSshRoute_=nullptr;
    QStringList sshJumpIds_;
    QMap<QString, QString> sshRouteChoices_;
    std::function<bool(navidog::ConnectionProfile &, bool)> resolveSshRoute_;
    std::function<bool(const QString &, const QString &)> trustSshHop_;
    void editSshRoute();
    void updateSshRouteLabel();
    void buildPicker();
    void buildSettings();
    void chooseDriver(navidog::DatabaseKind);
    void updateDriver();
    void showSettings();
    void showPicker();
    bool validate(bool requireName=true);
    void loadInitialDatabases();
    void setTesting(bool);
    void setResult(const QString&, const QString& color = {});
};
