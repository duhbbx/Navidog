#include "sqlite_ssh_protocol.hpp"

#include <QDir>
#include <QFileInfo>
#include <sqlite3.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <memory>
#include <mutex>
#include <thread>

using namespace navidog::sqlite_worker;
namespace {
using Database = std::unique_ptr<sqlite3,decltype(&sqlite3_close)>;

struct Channel {
    std::mutex lock;
    std::condition_variable received;
    QJsonObject pending;
    std::atomic_int cancelled{0};
    std::atomic_bool closed{false};

    void read() {
        try {
            for (;;) {
                QByteArray message;
                for (int ch; (ch=std::getchar()) != EOF && ch != '\n';) {
                    if (message.size() >= maxRequestBytes) fail("SQLite worker 请求超过上限");
                    message += char(ch);
                }
                if (message.isEmpty() || std::feof(stdin)) break;
                const auto request = parse(message);
                const auto id = request.value("id").toInt();
                if (id < 1) fail("SQLite worker 请求 ID 无效");
                if (request.value("operation")=="cancel") {
                    cancelled.store(id);
                    continue;
                }
                {
                    std::lock_guard held(lock);
                    if (!pending.isEmpty()) fail("SQLite worker 同时只接受一个请求");
                    pending = request;
                }
                received.notify_one();
            }
        } catch (const std::exception &) {}
        closed=true;
        received.notify_one();
    }

    QJsonObject next() {
        std::unique_lock held(lock);
        received.wait(held,[&] { return closed || !pending.isEmpty(); });
        return std::exchange(pending,{});
    }
};

void send(QJsonObject response) {
    auto message = line(response);
    if (message.size()>maxReplyBytes)
        message = line({{"id",response.value("id")},{"error","SQLite worker 响应超过上限"}});
    if (std::fwrite(message.constData(),1,message.size(),stdout)!=size_t(message.size()) || std::fflush(stdout))
        std::exit(2);
}

void check(sqlite3 *db,int status) {
    if (status!=SQLITE_OK) fail(QString::fromUtf8(sqlite3_errmsg(db)));
}

Database open(const QJsonObject &request) {
    const auto path=request.value("path").toString();
    if (!QDir::isAbsolutePath(path) || path.contains(QChar(0))) fail("SQLite worker 需要远端绝对路径");
    const QFileInfo info(path);
    const auto resolved=info.canonicalFilePath();
    if (!info.isFile() || resolved.isEmpty()) fail("SQLite worker 数据库文件不存在");
    const auto root=qEnvironmentVariable("NAVIDOG_SQLITE_ROOT");
    if (!root.isEmpty()) {
        const auto canonicalRoot=QFileInfo(root).canonicalFilePath();
        const auto relative=QDir(canonicalRoot).relativeFilePath(resolved);
        if (canonicalRoot.isEmpty() || relative==".." || relative.startsWith("../") || QDir::isAbsolutePath(relative))
            fail("SQLite worker 数据库位于配置目录之外");
    }
    const int flags=request.value("readOnly").toBool(true) ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;
    sqlite3 *raw=nullptr;
    const auto status=sqlite3_open_v2(resolved.toUtf8().constData(),&raw,flags|SQLITE_OPEN_NOFOLLOW,nullptr);
    Database db(raw,&sqlite3_close);
    if (!db) fail("SQLite worker 文件打开失败");
    check(db.get(),status);
    sqlite3_busy_timeout(db.get(),1000);
    sqlite3_db_config(db.get(),SQLITE_DBCONFIG_DEFENSIVE,1,nullptr);
    sqlite3_db_config(db.get(),SQLITE_DBCONFIG_TRUSTED_SCHEMA,0,nullptr);
    sqlite3_db_config(db.get(),SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION,0,nullptr);
    sqlite3_limit(db.get(),SQLITE_LIMIT_COLUMN,maxColumnCount);
    check(db.get(),sqlite3_exec(db.get(),"PRAGMA foreign_keys=ON",nullptr,nullptr,nullptr));
    sqlite3_set_authorizer(db.get(),[](void *,int action,const char*,const char*,const char*,const char*) {
        return action==SQLITE_ATTACH || action==SQLITE_DETACH ? SQLITE_DENY : SQLITE_OK;
    },nullptr);
    return db;
}

QJsonObject query(sqlite3 *db,const QJsonObject &request,Channel &channel) {
    const auto text=request.value("sql").toString();
    if (text.contains(QChar(0))) fail("SQLite worker SQL 含空字符");
    const auto maxRows=request.value("maxRows").toInt();
    const auto maxBytes=request.value("maxBytes").toInt();
    const auto maxCell=request.value("maxCell").toInt();
    if (maxRows<1 || maxRows>100000 || maxBytes<128 || maxBytes>maxResultBytes || maxCell<1 || maxCell>1048576)
        fail("SQLite worker 查询缓存限制无效");
    const auto bytes=text.toUtf8();
    struct Progress {
        Channel &channel;
        int id;
        bool stopped() const { return channel.closed || channel.cancelled==id; }
    } progress{channel,request.value("id").toInt()};
    sqlite3_progress_handler(db,1000,[](void *state) { return int(static_cast<Progress*>(state)->stopped()); },&progress);
    struct Clear {
        sqlite3 *db;
        ~Clear(){sqlite3_progress_handler(db,0,nullptr,nullptr);}
    } clear{db};
    sqlite3_stmt *raw=nullptr;
    const char *tail=nullptr;
    const auto status=sqlite3_prepare_v2(db,bytes.constData(),bytes.size(),&raw,&tail);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,&sqlite3_finalize);
    if (progress.stopped()) return {{"cancelled",true}};
    check(db,status);
    if (!stmt) fail("SQLite worker SQL 没有可执行内容");
    if (tail && *tail) {
        sqlite3_stmt *extra=nullptr;
        const int trailing=sqlite3_prepare_v2(db,tail,-1,&extra,nullptr);
        const bool hasExtra=extra!=nullptr;
        sqlite3_finalize(extra);
        if (trailing!=SQLITE_OK || hasExtra) fail("SQLite worker 一次只接受一条语句");
    }
    const auto bound=request.value("parameters").toArray();
    if (sqlite3_bind_parameter_count(stmt.get())!=bound.size()) fail("SQLite worker 参数数量不匹配");
    for (int i=0;i<bound.size();++i) {
        const auto value=decode(bound[i]);
        const auto number=i+1;
        int boundStatus;
        if (!value.isValid()) boundStatus=sqlite3_bind_null(stmt.get(),number);
        else if (value.userType()==QMetaType::LongLong) boundStatus=sqlite3_bind_int64(stmt.get(),number,value.toLongLong());
        else if (value.userType()==QMetaType::Double) boundStatus=sqlite3_bind_double(stmt.get(),number,value.toDouble());
        else if (value.userType()==QMetaType::QByteArray) {
            const auto binary=value.toByteArray();
            boundStatus=sqlite3_bind_blob(stmt.get(),number,binary.constData(),binary.size(),SQLITE_TRANSIENT);
        } else {
            const auto utf8=value.toString().toUtf8();
            boundStatus=sqlite3_bind_text(stmt.get(),number,utf8.constData(),utf8.size(),SQLITE_TRANSIENT);
        }
        check(db,boundStatus);
    }
    QJsonArray columns,types,rows;
    const int columnCount=sqlite3_column_count(stmt.get());
    for (int c=0;c<columnCount;++c) {
        columns.append(QString::fromUtf8(sqlite3_column_name(stmt.get(),c)).left(512));
        types.append(QString::fromUtf8(sqlite3_column_decltype(stmt.get(),c)).left(128));
    }
    const auto baseline=sqlite3_total_changes64(db);
    auto remaining=maxBytes;
    bool truncated=false,clipped=false;
    int state=SQLITE_DONE;
    while (!progress.stopped() && (state=sqlite3_step(stmt.get()))==SQLITE_ROW) {
        if (rows.size()>=maxRows || remaining<64+columnCount*48) { truncated=true; break; }
        remaining-=64+columnCount*48;
        QJsonArray row;
        for (int c=0;c<columnCount;++c) {
            const auto type=sqlite3_column_type(stmt.get(),c);
            QVariant value;
            if (type==SQLITE_INTEGER) value=QVariant::fromValue<qlonglong>(sqlite3_column_int64(stmt.get(),c));
            else if (type==SQLITE_FLOAT) value=sqlite3_column_double(stmt.get(),c);
            else if (type==SQLITE_TEXT || type==SQLITE_BLOB) {
                const auto data=type==SQLITE_TEXT ? reinterpret_cast<const char *>(sqlite3_column_text(stmt.get(),c))
                                                  : static_cast<const char *>(sqlite3_column_blob(stmt.get(),c));
                const int available=sqlite3_column_bytes(stmt.get(),c);
                auto size=qMin(available,maxCell);
                clipped|=size<available;
                remaining-=size*(type==SQLITE_TEXT?2:1);
                if (remaining<0) { truncated=true; break; }
                if (type==SQLITE_TEXT) {
                    // Exclude a partial UTF-8 character at the copy boundary.
                    if (size<available && data) while (size>0 && (uchar(data[size])&0xc0)==0x80) --size;
                    value=QString::fromUtf8(data?data:"",size);
                } else value=QByteArray(data?data:"",size);
            }
            row.append(encode(value));
        }
        if (truncated) break;
        rows.append(row);
    }
    if (progress.stopped() || state==SQLITE_INTERRUPT) return {{"cancelled",true}};
    if (!truncated && state!=SQLITE_DONE) fail(QString::fromUtf8(sqlite3_errmsg(db)));
    return {{"columns",columns},{"types",types},{"rows",rows},{"truncated",truncated},{"cellTruncated",clipped},
            {"changed",QString::number(sqlite3_total_changes64(db)-baseline)}};
}
}

int main(int argc,char **argv) {
    if (argc!=2 || QByteArray(argv[1])!="--stdio-v1") return 2;
    Channel channel;
    std::thread reader([&] { channel.read(); });
    Database db(nullptr,&sqlite3_close);
    while (!channel.closed) {
        const auto request=channel.next();
        if (request.isEmpty()) break;
        QJsonObject response;
        try {
            if (request.value("operation")=="open" && !db) {
                db=open(request);
                response["version"]=QString::fromUtf8(sqlite3_libversion());
            } else if (request.value("operation")=="query" && db) response=query(db.get(),request,channel);
            else fail("SQLite worker 请求操作与会话状态不符");
        } catch (const std::exception &error) {
            response["error"]=QString::fromUtf8(error.what());
        }
        response["active"]=db && sqlite3_get_autocommit(db.get())==0;
        response["id"]=request.value("id");
        if (!channel.closed) send(std::move(response));
    }
    reader.join();
    return 0;
}
