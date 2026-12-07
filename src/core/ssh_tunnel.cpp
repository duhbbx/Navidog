#include "quesail/brand_compatibility.hpp"
#include "quesail/ssh_session.hpp"
#include "../drivers/sqlite_ssh_protocol.hpp"
#include <QDeadlineTimer>
#include <utility>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <cstring>
#include <limits>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QElapsedTimer>
#include <QSaveFile>
#include <QSettings>
#include <QtEndian>
#include <QTemporaryFile>
#include <QUuid>
#include <mutex>
#include <thread>
#include <vector>
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#endif
#ifdef QUESAIL_HAS_SSH
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif
#include <libssh2.h>
#include <libssh2_sftp.h>
#endif
namespace quesail {
SshHostKeyError::SshHostKeyError(QString key,QString hash,bool changed):std::runtime_error(changed?"SSH 主机密钥与已保存的密钥不一致，请核实服务器身份":"SSH 主机密钥尚未信任，请核对指纹"),publicKey(std::move(key)),fingerprint(std::move(hash)),mismatch(changed){}
namespace {
[[noreturn]] void fail(const QString& error){throw std::runtime_error(error.toStdString());}

QList<QByteArray> publicKeyFields(const QByteArray &input) {
    const auto key = input.trimmed();
    if (key.isEmpty() || key.size() > 16384 || key.contains('\n') || key.contains('\r') || key.contains('\0'))
        return {};
    auto fields = key.simplified().split(' ');
    if (fields.size() < 2) return {};
    const auto &type = fields[0];
    if (type != "ssh-ed25519" && type != "ssh-rsa" && type != "ecdsa-sha2-nistp256" &&
        type != "ecdsa-sha2-nistp384" && type != "ecdsa-sha2-nistp521") return {};
    const auto blob = QByteArray::fromBase64(fields[1]);
    if (blob.size() < 4 + type.size() || blob.toBase64() != fields[1]) return {};
    const auto length = qFromBigEndian<quint32>(blob.constData());
    if (length != quint32(type.size()) || blob.mid(4, length) != type) return {};
    return {type, fields[1], blob};
}
}

QString sshPublicKeyFingerprint(const QByteArray &key) {
    const auto fields = publicKeyFields(key);
    if (fields.isEmpty()) return {};
    return "SHA256:" + QString::fromLatin1(QCryptographicHash::hash(fields[2], QCryptographicHash::Sha256)
                                             .toBase64(QByteArray::OmitTrailingEquals));
}

namespace {
QString keychainEntry(const QString &privateKey) {
    if (privateKey.isEmpty()) return {};
    QFile publicFile(privateKey + ".pub");
    if (!publicFile.open(QIODevice::ReadOnly) || publicFile.size() > 16384) return {};
    return sshPublicKeyFingerprint(publicFile.read(16385));
}

#ifdef Q_OS_MACOS
CFMutableDictionaryRef keychainQuery(const QString &fingerprint, bool previous = false) {
    auto query = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    const auto account = fingerprint.toCFString();
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    if (previous) {
        const auto service = (quesail::previousProductName() + " SSH key passphrase").toCFString();
        CFDictionarySetValue(query, kSecAttrService, service);
        CFRelease(service);
    } else {
        CFDictionarySetValue(query, kSecAttrService, CFSTR("Quesail SSH key passphrase"));
    }
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    return query;
}
#endif

QByteArray sshKeychainPassphrase(const QString &privateKey) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    if (fingerprint.isEmpty() || !QSettings().value("ssh/keychain/" + fingerprint).toBool()) return {};
    CFTypeRef value = nullptr;
    const auto lookup = [&](bool previous) {
        auto query = keychainQuery(fingerprint, previous);
        CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        const auto status = SecItemCopyMatching(query, &value);
        CFRelease(query);
        return status;
    };
    auto status = lookup(false);
    if (status == errSecItemNotFound) status = lookup(true);
    if (status != errSecSuccess) fail("无法读取钥匙串中的私钥密码。请在密钥管理中重新保存或清除。");
    const auto result = QByteArray::fromCFData(static_cast<CFDataRef>(value));
    CFRelease(value);
    return result;
#else
    Q_UNUSED(privateKey);
    return {};
#endif
}
}

bool hasSshKeychainPassphrase(const QString &privateKey) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    return !fingerprint.isEmpty() && QSettings().value("ssh/keychain/" + fingerprint).toBool();
#else
    Q_UNUSED(privateKey);
    return false;
#endif
}

void setSshKeychainPassphrase(const QString &privateKey, const QString &passphrase) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    if (fingerprint.isEmpty()) fail("找不到有效的公钥指纹");
    auto query = keychainQuery(fingerprint);
    OSStatus status;
    if (passphrase.isEmpty()) {
        status = SecItemDelete(query);
        if (status == errSecSuccess || status == errSecItemNotFound) {
            const auto previous = keychainQuery(fingerprint, true);
            status = SecItemDelete(previous);
            CFRelease(previous);
            if (status == errSecItemNotFound) status = errSecSuccess;
        }
    } else {
        auto secret = passphrase.toUtf8();
        const auto data = secret.toCFData();
        const void *keys[] = {kSecValueData};
        const void *values[] = {data};
        const auto update = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                &kCFTypeDictionaryValueCallBacks);
        status = SecItemUpdate(query, update);
        if (status == errSecItemNotFound) {
            CFDictionarySetValue(query, kSecValueData, data);
            status = SecItemAdd(query, nullptr);
        }
        CFRelease(update);
        CFRelease(data);
        secret.fill('\0');
    }
    CFRelease(query);
    if (status != errSecSuccess) fail(QString("无法更新钥匙串中的私钥密码（%1）").arg(status));
    QSettings().setValue("ssh/keychain/" + fingerprint, !passphrase.isEmpty());
#else
    Q_UNUSED(privateKey);
    Q_UNUSED(passphrase);
    fail("此平台未配置系统密钥密码存储");
#endif
}

namespace {
#ifdef QUESAIL_HAS_SSH
using Socket=libssh2_socket_t;
#ifdef Q_OS_WIN
constexpr Socket invalid=INVALID_SOCKET;
void closeSocket(Socket s){if(s!=invalid)closesocket(s);}int socketError(){return WSAGetLastError();}bool again(int error){return error==WSAEWOULDBLOCK || error==WSAEINPROGRESS;}void nonblocking(Socket s){u_long yes=1;if(ioctlsocket(s,FIONBIO,&yes))fail("无法设置 SSH 非阻塞套接字");}
void shutdownSocket(Socket s){if(s!=invalid)shutdown(s,SD_BOTH);}
#else
constexpr Socket invalid=-1;
void closeSocket(Socket s){if(s!=invalid)::close(s);}int socketError(){return errno;}bool again(int error){return error==EAGAIN || error==EWOULDBLOCK || error==EINPROGRESS;}void nonblocking(Socket s){
#ifdef SO_NOSIGPIPE
int yes=1;setsockopt(s,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
#endif
auto flags=fcntl(s,F_GETFL,0);if(flags<0 || fcntl(s,F_SETFL,flags|O_NONBLOCK))fail("无法设置 SSH 非阻塞套接字");}
void shutdownSocket(Socket s){if(s!=invalid)shutdown(s,SHUT_RDWR);}
#endif
bool selectable(Socket s){
#ifdef Q_OS_WIN
    return s!=invalid;
#else
    return s>=0 && s<FD_SETSIZE;
#endif
}
struct OwnedSocket {Socket value=invalid;~OwnedSocket(){closeSocket(value);}OwnedSocket()=default;explicit OwnedSocket(Socket fd):value(fd){}OwnedSocket(const OwnedSocket&)=delete;OwnedSocket& operator=(const OwnedSocket&)=delete;Socket release(){auto s=value;value=invalid;return s;}};
QString lastError(LIBSSH2_SESSION* session){char* text=nullptr;int length=0;libssh2_session_last_error(session,&text,&length,0);return text?QString::fromUtf8(text,length):QString("SSH 请求失败");}
Socket connectSocket(const QString& name,int port,int seconds){QList<QHostAddress> addresses;QHostAddress literal;if(literal.setAddress(name))addresses<<literal;else addresses=QHostInfo::fromName(name).addresses();if(addresses.isEmpty())fail("无法解析 SSH 主机");QElapsedTimer elapsed;elapsed.start();
    for(auto address:addresses){auto family=address.protocol()==QAbstractSocket::IPv6Protocol?AF_INET6:AF_INET;OwnedSocket socket(::socket(family,SOCK_STREAM,0));if(!selectable(socket.value))continue;nonblocking(socket.value);sockaddr_storage target{};int size=0;if(family==AF_INET6){auto* value=reinterpret_cast<sockaddr_in6*>(&target);value->sin6_family=AF_INET6;value->sin6_port=htons(port);auto bytes=address.toIPv6Address();memcpy(&value->sin6_addr,bytes.c,16);if(!address.scopeId().isEmpty())value->sin6_scope_id=QNetworkInterface::interfaceIndexFromName(address.scopeId());size=sizeof(sockaddr_in6);}else{auto* value=reinterpret_cast<sockaddr_in*>(&target);value->sin_family=AF_INET;value->sin_port=htons(port);value->sin_addr.s_addr=htonl(address.toIPv4Address());size=sizeof(sockaddr_in);}
        int rc=::connect(socket.value,reinterpret_cast<sockaddr*>(&target),size);if(rc && !again(socketError()))continue;if(rc){int remaining=seconds*1000-int(elapsed.elapsed());if(remaining<=0)break;fd_set writable;FD_ZERO(&writable);FD_SET(socket.value,&writable);timeval timeout{remaining/1000,(remaining%1000)*1000};if(select(int(socket.value)+1,nullptr,&writable,nullptr,&timeout)<=0)continue;int error=0;
#ifdef Q_OS_WIN
            int len=sizeof(error);getsockopt(socket.value,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&error),&len);
#else
            socklen_t len=sizeof(error);getsockopt(socket.value,SOL_SOCKET,SO_ERROR,&error,&len);
#endif
            if(error)continue;}
        return socket.release();
    }fail("SSH TCP 连接失败或超时");
}
QString keyType(int type){switch(type){case LIBSSH2_HOSTKEY_TYPE_RSA:return "ssh-rsa";case LIBSSH2_HOSTKEY_TYPE_DSS:return "ssh-dss";case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:return "ecdsa-sha2-nistp256";case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:return "ecdsa-sha2-nistp384";case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:return "ecdsa-sha2-nistp521";case LIBSSH2_HOSTKEY_TYPE_ED25519:return "ssh-ed25519";default:fail("不支持该 SSH 主机密钥类型");}}
int knownKeyType(int type){switch(type){case LIBSSH2_HOSTKEY_TYPE_RSA:return LIBSSH2_KNOWNHOST_KEY_SSHRSA;case LIBSSH2_HOSTKEY_TYPE_DSS:return LIBSSH2_KNOWNHOST_KEY_SSHDSS;case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:return LIBSSH2_KNOWNHOST_KEY_ECDSA_256;case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:return LIBSSH2_KNOWNHOST_KEY_ECDSA_384;case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:return LIBSSH2_KNOWNHOST_KEY_ECDSA_521;default:return LIBSSH2_KNOWNHOST_KEY_ED25519;}}
void verifyHostKey(LIBSSH2_SESSION *session,const ConnectionProfile &p) {
    size_t length=0;
    int type=0;
    const auto *key=libssh2_session_hostkey(session,&length,&type);
    if (!key || !length) fail("SSH 服务器没有提供主机密钥");
    const QByteArray raw(key,length);
    const auto publicKey=keyType(type)+" "+QString::fromLatin1(raw.toBase64());
    const auto fingerprint="SHA256:"+QString::fromLatin1(
        QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toBase64(QByteArray::OmitTrailingEquals));
    if (!p.ssh.hostKey.isEmpty()) {
        if (p.ssh.hostKey!=publicKey) throw SshHostKeyError(publicKey,fingerprint,true);
        return;
    }
    std::unique_ptr<LIBSSH2_KNOWNHOSTS,decltype(&libssh2_knownhost_free)>
        hosts(libssh2_knownhost_init(session),&libssh2_knownhost_free);
    if (!hosts) fail("无法创建 SSH 主机密钥校验器");
    const auto file=p.ssh.knownHostsFile.isEmpty() ? QDir::home().filePath(".ssh/known_hosts") : p.ssh.knownHostsFile;
    if (QFileInfo::exists(file))
        libssh2_knownhost_readfile(hosts.get(),QFile::encodeName(file).constData(),LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    libssh2_knownhost *match=nullptr;
    const auto name=p.ssh.host.toUtf8();
    const int flags=LIBSSH2_KNOWNHOST_TYPE_PLAIN|LIBSSH2_KNOWNHOST_KEYENC_RAW|knownKeyType(type);
    const int status=libssh2_knownhost_checkp(hosts.get(),name.constData(),p.ssh.port,key,length,flags,&match);
    if (status!=LIBSSH2_KNOWNHOST_CHECK_MATCH)
        throw SshHostKeyError(publicKey,fingerprint,status==LIBSSH2_KNOWNHOST_CHECK_MISMATCH);
}

void authenticate(LIBSSH2_SESSION *session,const ConnectionProfile &p) {
    const auto user=p.ssh.user.toUtf8();
    const auto mode=p.ssh.authentication;
    if (mode==SshAuthentication::PublicKey || mode==SshAuthentication::PasswordAndKey) {
        const auto file=QFile::encodeName(p.ssh.keyFile);
        auto phrase=p.ssh.passphrase.toUtf8();
        if (phrase.isEmpty()) phrase = sshKeychainPassphrase(p.ssh.keyFile);
        const int rc=libssh2_userauth_publickey_fromfile_ex(session,user.constData(),user.size(),nullptr,
                file.constData(),phrase.isEmpty()?nullptr:phrase.constData());
        phrase.fill('\0');
        if (rc && (mode!=SshAuthentication::PasswordAndKey || libssh2_userauth_authenticated(session)))
            fail("SSH 公钥验证失败："+lastError(session));
    }
    if ((mode==SshAuthentication::Password || mode==SshAuthentication::PasswordAndKey) &&
        !libssh2_userauth_authenticated(session)) {
        auto password=p.ssh.password.toUtf8();
        const int rc=libssh2_userauth_password_ex(session,user.constData(),user.size(),password.constData(),
                                                 password.size(),nullptr);
        password.fill('\0');
        if (rc) fail("SSH 密码验证失败："+lastError(session));
    }
    if (mode==SshAuthentication::Agent) {
        struct Release {
            void operator()(LIBSSH2_AGENT *agent) const {
                libssh2_agent_disconnect(agent);
                libssh2_agent_free(agent);
            }
        };
        std::unique_ptr<LIBSSH2_AGENT,Release> agent(libssh2_agent_init(session));
        if (!agent) fail("无法打开 SSH Agent");
        if (libssh2_agent_connect(agent.get()) || libssh2_agent_list_identities(agent.get()))
            fail("无法读取 SSH Agent 密钥");
        libssh2_agent_publickey *previous=nullptr,*key=nullptr;
        while (libssh2_agent_get_identity(agent.get(),&key,previous)==0) {
            if (libssh2_agent_userauth(agent.get(),user.constData(),key)==0) break;
            previous=key;
        }
    }
    if (!libssh2_userauth_authenticated(session)) fail("SSH 身份验证没有完成");
}

void ensureSshInitialized() {
    static std::once_flag init;
    std::call_once(init,[] {
#ifdef Q_OS_WIN
        WSADATA data;
        if (WSAStartup(MAKEWORD(2,2),&data)) fail("无法初始化 Windows 网络");
#endif
        if (libssh2_init(0)) fail("无法初始化 libssh2");
    });
}

void startSsh(const ConnectionProfile &p,Socket &socket,LIBSSH2_SESSION *&session, Socket routed = invalid) {
    socket=routed;
    ensureSshInitialized();
    const auto options=effectiveSshSessionOptions(p);
    if (socket==invalid) socket=connectSocket(p.ssh.host,p.ssh.port,options.connectTimeout);
    session=libssh2_session_init();
    if (!session) fail("无法创建 SSH 会话");
    if (options.compression && libssh2_session_flag(session,LIBSSH2_FLAG_COMPRESS,1)) fail("SSH 无法启用传输压缩");
    libssh2_session_set_timeout(session,options.connectTimeout*1000L);
    libssh2_session_set_blocking(session,1);
    if (libssh2_session_handshake(session,socket)) fail("SSH 握手失败："+lastError(session));
    verifyHostKey(session,p);
    authenticate(session,p);
    libssh2_keepalive_config(session,1,options.keepAliveSeconds);
    libssh2_session_set_timeout(session,options.operationTimeout*1000L);
}

class JumpRoute {
    std::vector<std::unique_ptr<SshTunnel>> hops_;
public:
    ~JumpRoute() { while (!hops_.empty()) hops_.pop_back(); }
    void connect(const ConnectionProfile &, Socket &, LIBSSH2_SESSION *&, const Cancellation & = {},
                 const std::function<void(int)> & = {});
};

class Session final : public SshSession {
    JumpRoute route_;
    OwnedSocket socket_;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *shell_ = nullptr;
    LIBSSH2_SFTP *sftp_ = nullptr;
    QByteArray queuedInput_, currentWrite_;
    int writeOffset_ = 0;
    int columns_ = 0, rows_ = 0;
    bool shellFinished_ = false;

    static QByteArray pathBytes(const QString &path) {
        if (path.isEmpty() || path.contains(QChar(0))) fail("请输入有效的远程路径");
        return path.toUtf8();
    }

    void release() {
        shutdownSocket(socket_.value);
        if (!session_) return;
        libssh2_session_set_blocking(session_, 1);
        if (shell_) libssh2_channel_free(shell_);
        if (sftp_) libssh2_sftp_shutdown(sftp_);
        libssh2_session_free(std::exchange(session_, nullptr));
    }

    void checked(int result, const QString &operation) {
        if (result < 0) fail(operation + "：" + lastError(session_));
    }

    void prepareSftp() {
        if (sftp_) return;
        sftp_ = libssh2_sftp_init(session_);
        if (!sftp_) fail("无法打开 SFTP：" + lastError(session_));
    }

    using File = std::unique_ptr<LIBSSH2_SFTP_HANDLE, decltype(&libssh2_sftp_close_handle)>;
    File openFile(const QByteArray &path, unsigned long flags, int type = LIBSSH2_SFTP_OPENFILE) {
        prepareSftp();
        auto *file = libssh2_sftp_open_ex(sftp_, path.constData(), path.size(), flags, 0600, type);
        if (!file) fail("无法打开远程路径：" + lastError(session_));
        return File(file, &libssh2_sftp_close_handle);
    }

    static void checkCancelled(const Cancellation &cancel) {
        if (cancel && cancel->load()) fail("传输已取消");
    }

    void unlink(const QByteArray &path) {
        checked(libssh2_sftp_unlink_ex(sftp_, path.constData(), path.size()), "无法删除远程文件");
    }

    std::optional<LIBSSH2_SFTP_ATTRIBUTES> attributes(const QByteArray &path) {
        prepareSftp();
        LIBSSH2_SFTP_ATTRIBUTES result{};
        const int status = libssh2_sftp_stat_ex(sftp_, path.constData(), path.size(), LIBSSH2_SFTP_LSTAT, &result);
        if (status == LIBSSH2_ERROR_SFTP_PROTOCOL && libssh2_sftp_last_error(sftp_) == LIBSSH2_FX_NO_SUCH_FILE)
            return std::nullopt;
        checked(status, "无法读取远程文件属性");
        return result;
    }

    static bool regularFile(const LIBSSH2_SFTP_ATTRIBUTES &attrs) {
        return (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && LIBSSH2_SFTP_S_ISREG(attrs.permissions);
    }

    static QJsonArray fileVersion(const LIBSSH2_SFTP_ATTRIBUTES &attrs) {
        if (!regularFile(attrs) || !(attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) ||
            !(attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) || attrs.filesize > std::numeric_limits<qint64>::max())
            fail("无法确认远程文件的类型、大小或修改时间");
        return {QString::number(attrs.filesize), QString::number(attrs.mtime)};
    }

    LIBSSH2_SFTP_ATTRIBUTES handleAttributes(const File &file) {
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        checked(libssh2_sftp_fstat(file.get(), &attrs), "无法读取远程文件属性");
        return attrs;
    }

    void writeRemote(const File &file, const char *data, qint64 size, const Cancellation &cancel = {}) {
        while (size > 0) {
            checkCancelled(cancel);
            const auto written = libssh2_sftp_write(file.get(), data, size);
            if (written <= 0) fail("无法写入远程文件：" + lastError(session_));
            data += written;
            size -= written;
        }
    }

    QByteArray readRemote(const File &file, qint64 size) {
        QByteArray data(int(size), Qt::Uninitialized);
        for (qint64 offset = 0; offset < size;) {
            const auto count = libssh2_sftp_read(file.get(), data.data() + offset, size - offset);
            checked(int(count), "无法读取远程文件");
            if (!count) fail("远程文件在读取过程中发生变化");
            offset += count;
        }
        return data;
    }

    static QJsonArray localVersion(const QString &path) {
        const QFileInfo info(path);
        if (info.isSymLink() || (info.exists() && !info.isFile())) fail("本地路径被目录或符号链接占用");
        if (!info.exists()) return {};
        return {QString::number(info.size()), QString::number(info.lastModified().toMSecsSinceEpoch())};
    }

    void positionTransfer(const File &remote, QFile &local, qint64 offset, const Cancellation &cancel) {
        // Compare the existing prefix before reusing any bytes. Stream the check to bound memory.
        char buffer[65536];
        for (qint64 checkedBytes = 0; checkedBytes < offset;) {
            checkCancelled(cancel);
            const auto count = libssh2_sftp_read(remote.get(), buffer, qMin(qint64(sizeof(buffer)), offset - checkedBytes));
            checked(int(count), "无法核对续传数据");
            if (!count || local.read(count) != QByteArray::fromRawData(buffer, int(count)))
                fail("已传输字节与源文件不一致。请选择重新传输。");
            checkedBytes += count;
        }
        if (!local.seek(offset)) fail(local.errorString());
        libssh2_sftp_seek64(remote.get(), offset);
    }

    QByteArray transferIdentity_;

public:
    explicit Session(const ConnectionProfile &profile, const Cancellation &cancel,
                     const std::function<void(int)> &connecting) {
        try {
            route_.connect(profile, socket_.value, session_, cancel, connecting);
            size_t keyLength = 0;
            const auto *key = libssh2_session_hostkey(session_, &keyLength, nullptr);
            QJsonArray route;
            for (const auto &hop : profile.sshJumps) route.append(QJsonArray{hop.host, hop.port, hop.user, hop.hostKey});
            route.append(QJsonArray{profile.ssh.host, profile.ssh.port, profile.ssh.user,
                                  QString::fromLatin1(QByteArray(key, int(keyLength)).toBase64())});
            transferIdentity_ = QJsonDocument(QJsonArray{profile.id, route}).toJson(QJsonDocument::Compact);
        } catch (...) {
            release();
            throw;
        }
    }

    ~Session() override { release(); }

    QString serverBanner() const override {
        const auto *banner = libssh2_session_banner_get(session_);
        return banner ? QString::fromLatin1(banner).trimmed() : QString{};
    }

    void openShell(int columns, int rows, const QString &startupCommand) override {
        if (shell_) fail("SSH 终端已打开");
        shell_ = libssh2_channel_open_session(session_);
        if (!shell_) fail("无法打开 SSH 终端：" + lastError(session_));
        checked(libssh2_channel_handle_extended_data2(shell_, LIBSSH2_CHANNEL_EXTENDED_DATA_MERGE),
                "无法合并终端输出");
        constexpr char terminal[] = "xterm-256color";
        // RFC 4254 VERASE followed by the TTY_OP_END opcode.
        constexpr char modes[] = {3, 0, 0, 0, 127, 0};
        checked(libssh2_channel_request_pty_ex(shell_, terminal, sizeof(terminal) - 1,
                modes, sizeof(modes), qMax(1, columns), qMax(1, rows), 0, 0),
                "服务器未分配 SSH 伪终端");
        if (startupCommand.trimmed().isEmpty()) checked(libssh2_channel_shell(shell_), "无法启动远程 Shell");
        else {
            if (startupCommand.size()>maxSshStartupCommand || startupCommand.contains(QChar(0)))
                fail("SSH 登录后命令无效或超过 4096 字符");
            const auto command = startupCommand.toUtf8() + "\nexec \"${SHELL:-/bin/sh}\" -i";
            checked(libssh2_channel_process_startup(shell_, "exec", 4, command.constData(), command.size()),
                    "无法执行 SSH 登录后命令");
        }
        libssh2_session_set_blocking(session_, 0);
    }

    void keepAlive() override {
        int next=0;
        const auto result=libssh2_keepalive_send(session_, &next);
        if (result!=LIBSSH2_ERROR_EAGAIN) checked(result,"SSH 会话已断开");
    }

    void resizeShell(int columns, int rows) override {
        columns_ = qMax(1, columns);
        rows_ = qMax(1, rows);
    }

    void sendShell(QByteArray bytes) override {
        if (shellFinished_) return;
        constexpr int maxPending = 1024 * 1024;
        if (bytes.size() > maxPending - queuedInput_.size() - currentWrite_.size())
            fail("终端发送缓冲区已满");
        queuedInput_.append(bytes);
    }

    SshShellOutput pollShell() override {
        SshShellOutput output;
        if (!shell_ || shellFinished_) {
            output.finished = true;
            return output;
        }
        keepAlive();
        if (columns_ > 0) {
            const auto result = libssh2_channel_request_pty_size(shell_, columns_, rows_);
            if (result != LIBSSH2_ERROR_EAGAIN) columns_ = 0;
        }
        if (currentWrite_.isEmpty() && !queuedInput_.isEmpty()) {
            currentWrite_ = queuedInput_.left(32768);
            queuedInput_.remove(0, currentWrite_.size());
            writeOffset_ = 0;
        }
        if (!currentWrite_.isEmpty() && !libssh2_channel_eof(shell_)) {
            const auto count = libssh2_channel_write(shell_, currentWrite_.constData() + writeOffset_,
                                                     currentWrite_.size() - writeOffset_);
            if (count > 0) {
                writeOffset_ += static_cast<int>(count);
                if (writeOffset_ == currentWrite_.size()) currentWrite_.clear();
            } else if (count != LIBSSH2_ERROR_EAGAIN) {
                checked(static_cast<int>(count), "无法发送终端输入");
            }
        }
        char buffer[16384];
        for (int i = 0; i < 4; ++i) {
            const auto count = libssh2_channel_read(shell_, buffer, sizeof(buffer));
            if (count > 0) {
                output.bytes.append(buffer, static_cast<int>(count));
                continue;
            }
            if (count != LIBSSH2_ERROR_EAGAIN) checked(static_cast<int>(count), "无法读取终端输出");
            if (!libssh2_channel_eof(shell_)) break;
            const auto status = libssh2_channel_wait_closed(shell_);
            if (status == LIBSSH2_ERROR_EAGAIN) break;
            output.exitStatus = libssh2_channel_get_exit_status(shell_);
            output.finished = shellFinished_ = true;
            break;
        }
        return output;
    }

    SftpDirectory list(const QString &path) override {
        prepareSftp();
        const auto source = pathBytes(path);
        QByteArray resolved(32768, Qt::Uninitialized);
        const auto size = libssh2_sftp_symlink_ex(sftp_, source.constData(), source.size(),
            resolved.data(), resolved.size(), LIBSSH2_SFTP_REALPATH);
        checked(size, "无法解析远程目录");
        resolved.resize(size);
        auto file = openFile(resolved, 0, LIBSSH2_SFTP_OPENDIR);
        SftpDirectory result;
        result.path = QString::fromUtf8(resolved);
        char name[4096];
        for (int i = 0; i <= 10000; ++i) {
            LIBSSH2_SFTP_ATTRIBUTES attributes{};
            const auto count = libssh2_sftp_readdir_ex(file.get(), name, sizeof(name), nullptr, 0, &attributes);
            checked(count, "无法列出远程目录");
            if (count == 0) break;
            const QByteArray raw(name, count);
            const auto label = QString::fromUtf8(raw);
            if (label == "." || label == ".." || label.contains('/') || label.contains(QChar(0)) ||
                label.toUtf8() != raw) continue;
            if (i == 10000) { result.truncated = true; break; }
            SftpEntry entry;
            entry.name = label;
            if (attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
                entry.directory = LIBSSH2_SFTP_S_ISDIR(attributes.permissions);
                entry.symlink = LIBSSH2_SFTP_S_ISLNK(attributes.permissions);
                entry.permissions = int(attributes.permissions & 07777);
            }
            if ((attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) && attributes.filesize <= std::numeric_limits<qint64>::max())
                entry.size = static_cast<qint64>(attributes.filesize);
            if (attributes.flags & LIBSSH2_SFTP_ATTR_ACMODTIME)
                entry.modified = QDateTime::fromSecsSinceEpoch(attributes.mtime);
            result.entries << entry;
        }
        return result;
    }

    void mkdir(const QString &path) override {
        prepareSftp();
        const auto remote = pathBytes(path);
        checked(libssh2_sftp_mkdir_ex(sftp_, remote.constData(), remote.size(), 0755), "无法创建远程目录");
    }
    void rename(const QString &path, const QString &destination) override {
        prepareSftp();
        const auto source = pathBytes(path), target = pathBytes(destination);
        checked(libssh2_sftp_rename_ex(sftp_, source.constData(), source.size(), target.constData(),
                                      target.size(), 0), "无法重命名远程项目");
    }
    void remove(const QString &path, bool directory) override {
        prepareSftp();
        const auto remote = pathBytes(path);
        if (directory)
            checked(libssh2_sftp_rmdir_ex(sftp_, remote.constData(), remote.size()), "无法删除远程目录");
        else
            unlink(remote);
    }

    void setPermissions(const QString &path, int expected, int permissions) override {
        const auto remote = pathBytes(path);
        const auto before = attributes(remote);
        if (!before || !(before->flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ||
            (!LIBSSH2_SFTP_S_ISDIR(before->permissions) && !regularFile(*before)) ||
            int(before->permissions & 07777) != expected)
            fail("权限或文件类型已变化，请刷新后再修改");
        LIBSSH2_SFTP_ATTRIBUTES update{};
        update.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
        update.permissions = (expected & 07000) | (permissions & 0777);
        checked(libssh2_sftp_stat_ex(sftp_, remote.constData(), remote.size(), LIBSSH2_SFTP_SETSTAT, &update),
                "无法修改远程权限");
    }

    SftpFileSnapshot readFile(const QString &path) override {
        const auto remote = pathBytes(path);
        const auto before = attributes(remote);
        if (!before) fail("远程文件不存在");
        const auto version = fileVersion(*before);
        if (before->filesize > 2 * 1024 * 1024) fail("只能打开不超过 2 MiB 的远程文件");
        auto file = openFile(remote, LIBSSH2_FXF_READ);
        auto contents = readRemote(file, qint64(before->filesize));
        if (fileVersion(handleAttributes(file)) != version) fail("远程文件在读取过程中发生变化");
        return {std::move(contents), qint64(before->mtime), int(before->permissions & 07777)};
    }

    std::optional<SftpFileSnapshot> saveFile(const QString &remote, const QByteArray &contents,
                                            const std::optional<SftpFileSnapshot> &expected,
                                            SftpFileSnapshot *savedVersion) override {
        if (contents.size() > 2 * 1024 * 1024) fail("只能保存不超过 2 MiB 的远程文件");
        const auto destination = pathBytes(remote);
        const auto temporary = remote.left(remote.lastIndexOf('/') + 1) +
            ".quesail-edit-" + QUuid::createUuid().toString(QUuid::Id128);
        const auto temporaryBytes = pathBytes(temporary);
        const auto before = attributes(destination);
        if (bool(before) != bool(expected))
            fail(expected ? "原文件已删除。请另存远程文件。" : "远程目标已存在，请选择另一个文件名");
        if (before && (!regularFile(*before) || (before->permissions & 07000)))
            fail("请选择没有特殊权限位的普通文件进行编辑");
        auto file = openFile(temporaryBytes, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL);
        try {
            writeRemote(file, contents.constData(), contents.size());
            if (expected) {
                LIBSSH2_SFTP_ATTRIBUTES mode{};
                mode.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
                mode.permissions = expected->permissions & 0777;
                const auto staged = handleAttributes(file);
                if ((before->flags & LIBSSH2_SFTP_ATTR_UIDGID) &&
                    (before->uid != staged.uid || before->gid != staged.gid)) {
                    mode.flags |= LIBSSH2_SFTP_ATTR_UIDGID;
                    mode.uid = before->uid;
                    mode.gid = before->gid;
                }
                checked(libssh2_sftp_fsetstat(file.get(), &mode), "无法保留远程文件权限");
            }
            const auto staged = handleAttributes(file);
            fileVersion(staged);
            checked(libssh2_sftp_close_handle(file.release()), "无法完成远程编辑写入");
            const auto current = attributes(destination);
            if (current) {
                if (!expected) fail("远程目标已存在，请选择另一个文件名");
                auto latest = readFile(remote);
                if (latest.content != expected->content || latest.modified != expected->modified ||
                    latest.permissions != expected->permissions) {
                    unlink(temporaryBytes);
                    return latest;
                }
#if LIBSSH2_VERSION_NUM >= 0x010b01
                checked(libssh2_sftp_posix_rename_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size(),
                            destination.constData(), destination.size()), "服务端无法原子替换远程文件");
#else
                fail("当前 libssh2 版本不支持原子替换。请另存远程文件。");
#endif
            } else {
                if (expected) fail("原文件已删除。请另存远程文件。");
                rename(temporary, remote);
            }
            if (savedVersion) *savedVersion = {contents, qint64(staged.mtime), int(staged.permissions & 07777)};
        } catch (...) {
            file.reset();
            libssh2_sftp_unlink_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size());
            throw;
        }
        return std::nullopt;
    }

    bool authorizePublicKey(const QByteArray &publicKey) override {
        const auto fields = publicKeyFields(publicKey);
        if (fields.isEmpty()) fail("不支持此 OpenSSH 公钥");
        const auto home = list(".").path;
        const auto sshDir = home.endsWith('/') ? home + ".ssh" : home + "/.ssh";
        const auto sshDirBytes = pathBytes(sshDir);
        auto directory = attributes(sshDirBytes);
        if (!directory) {
            checked(libssh2_sftp_mkdir_ex(sftp_, sshDirBytes.constData(), sshDirBytes.size(), 0700),
                    "无法创建远程 .ssh 目录");
            directory = attributes(sshDirBytes);
        }
        if (!directory || !(directory->flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ||
            !LIBSSH2_SFTP_S_ISDIR(directory->permissions) || (directory->permissions & 0022))
            fail("远程 .ssh 目录的类型或权限不适合写入公钥");
        const auto path = sshDir + "/authorized_keys";
        std::optional<SftpFileSnapshot> before;
        if (attributes(pathBytes(path))) {
            before = readFile(path);
            if (before->permissions & 0022) fail("请先修正远程 authorized_keys 的权限");
            for (const auto &line : before->content.split('\n')) {
                const auto text = line.simplified();
                if (text.isEmpty() || text.startsWith('#')) continue;
                // Also preserve restrictions on keys already present with authorized_keys options.
                const auto tokens = text.split(' ');
                for (int index = 1; index < tokens.size(); ++index)
                    if (tokens[index - 1] == fields[0] && tokens[index] == fields[1]) return false;
            }
        }
        auto updated = before ? before->content : QByteArray{};
        if (!updated.isEmpty() && !updated.endsWith('\n')) updated.append('\n');
        updated += fields[0] + ' ' + fields[1] + " Quesail\n";
        if (saveFile(path, updated, before, nullptr)) fail("authorized_keys 已被其他会话修改。请检查后重试。");
        return true;
    }

    void transferFile(bool uploading, const QString &local, const QString &remote, bool overwrite,
                      const QString &checkpointDirectory, bool restart,
                      const Cancellation &cancel, const SftpProgress &progress) override {
        checkCancelled(cancel);
        const QDir checkpoints(checkpointDirectory);
        if (!QDir().mkpath(checkpoints.absolutePath()) || QFileInfo(checkpoints.absolutePath()).isSymLink() ||
            !QFile::setPermissions(checkpoints.absolutePath(), QFileDevice::ReadOwner |
                QFileDevice::WriteOwner | QFileDevice::ExeOwner))
            fail("无法创建私有 SFTP 续传目录");
        const auto scope = QJsonDocument(QJsonArray{QString::fromUtf8(transferIdentity_), uploading, local, remote})
                               .toJson(QJsonDocument::Compact);
        const auto key = QString::fromLatin1(QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex());
        const auto record = checkpoints.filePath(key + ".json");
        QLockFile lock(checkpoints.filePath(key + ".lock"));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) fail("此文件正在另一个会话中传输");
        QJsonObject state;
        const bool resuming = QFileInfo::exists(record);
        if (resuming) {
            QFile input(record);
            if (!input.open(QIODevice::ReadOnly) || input.size() > 4096) fail("无法读取 SFTP 续传记录");
            state = QJsonDocument::fromJson(input.readAll()).object();
        }
        QString id = state["id"].toString();
        if (resuming && (id.size() != 36 || QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id))
            fail("SFTP 续传记录无效");
        if (!resuming) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto localPart = QFileInfo(local).absoluteDir().filePath(".quesail-download-" + id);
        const auto remotePart = remote.left(remote.lastIndexOf('/') + 1) + ".quesail-upload-" + id;
        const auto remotePartBytes = pathBytes(remotePart);
        const auto remoteBytes = pathBytes(remote);
        const auto localBefore = localVersion(local);
        const auto remoteBefore = attributes(remoteBytes);
        if (uploading && remoteBefore) fail("远程目标已存在，请选择另一个位置");
        if (!uploading && !remoteBefore) fail("远程源文件不存在");
        if (uploading && localBefore.isEmpty()) fail("本地源文件不存在");
        if (!uploading && !overwrite && !localBefore.isEmpty()) fail("本地目标已存在，请选择另一个位置");
        const auto remoteVersion = remoteBefore ? fileVersion(*remoteBefore) : QJsonArray{};
        const auto size = (uploading ? localBefore : remoteVersion).first().toString().toLongLong();

        if (resuming && restart) {
            if (uploading) {
                if (const auto part = attributes(remotePartBytes); part) {
                    if (!regularFile(*part)) fail("远程暂存路径已被占用");
                    unlink(remotePartBytes);
                }
            } else if (QFileInfo::exists(localPart) && !QFile::remove(localPart)) {
                fail("无法删除本地暂存文件");
            }
            if (!QFile::remove(record)) fail("无法删除 SFTP 续传记录");
        }
        if (!resuming || restart) {
            QSaveFile output(record);
            const auto json = QJsonDocument(QJsonObject{{"id", id}, {"local", localBefore}, {"remote", remoteVersion}})
                                  .toJson(QJsonDocument::Compact);
            if (!output.open(QIODevice::WriteOnly) ||
                !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
                output.write(json) != json.size() || !output.commit())
                fail("无法保存 SFTP 续传记录");
        } else if (state["local"].toArray() != localBefore || state["remote"].toArray() != remoteVersion) {
            fail("源文件或目标自上次传输后已变化。请重新检查后选择重新传输。");
        }

        QFile localFile(uploading ? local : localPart);
        if (!uploading && QFileInfo(localPart).isSymLink()) fail("本地暂存文件是符号链接");
        if (uploading) {
            if (!localFile.open(QIODevice::ReadOnly)) fail(localFile.errorString());
        } else {
            const bool existing = resuming && !restart && QFileInfo::exists(localPart);
            if (!localFile.open(QIODevice::ReadWrite | (existing ? QIODevice::ExistingOnly : QIODevice::NewOnly)) ||
                !localFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
                fail("无法打开本地暂存文件：" + localFile.errorString());
        }
        const auto partial = uploading ? attributes(remotePartBytes) : std::nullopt;
        if (partial && (!resuming || restart)) fail("远程暂存路径已被占用");
        qint64 offset = uploading ? (partial ? fileVersion(*partial).first().toString().toLongLong() : 0)
                                  : localFile.size();
        if (offset > size) fail("暂存文件超过源文件大小。请选择重新传输。");
        auto remoteFile = uploading
            ? openFile(remotePartBytes, LIBSSH2_FXF_READ | LIBSSH2_FXF_WRITE |
                      (partial ? 0 : LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL))
            : openFile(remoteBytes, LIBSSH2_FXF_READ);
        if (!uploading && fileVersion(handleAttributes(remoteFile)) != remoteVersion)
            fail("远程源文件已变化");
        positionTransfer(remoteFile, localFile, offset, cancel);
        if (progress) progress(offset);

        char buffer[65536];
        while (offset < size) {
            checkCancelled(cancel);
            const auto limit = qMin(qint64(sizeof(buffer)), size - offset);
            const auto count = uploading ? localFile.read(buffer, limit)
                                         : qint64(libssh2_sftp_read(remoteFile.get(), buffer, limit));
            if (count <= 0) fail(uploading ? QStringLiteral("本地源文件已变化或无法读取")
                                           : "远程源文件已变化或无法读取：" + lastError(session_));
            if (uploading) writeRemote(remoteFile, buffer, count, cancel);
            else if (localFile.write(buffer, count) != count) fail(localFile.errorString());
            offset += count;
            if (progress) progress(offset);
        }
        checkCancelled(cancel);
        if (localVersion(local) != localBefore) fail("本地文件在传输时已变化");
        const auto end = handleAttributes(remoteFile);
        if (uploading ? end.filesize != quint64(size) : fileVersion(end) != remoteVersion)
            fail("文件大小或版本在传输过程中已变化");
        checked(libssh2_sftp_close_handle(remoteFile.release()), "无法完成远程传输");
        if (uploading) {
            rename(remotePart, remote);
        } else {
            if (!localFile.flush()) fail(localFile.errorString());
            if (overwrite && !localBefore.isEmpty()) {
                QSaveFile replacement(local);
                if (!replacement.open(QIODevice::WriteOnly) || !localFile.seek(0)) fail("无法准备本地目标文件");
                for (;;) {
                    checkCancelled(cancel);
                    const auto count = localFile.read(buffer, sizeof(buffer));
                    if (count == 0) break;
                    if (count < 0 || replacement.write(buffer, count) != count) fail("无法保存本地目标文件");
                }
                if (localVersion(local) != localBefore || !replacement.commit()) fail("本地目标已变化或无法替换");
                localFile.remove();
            } else {
                localFile.close();
                if (!localFile.rename(local)) fail("无法保存本地文件：" + localFile.errorString());
            }
        }
        QFile::remove(record);
    }
    void download(const QString &remote, const QString &local, const Cancellation &cancel,
                  const SftpProgress &progress, bool overwrite) override {
        auto source = openFile(pathBytes(remote), LIBSSH2_FXF_READ);
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        checked(libssh2_sftp_fstat(source.get(), &attrs), "无法读取远程文件属性");
        if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && !LIBSSH2_SFTP_S_ISREG(attrs.permissions))
            fail("请选择常规文件下载");
        if (QFileInfo(local).isSymLink()) fail("下载目标是符号链接");
        QTemporaryFile temporary(QFileInfo(local).absoluteDir().filePath(".quesail-download-XXXXXX"));
        QSaveFile replacement(local);
        QFileDevice &target = overwrite ? static_cast<QFileDevice&>(replacement) : static_cast<QFileDevice&>(temporary);
        const bool opened = overwrite ? replacement.open(QIODevice::WriteOnly) : temporary.open();
        if (!opened) fail(target.errorString());
        char buffer[65536];
        qint64 bytes = 0;
        for (;;) {
            checkCancelled(cancel);
            const auto count = libssh2_sftp_read(source.get(), buffer, sizeof(buffer));
            checked(static_cast<int>(count), "下载失败");
            if (!count) break;
            if (target.write(buffer, count) != count) fail(target.errorString());
            bytes += count;
            if (progress) progress(bytes);
        }
        checkCancelled(cancel);
        if (overwrite) {
            if (QFileInfo(local).isSymLink() || !replacement.commit()) fail("无法替换本地文件：" + target.errorString());
        } else {
            if (!temporary.flush()) fail(temporary.errorString());
            temporary.close();
            if (!temporary.rename(local)) fail("无法保存下载文件：" + temporary.errorString());
            temporary.setAutoRemove(false);
        }
    }
    void upload(const QString &local, const QString &remote, const Cancellation &cancel,
                const SftpProgress &progress) override {
        QFile source(local);
        if (!QFileInfo(source).isFile()) fail("请选择要上传的本地文件");
        if (!source.open(QIODevice::ReadOnly)) fail(source.errorString());
        const auto temporary = remote.left(remote.lastIndexOf('/') + 1) +
            ".quesail-upload-" + QUuid::createUuid().toString(QUuid::Id128);
        const auto temporaryBytes = pathBytes(temporary);
        checkCancelled(cancel);
        auto target = openFile(temporaryBytes, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL);
        try {
            char buffer[65536];
            qint64 bytes = 0;
            for (;;) {
                checkCancelled(cancel);
                const auto read = source.read(buffer, sizeof(buffer));
                if (read < 0) fail(source.errorString());
                if (!read) break;
                for (qint64 offset = 0; offset < read;) {
                    checkCancelled(cancel);
                    const auto written = libssh2_sftp_write(target.get(), buffer + offset, read - offset);
                    if (written <= 0) fail("上传失败：" + lastError(session_));
                    offset += written;
                    bytes += written;
                }
                if (progress) progress(bytes);
            }
            checkCancelled(cancel);
            checked(libssh2_sftp_close_handle(target.release()), "无法完成上传");
            rename(temporary, remote);
        } catch (...) {
            target.reset();
            libssh2_sftp_unlink_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size());
            throw;
        }
    }
};

class WorkerChannel final : public SshWorkerChannel {
    OwnedSocket socket_;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    QByteArray pending_;

    void release() {
        shutdownSocket(socket_.value);
        if (session_) libssh2_session_set_blocking(session_,1);
        if (channel_) libssh2_channel_free(std::exchange(channel_,nullptr));
        if (session_) libssh2_session_free(std::exchange(session_,nullptr));
    }

    void poll(int milliseconds) {
        fd_set readable,writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        const auto directions=libssh2_session_block_directions(session_);
        FD_SET(socket_.value,&readable);
        if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) FD_SET(socket_.value,&writable);
        timeval duration{milliseconds/1000,(milliseconds%1000)*1000};
        select(int(socket_.value)+1,&readable,&writable,nullptr,&duration);
    }

    void write(const QByteArray &data,QDeadlineTimer &deadline) {
        qsizetype size=0;
        while (size<data.size()) {
            if (deadline.hasExpired()) fail("SQLite SSH Worker 写入超时");
            const auto written=libssh2_channel_write(channel_,data.constData()+size,data.size()-size);
            if (written>0) size+=written;
            else if (written==LIBSSH2_ERROR_EAGAIN) poll(25);
            else fail("SQLite SSH Worker 连接已断开");
        }
    }

public:
    explicit WorkerChannel(const ConnectionProfile &p) {
        try {
            startSsh(p,socket_.value,session_);
            channel_=libssh2_channel_open_session(session_);
            const auto previous = previousProductName().toLower().toLatin1() + "-sqlite-worker";
            const auto worker = QByteArray("if command -v quesail-sqlite-worker >/dev/null 2>&1; then exec ") +
                sqlite_worker::command + "; else exec " + previous + " --stdio-v1; fi";
            if (!channel_ || libssh2_channel_exec(channel_, worker.constData()))
                fail("无法在远端启动 quesail-sqlite-worker");
            libssh2_channel_handle_extended_data2(channel_,LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
            libssh2_session_set_blocking(session_,0);
        } catch (...) {
            release();
            throw;
        }
    }

    ~WorkerChannel() override { release(); }

    QByteArray exchange(const QByteArray &request,const QByteArray &stop,
                        const Cancellation &cancel,int timeoutMs) override {
        QDeadlineTimer deadline(timeoutMs);
        bool stopping=false;
        QByteArray chunk(64*1024,Qt::Uninitialized);
        try {
            write(request,deadline);
            for (;;) {
                if (cancel && cancel->load() && !stopping && !stop.isEmpty()) {
                    stopping=true;
                    deadline=QDeadlineTimer(3000);
                    write(stop,deadline);
                }
                if (const auto end=pending_.indexOf('\n'); end>=0) {
                    const auto reply=pending_.left(end);
                    pending_.remove(0,end+1);
                    return reply;
                }
                if (deadline.hasExpired()) fail("SQLite SSH Worker 响应超时");
                const auto count=libssh2_channel_read(channel_,chunk.data(),chunk.size());
                if (count>0) {
                    pending_.append(chunk.constData(),count);
                    if (pending_.size()>sqlite_worker::maxReplyBytes)
                        fail("SQLite SSH Worker 响应超过上限");
                    continue;
                }
                if ((count<0 && count!=LIBSSH2_ERROR_EAGAIN) || libssh2_channel_eof(channel_))
                    fail("SQLite SSH Worker 连接已断开，请检查远端程序");
                poll(25);
            }
        } catch (...) {
            release();
            throw;
        }
    }
};

class Tunnel final:public SshTunnel {
    JumpRoute route_;
    Socket socket_=invalid,listener_=invalid;LIBSSH2_SESSION* session_=nullptr;std::thread io_;std::atomic_bool stop_{false}, active_{false};int port_=0;QByteArray remote_;int remotePort_;
    struct Stream {Socket socket=invalid;LIBSSH2_CHANNEL* channel=nullptr;QByteArray incoming,outgoing,writing;int written=0;bool clientEOF=false,remoteEOF=false,eofSent=false;};
    void loop(Stream initial){std::vector<Stream> streams;std::vector<LIBSSH2_CHANNEL*> closing;QElapsedTimer keepTimer;keepTimer.start();QByteArray scratch(64*1024,Qt::Uninitialized);
        if (initial.socket!=invalid) streams.push_back(std::move(initial));
        while(!stop_){if(keepTimer.elapsed()>1000){int next=0;libssh2_keepalive_send(session_,&next);keepTimer.restart();}for(auto it=closing.begin();it!=closing.end();){if(libssh2_channel_free(*it)!=LIBSSH2_ERROR_EAGAIN)it=closing.erase(it);else ++it;}fd_set readable,writable;FD_ZERO(&readable);FD_ZERO(&writable);if(listener_!=invalid) FD_SET(listener_,&readable);FD_SET(socket_,&readable);int maxfd=listener_==invalid?int(socket_):int(qMax(listener_,socket_));bool pending=false;
            for(const auto& s:streams){if(!s.clientEOF && s.incoming.size()+s.writing.size()<1024*1024)FD_SET(s.socket,&readable);if(!s.outgoing.isEmpty())FD_SET(s.socket,&writable);maxfd=qMax(maxfd,int(s.socket));pending|=!s.incoming.isEmpty() || !s.writing.isEmpty() || !s.channel;}
            timeval timeout{0,pending?2000:20000};int ready=select(maxfd+1,&readable,&writable,nullptr,&timeout);if(ready<0){if(stop_)break;continue;}
            if(listener_!=invalid && FD_ISSET(listener_,&readable)){auto client=::accept(listener_,nullptr,nullptr);if(client!=invalid){if(streams.size()>=4 || !selectable(client))closeSocket(client);else{nonblocking(client);Stream s;s.socket=client;streams.push_back(std::move(s));}}}
            bool opening=false;for(auto& s:streams){if(!s.channel && !opening){s.channel=libssh2_channel_direct_tcpip_ex(session_,remote_.constData(),remotePort_,"127.0.0.1",0);if(!s.channel){if(libssh2_session_last_errno(session_)!=LIBSSH2_ERROR_EAGAIN){s.clientEOF=s.remoteEOF=true;}else opening=true;}}
                if(!s.channel)continue;
                if(!s.clientEOF && s.incoming.size()+s.writing.size()<1024*1024 && FD_ISSET(s.socket,&readable)){int n=::recv(s.socket,scratch.data(),scratch.size(),0);if(n>0)s.incoming.append(scratch.constData(),n);else if(n==0 || !again(socketError()))s.clientEOF=true;}
                if(s.writing.isEmpty() && !s.incoming.isEmpty()){s.writing=s.incoming.left(64*1024);s.incoming.remove(0,s.writing.size());s.written=0;}
                if(!s.writing.isEmpty()){auto n=libssh2_channel_write(s.channel,s.writing.constData()+s.written,s.writing.size()-s.written);if(n>0){s.written+=n;if(s.written==s.writing.size()){s.writing.clear();s.written=0;}}else if(n!=LIBSSH2_ERROR_EAGAIN){s.clientEOF=s.remoteEOF=true;s.incoming.clear();s.writing.clear();}}
                if(s.clientEOF && s.incoming.isEmpty() && s.writing.isEmpty() && !s.eofSent)s.eofSent=libssh2_channel_send_eof(s.channel)==0;
                for(int attempt=0;attempt<8 && s.outgoing.size()<1024*1024;++attempt){auto n=libssh2_channel_read(s.channel,scratch.data(),scratch.size());if(n>0)s.outgoing.append(scratch.constData(),n);else{if(n!=LIBSSH2_ERROR_EAGAIN && n<0)s.remoteEOF=true;break;}}
                s.remoteEOF|=libssh2_channel_eof(s.channel)!=0;
                if(!s.outgoing.isEmpty()){int n=::send(s.socket,s.outgoing.constData(),s.outgoing.size(),0);if(n>0)s.outgoing.remove(0,n);else if(n<0 && !again(socketError())){s.clientEOF=true;s.outgoing.clear();}}
                if(s.remoteEOF && s.outgoing.isEmpty())s.clientEOF=true;
            }
            for(auto it=streams.begin();it!=streams.end();){if(it->clientEOF && it->remoteEOF && it->incoming.isEmpty() && it->writing.isEmpty() && it->outgoing.isEmpty()){if(it->channel && libssh2_channel_free(it->channel)==LIBSSH2_ERROR_EAGAIN)closing.push_back(it->channel);closeSocket(it->socket);it=streams.erase(it);}else ++it;}
            if((listener_==invalid && streams.empty()) || libssh2_session_last_errno(session_)==LIBSSH2_ERROR_SOCKET_DISCONNECT)break;
        }
        for(auto* channel:closing)libssh2_channel_free(channel);
        for(auto& s:streams){if(s.channel)libssh2_channel_free(s.channel);shutdownSocket(s.socket);closeSocket(s.socket);}
    }
public:
    explicit Tunnel(const ConnectionProfile& p, int localPort):remote_(p.host.toUtf8()),remotePort_(p.port) {
        try {
            route_.connect(p,socket_,session_);
            libssh2_session_set_blocking(session_,0);
            listener_=::socket(AF_INET,SOCK_STREAM,0);if(!selectable(listener_))fail("无法创建本地隧道监听");sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=htons(localPort);if(::bind(listener_,reinterpret_cast<sockaddr*>(&address),sizeof(address)) || ::listen(listener_,4))fail("无法打开本地隧道端口");
#ifdef Q_OS_WIN
            int length=sizeof(address);
#else
            socklen_t length=sizeof(address);
#endif
            if(getsockname(listener_,reinterpret_cast<sockaddr*>(&address),&length))fail("无法获取本地隧道端口");port_=ntohs(address.sin_port);nonblocking(listener_);startRelay({});
        }catch(...){if(session_)libssh2_session_free(session_);closeSocket(listener_);closeSocket(socket_);throw;}
    }
    Tunnel(const ConnectionProfile &hop, OwnedSocket &upstream, OwnedSocket &relay,
           const SshConnectionOptions &target):remote_(target.host.toUtf8()),remotePort_(target.port) {
        try {
            startSsh(hop, socket_, session_, upstream.release());
            auto *channel=libssh2_channel_direct_tcpip_ex(session_, remote_.constData(), remotePort_, "127.0.0.1", 0);
            if (!channel) fail("跳板无法转发到 " + target.host + "：" + lastError(session_));
            libssh2_session_set_blocking(session_,0);
            Stream stream;
            stream.socket=relay.value;
            stream.channel=channel;
            startRelay(std::move(stream));
            relay.release();
        } catch (...) {
            shutdownSocket(socket_);
            if (session_) libssh2_session_free(session_);
            closeSocket(socket_);
            throw;
        }
    }
    ~Tunnel()override{stop_=true;shutdownSocket(socket_);if(io_.joinable())io_.join();if(session_)libssh2_session_free(session_);closeSocket(listener_);closeSocket(socket_);}
    int port()const override{return port_;}
    bool active() const override { return active_; }
private:
    void startRelay(Stream stream) {
        active_=true;
        io_=std::thread([this, stream=std::move(stream)]() mutable {
            try { loop(std::move(stream)); } catch (...) { shutdownSocket(socket_); }
            active_=false;
        });
    }
};

void connectPrivateRelay(OwnedSocket &client, OwnedSocket &relay) {
#ifdef Q_OS_WIN
    OwnedSocket listener(::socket(AF_INET,SOCK_STREAM,0));
    if (!selectable(listener.value)) fail("无法创建 SSH 跳板转发");
    int exclusive=1;
    setsockopt(listener.value,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&exclusive),sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int length=sizeof(address);
    if (::bind(listener.value,reinterpret_cast<sockaddr*>(&address),length) || ::listen(listener.value,1) ||
        getsockname(listener.value,reinterpret_cast<sockaddr*>(&address),&length)) fail("无法创建 SSH 跳板转发");
    client.value=connectSocket("127.0.0.1",ntohs(address.sin_port),3);
    sockaddr_in clientAddress{}, peer{};
    length=sizeof(clientAddress);
    if (getsockname(client.value,reinterpret_cast<sockaddr*>(&clientAddress),&length)) fail("无法验证 SSH 跳板转发");
    length=sizeof(peer);
    relay.value=::accept(listener.value,reinterpret_cast<sockaddr*>(&peer),&length);
    if (peer.sin_port!=clientAddress.sin_port || peer.sin_addr.s_addr!=clientAddress.sin_addr.s_addr)
        fail("SSH 跳板转发连接校验失败");
#else
    Socket sockets[2];
    if (::socketpair(AF_UNIX,SOCK_STREAM,0,sockets)) fail("无法创建 SSH 跳板转发");
    client.value=sockets[0];
    relay.value=sockets[1];
    if (fcntl(client.value,F_SETFD,FD_CLOEXEC)<0 || fcntl(relay.value,F_SETFD,FD_CLOEXEC)<0)
        fail("无法隔离 SSH 跳板套接字");
#endif
    if (!selectable(client.value) || !selectable(relay.value)) fail("SSH 跳板连接达到系统上限");
    nonblocking(client.value);
    nonblocking(relay.value);
}

QString endpoint(const SshConnectionOptions &ssh) {
    return QString("%1@%2:%3").arg(ssh.user,ssh.host).arg(ssh.port);
}

void JumpRoute::connect(const ConnectionProfile &profile, Socket &socket, LIBSSH2_SESSION *&session,
                        const Cancellation &cancel, const std::function<void(int)> &connecting) {
    const auto &jumps=profile.sshJumps;
    if (jumps.size()!=profile.ssh.jumpIds.size() || jumps.size()>maxSshJumpHosts) fail("SSH 跳板配置尚未解析");
    auto check=[&] { if (cancel && cancel->load()) fail("SSH 连接已取消"); };
    OwnedSocket upstream;
    for (int index=0;index<=jumps.size();++index) {
        check();
        const bool target=index==jumps.size();
        const auto &options=target?profile.ssh:jumps.at(index);
        if (connecting) connecting(index);
        check();
        try {
            if (target) startSsh(profile,socket,session,upstream.release());
            else {
                ConnectionProfile hop;
                hop.driver=DatabaseKind::Ssh;
                hop.ssh=options;
                hop.ssh.jumpIds.clear();
                hop.advanced=profile.advanced;
                validateConnectionOptions(hop);
                OwnedSocket client,relay;
                // The first hop initializes Winsock before the private relay is created.
                if (!index) ensureSshInitialized();
                connectPrivateRelay(client,relay);
                hops_.push_back(std::make_unique<Tunnel>(hop,upstream,relay,
                    index+1==jumps.size()?profile.ssh:jumps.at(index+1)));
                upstream.value=client.release();
            }
        } catch (SshHostKeyError &error) {
            error.hop=target?-1:index;
            throw;
        } catch (const std::exception &error) {
            if (jumps.isEmpty()) throw;
            const auto stage=target?QStringLiteral("目标"):QString("第 %1 跳").arg(index+1);
            fail(QString("%1 %2：%3").arg(stage,endpoint(options),QString::fromUtf8(error.what())));
        }
    }
    check();
}
#endif
}
bool sshAvailable(){
#ifdef QUESAIL_HAS_SSH
    return true;
#else
    return false;
#endif
}
std::unique_ptr<SshTunnel> openSshTunnel(const ConnectionProfile& p, int localPort){
#ifdef QUESAIL_HAS_SSH
    if (localPort < 0 || localPort > 65535 || p.host.isEmpty() || p.host.contains(QChar(0)) ||
        p.port < 1 || p.port > 65535) fail("端口转发地址无效");
    return std::make_unique<Tunnel>(p, localPort);
#else
    Q_UNUSED(p);Q_UNUSED(localPort);fail("此构建未包含 libssh2 隧道支持");
#endif
}
std::unique_ptr<SshSession> openSshSession(const ConnectionProfile &profile, const Cancellation &cancel,
                                           const std::function<void(int)> &connecting) {
#ifdef QUESAIL_HAS_SSH
    validateConnectionOptions(profile);
    return std::make_unique<Session>(profile,cancel,connecting);
#else
    Q_UNUSED(profile);Q_UNUSED(cancel);Q_UNUSED(connecting);
    fail("此构建未包含 SSH 支持");
#endif
}
std::unique_ptr<SshWorkerChannel> openSshSqliteWorker(const ConnectionProfile &p) {
#ifdef QUESAIL_HAS_SSH
    return std::make_unique<WorkerChannel>(p);
#else
    Q_UNUSED(p);
    fail("此构建未包含 SQLite SSH Worker 支持");
#endif
}

}
