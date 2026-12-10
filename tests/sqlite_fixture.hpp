#pragma once

#include <QDir>
#include <QFileInfo>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail::test {

// Only used with test-owned temporary directories.
inline QString sqliteFixture(const QString& directory) {
    const auto path = QDir(directory).filePath("sqlite-fixture.db");
    if (QFileInfo::exists(path))
        return path;

    sqlite3* handle = nullptr;
    const int opened = sqlite3_open(path.toUtf8().constData(), &handle);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(handle, sqlite3_close);
    if (opened != SQLITE_OK)
        throw std::runtime_error("Could not create the SQLite test fixture");
    const auto schema = R"SQL(
        BEGIN;
        CREATE TABLE customers(id INTEGER PRIMARY KEY, name TEXT NOT NULL, city TEXT, email TEXT);
        WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<240)
        INSERT INTO customers SELECT x, '客户 '||printf('%03d',x),
            CASE x%4 WHEN 0 THEN '武汉' WHEN 1 THEN '杭州' WHEN 2 THEN '上海' ELSE '成都' END,
            'customer'||x||'@example.com' FROM n;
        CREATE TABLE orders(id INTEGER PRIMARY KEY, order_no TEXT NOT NULL, customer_id INTEGER,
            status TEXT, total_cents INTEGER, created_at TEXT, FOREIGN KEY(customer_id) REFERENCES customers(id));
        CREATE INDEX orders_customer ON orders(customer_id);
        WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000)
        INSERT INTO orders SELECT x, printf('HB-%06d',x), 1+x%240,
            CASE x%7 WHEN 0 THEN 'pending' ELSE 'paid' END, 1200+x%89000,
            printf('2026-11-%02d 10:%02d:00',1+x%15,x%60) FROM n;
        COMMIT;
    )SQL";
    if (sqlite3_exec(database.get(), schema, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(database.get()));
    return path;
}

} // namespace quesail::test
