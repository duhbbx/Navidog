#pragma once

#include <QString>
#include <stdexcept>

namespace quesail {
class MySqlServerError final : public std::runtime_error {
public:
    const unsigned code;
    MySqlServerError(unsigned errorCode, const QString& message)
        : std::runtime_error(message.toStdString()), code(errorCode) {}
};
}
