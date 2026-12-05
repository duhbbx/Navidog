#pragma once

#include <string_view>

namespace navidog::sql::detail {
inline bool sqlServerControlKeyword(std::string_view keyword, std::string_view previous,
                                    std::string_view next) {
    if (keyword == "WHILE" || keyword == "BREAK" || keyword == "CONTINUE" ||
        keyword == "RETURN" || keyword == "THROW") return true;
    if (keyword == "BEGIN")
        return next != "TRAN" && next != "TRANSACTION" && next != "DISTRIBUTED" &&
               next != "CONVERSATION" && next != "DIALOG";
    if (keyword != "IF") return false;
    return next != "EXISTS" ||
        !(previous == "TABLE" || previous == "COLUMN" || previous == "CONSTRAINT" ||
          previous == "INDEX" || previous == "VIEW" ||
          previous == "SCHEMA" || previous == "PROCEDURE" || previous == "PROC" ||
          previous == "FUNCTION" || previous == "TRIGGER" || previous == "TYPE" ||
          previous == "DATABASE" || previous == "SYNONYM" || previous == "SEQUENCE" ||
          previous == "USER" || previous == "ROLE" || previous == "RULE" ||
          previous == "DEFAULT" || previous == "AGGREGATE" || previous == "POLICY");
}
}
