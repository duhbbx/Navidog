#include "quesail/local_store.hpp"
#include "quesail/brand_compatibility.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QJsonDocument>
#include <QSet>
#include <sqlite3.h>
#include <stdexcept>
namespace quesail {
namespace {
void check(int rc, sqlite3 *db) {
  if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
    throw std::runtime_error(sqlite3_errmsg(db));
}
struct Statement {
  sqlite3 *db;
  sqlite3_stmt *s = nullptr;
  Statement(sqlite3 *db, const char *sql) : db(db) {
    check(sqlite3_prepare_v2(db, sql, -1, &s, nullptr), db);
  }
  ~Statement() { sqlite3_finalize(s); }
  void text(int n, const QString &value) {
    auto b = value.toUtf8();
    check(sqlite3_bind_text(s, n, b.constData(), b.size(), SQLITE_TRANSIENT),
          db);
  }
  void blob(int n, const QByteArray &value) {
    check(sqlite3_bind_blob(s, n, value.constData(), value.size(),
                            SQLITE_TRANSIENT),
          db);
  }
  bool row() {
    auto rc = sqlite3_step(s);
    check(rc, db);
    return rc == SQLITE_ROW;
  }
  QByteArray bytes(int n) {
    int len = sqlite3_column_bytes(s, n);
    if (len > 8 * 1024 * 1024)
      throw std::runtime_error("本地配置超过 8 MiB");
    return QByteArray(static_cast<const char *>(sqlite3_column_blob(s, n)),
                      len);
  }
};
} // namespace
struct LocalStore::Impl {
  sqlite3 *db = nullptr;
  ~Impl() {
    if (db)
      sqlite3_close(db);
  }
  void exec(const char *sql) {
    char *error = nullptr;
    auto rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    sqlite3_free(error);
    check(rc, db);
  }
};
namespace {
QString previousStorePath(const QString &directory) {
  return QDir(directory).filePath(previousProductName().toLower() + ".sqlite");
}

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

SqliteHandle openStoreForMigration(const QString &path, int flags) {
  sqlite3 *db = nullptr;
  const auto encoded = QFile::encodeName(path);
  const auto status = sqlite3_open_v2(encoded.constData(), &db, flags, nullptr);
  SqliteHandle handle(db, &sqlite3_close);
  check(status, db);
  sqlite3_busy_timeout(db, 1500);
  return handle;
}

void copyWorkspaceKey(const QString &source, const QString &destination) {
  const QFileInfo info(source);
  if (!info.exists() && !info.isSymLink()) return;
  QFile old(source);
  const auto privatePermissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
  const auto otherPermissions = QFileDevice::ReadGroup | QFileDevice::WriteGroup |
      QFileDevice::ReadOther | QFileDevice::WriteOther;
  if (info.isSymLink() || !info.isFile() || !old.open(QIODevice::ReadOnly) ||
      old.size() != 64 || (old.permissions() & otherPermissions))
    throw std::runtime_error("旧工作区的加密密钥无法安全迁移");
  const auto key = old.readAll();
  if (QFileInfo::exists(destination)) {
    QFile existing(destination);
    if (!QFileInfo(existing).isSymLink() && existing.open(QIODevice::ReadOnly) &&
        existing.size() == key.size() && !(existing.permissions() & otherPermissions) &&
        existing.readAll() == key)
      return; // A previous attempt completed the key before the database.
    throw std::runtime_error("目标工作区已有不同的加密密钥");
  }
  if (QFileInfo(destination).isSymLink())
    throw std::runtime_error("目标加密密钥不能是符号链接");
  QSaveFile out(destination);
  if (!out.open(QIODevice::WriteOnly) || !out.setPermissions(privatePermissions) ||
      out.write(key) != key.size() || !out.commit())
    throw std::runtime_error("无法保存迁移后的加密密钥");
}
} // namespace

QString localStorePath(const QString &directory) {
  return QDir(directory).filePath("quesail.sqlite");
}

bool hasLocalWorkspace(const QString &directory) {
  return QFileInfo::exists(localStorePath(directory)) ||
      QFileInfo::exists(previousStorePath(directory)) ||
      QFileInfo::exists(QDir(directory).filePath("connections.json"));
}

void migrateLocalWorkspace(const QString &directory) {
  const auto current = localStorePath(directory);
  const auto previous = previousStorePath(directory);
  if (QFileInfo::exists(current) || !QFileInfo::exists(previous)) return;
  if (QFileInfo(previous).isSymLink() || QFileInfo(current).isSymLink())
    throw std::runtime_error("本地配置数据库不能是符号链接");

  QTemporaryFile copy(QDir(directory).filePath(".workspace-migration-XXXXXX"));
  if (!copy.open() || !copy.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    throw std::runtime_error("无法创建临时工作区数据库");
  copy.close();
  {
    auto old = openStoreForMigration(previous, SQLITE_OPEN_READONLY);
    auto next = openStoreForMigration(copy.fileName(), SQLITE_OPEN_READWRITE);
    auto *backup = sqlite3_backup_init(next.get(), "main", old.get(), "main");
    if (!backup) throw std::runtime_error(sqlite3_errmsg(next.get()));
    const auto copied = sqlite3_backup_step(backup, -1);
    const auto finished = sqlite3_backup_finish(backup);
    if (copied != SQLITE_DONE || finished != SQLITE_OK)
      throw std::runtime_error("无法复制旧工作区数据库");
  }
  copyWorkspaceKey(previous + ".key", current + ".key");
  if (!copy.rename(current))
    throw std::runtime_error("无法启用迁移后的工作区数据库");
  copy.setAutoRemove(false);
}
LocalStore::LocalStore(const QString &path) : d(std::make_unique<Impl>()) {
  if (QFileInfo(path).isSymLink())
    throw std::runtime_error("本地配置数据库不能是符号链接");
  if (!QDir().mkpath(QFileInfo(path).absolutePath()))
    throw std::runtime_error("无法创建本地配置目录");
  auto bytes = QFile::encodeName(path);
  check(sqlite3_open_v2(bytes.constData(), &d->db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_NOMUTEX,
                        nullptr),
        d->db);
  sqlite3_busy_timeout(d->db, 1500);
  {
    Statement s(d->db, "PRAGMA user_version");
    if (s.row() && sqlite3_column_int(s.s, 0) > 1)
      throw std::runtime_error("本地数据库版本较新，未覆盖");
  }
  if (!QFile::setPermissions(path,
                             QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    throw std::runtime_error("无法设置本地配置文件权限");
  d->exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA "
          "foreign_keys=ON; PRAGMA secure_delete=ON; PRAGMA "
          "journal_size_limit=8388608; PRAGMA max_page_count=16384;");
  d->exec("CREATE TABLE IF NOT EXISTS app_documents(key TEXT PRIMARY KEY,value "
          "BLOB NOT NULL CHECK(length(value)<=8388608));CREATE TABLE IF NOT "
          "EXISTS connection_secrets(profile_id TEXT PRIMARY KEY,cipher BLOB "
          "NOT NULL CHECK(length(cipher)<=65536));PRAGMA user_version=1;");
}
LocalStore::~LocalStore() = default;
int LocalStore::dataVersion() const {
  Statement version(d->db, "PRAGMA data_version");
  return version.row() ? sqlite3_column_int(version.s, 0) : 0;
}

std::optional<QByteArray> LocalStore::document(const QString &key) const {
  Statement s(d->db, "SELECT value FROM app_documents WHERE key=?");
  s.text(1, key);
  if (!s.row())
    return {};
  return s.bytes(0);
}
void LocalStore::putDocument(const QString &key, const QByteArray &bytes) {
  if (bytes.size() > 8 * 1024 * 1024)
    throw std::runtime_error("本地配置超过 8 MiB");
  Statement s(d->db, "INSERT INTO app_documents(key,value) VALUES(?,?) ON "
                     "CONFLICT(key) DO UPDATE SET value=excluded.value");
  s.text(1, key);
  s.blob(2, bytes);
  s.row();
}
std::optional<QByteArray> LocalStore::secret(const QString &key) const {
  Statement s(d->db,
              "SELECT cipher FROM connection_secrets WHERE profile_id=?");
  s.text(1, key);
  if (!s.row())
    return {};
  return s.bytes(0);
}
void LocalStore::putSecret(const QString &key, const QByteArray &bytes) {
  if (bytes.size() > 65536)
    throw std::runtime_error("加密凭据超过上限");
  Statement s(d->db,
              "INSERT INTO connection_secrets(profile_id,cipher) VALUES(?,?) "
              "ON CONFLICT(profile_id) DO UPDATE SET cipher=excluded.cipher");
  s.text(1, key);
  s.blob(2, bytes);
  s.row();
}
void LocalStore::removeSecret(const QString &key) {
  Statement s(d->db, "DELETE FROM connection_secrets WHERE profile_id=?");
  s.text(1, key);
  s.row();
}
void LocalStore::retainSecrets(const QStringList &profiles) {
  Statement s(d->db, "SELECT profile_id FROM connection_secrets");
  const QSet<QString> retained(profiles.begin(),profiles.end());
  QStringList remove;
  while (s.row()) {
    auto id = QString::fromUtf8(
        reinterpret_cast<const char *>(sqlite3_column_text(s.s, 0)));
    if (!retained.contains(id))
      remove << id;
  }
  for (const auto &id : remove)
    removeSecret(id);
}
void LocalStore::transaction(const std::function<void()> &fn) {
  d->exec("BEGIN IMMEDIATE");
  try {
    fn();
    d->exec("COMMIT");
  } catch (...) {
    try {
      d->exec("ROLLBACK");
    } catch (...) {
    }
    throw;
  }
}
std::optional<QByteArray> localDocument(const QString &database,
                                        const QString &key,
                                        const QString &legacy) {
  LocalStore store(database);
  if (auto bytes = store.document(key))
    return bytes;
  if (legacy.isEmpty() || !QFileInfo::exists(legacy))
    return {};
  QFile file(legacy);
  if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
    throw std::runtime_error("无法读取旧配置");
  auto bytes = file.read(8 * 1024 * 1024 + 1);
  QJsonParseError error;
  auto json = QJsonDocument::fromJson(bytes, &error);
  if (bytes.size() > 8 * 1024 * 1024 ||
      error.error != QJsonParseError::NoError ||
      (!json.isObject() && !json.isArray()))
    throw std::runtime_error("旧配置损坏，未导入或覆盖");
  store.transaction([&] {
    if (!store.document(key))
      store.putDocument(key, bytes);
  });
  return store.document(key);
}
} // namespace quesail
