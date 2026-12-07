#pragma once
#include "components.hpp"
#include "quesail/driver_packages.hpp"
class QStandardItemModel;

class JavaLaunchDialog final : public quesail::ui::Dialog {
public:
    explicit JavaLaunchDialog(QWidget* parent = nullptr);
    quesail::JavaLaunchSettings settings() const;
    void accept() override;
private:
    quesail::ui::NumberInput *initial_, *maximum_;
    quesail::ui::MultiLineInput *options_, *preview_;
    quesail::ui::ObjectGrid* environment_;
    QStandardItemModel* variables_;
    QLabel* message_;
    quesail::ui::PushButton* save_;
    void load(const quesail::JavaLaunchSettings&);
    void updatePreview();
    void addVariable(const QString& name = {}, const QString& value = {}, bool remove = false);
};
