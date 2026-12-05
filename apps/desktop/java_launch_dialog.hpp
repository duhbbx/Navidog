#pragma once
#include "components.hpp"
#include "navidog/driver_packages.hpp"
class QStandardItemModel;

class JavaLaunchDialog final : public navidog::ui::Dialog {
public:
    explicit JavaLaunchDialog(QWidget* parent = nullptr);
    navidog::JavaLaunchSettings settings() const;
    void accept() override;
private:
    navidog::ui::NumberInput *initial_, *maximum_;
    navidog::ui::MultiLineInput *options_, *preview_;
    navidog::ui::ObjectGrid* environment_;
    QStandardItemModel* variables_;
    QLabel* message_;
    navidog::ui::PushButton* save_;
    void load(const navidog::JavaLaunchSettings&);
    void updatePreview();
    void addVariable(const QString& name = {}, const QString& value = {}, bool remove = false);
};
