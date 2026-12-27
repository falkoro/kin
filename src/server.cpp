#include "server.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QDirIterator>
#include <QJsonDocument>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimeZone>
#include <QTimer>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#include <unordered_map>

#include "commands.h"
#include "dates.h"
#include "journal.h"
#include "mcp.h"
#include "outbound.h"
#include "settings.h"

// --- HTTP -----------------------------------------------------------------

namespace {

QByteArray reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Content Too Large";
    case 422: return "Unprocessable Content";
    case 431: return "Request Header Fields Too Large";
    default: return "Error";
    }
}

QByteArray errorBody(const QString &message) { return QJsonDocument(QJsonObject{{"error", message}}).toJson(QJsonDocument::Compact); }

bool isToken(const QByteArray &s) {
    static const QRegularExpression token("^[!#$%&'*+.^_`|~0-9A-Za-z-]+$");
    return token.match(QString::fromLatin1(s)).hasMatch();
}

enum class Parsed { More, Done, Bad };

// Takes one request off the front of `buffer`. On Bad, `status` and `why` say
// what to answer before the connection closes.
Parsed parse(QByteArray &buffer, Request *request, bool *keepAlive, int *status, QString *why) {
    const qsizetype end = buffer.indexOf("\r\n\r\n");
    if (const qsizetype bare = buffer.indexOf("\n\n"); bare >= 0 && (end < 0 || bare < end)) {
        *why = "lines end in CRLF";
        return Parsed::Bad;
    }
    if (end < 0 || end > HttpServer::maxHeaders) {
        if (buffer.size() <= HttpServer::maxHeaders)
            return Parsed::More;
        *status = 431, *why = "the headers are over 16 KB";
        return Parsed::Bad;
    }
    *status = 400;
    // Lines end in CRLF and nowhere else; a lone CR, LF or NUL is refused.
    const QByteArray head = buffer.left(end);
    QList<QByteArray> clean;
    for (qsizetype from = 0;;) {
        const qsizetype next = head.indexOf("\r\n", from);
        clean << head.mid(from, next < 0 ? -1 : next - from);
        if (next < 0)
            break;
        from = next + 2;
    }
    for (const QByteArray &line : clean) {
        if (line.contains('\r') || line.contains('\n') || line.contains('\0')) {
            *why = "a header line has a stray CR, LF or NUL";
            return Parsed::Bad;
        }
    }
    const QList<QByteArray> first = clean.value(0).split(' ');
    if (first.size() != 3 || !isToken(first[0]) || !first[1].startsWith('/') || (first[2] != "HTTP/1.1" && first[2] != "HTTP/1.0")) {
        *why = "that isn't an HTTP request line";
        return Parsed::Bad;
    }
    Request r;
    r.method = first[0];
    const qsizetype q = first[1].indexOf('?');
    r.path = q < 0 ? first[1] : first[1].left(q);
    if (q >= 0)
        r.query = QUrlQuery(QString::fromUtf8(first[1].mid(q + 1)));
    bool hasLength = false;
    qint64 length = 0;
    for (int i = 1; i < clean.size(); ++i) {
        const QByteArray &line = clean[i];
        const qsizetype colon = line.indexOf(':');
        if (line.startsWith(' ') || line.startsWith('\t') || colon <= 0 || !isToken(line.left(colon))) {
            *why = "a header line Kin can't read";
            return Parsed::Bad;
        }
        const QByteArray name = line.left(colon).toLower(), value = line.mid(colon + 1).trimmed();
        if (name == "transfer-encoding") {
            *why = "Kin takes bodies with a Content-Length only";
            return Parsed::Bad;
        }
        if (name == "content-length") {
            static const QRegularExpression digits("^[0-9]{1,12}$");
            if (hasLength || !digits.match(QString::fromLatin1(value)).hasMatch()) {
                *why = "one Content-Length, in digits";
                return Parsed::Bad;
            }
            hasLength = true;
            length = value.toLongLong();
        }
        r.headers[name] = r.headers.contains(name) ? r.headers[name] + ", " + value : value;
    }
    if (length > HttpServer::maxBody) {
        *status = 413, *why = "the body is over 8 MB";
        return Parsed::Bad;
    }
    if (buffer.size() < end + 4 + length)
        return Parsed::More;
    r.body = buffer.mid(end + 4, length);
    buffer.remove(0, end + 4 + length);
    const QByteArray connection = r.headers.value("connection").toLower();
    *keepAlive = first[2] == "HTTP/1.1" ? !connection.contains("close") : connection.contains("keep-alive");
    *request = r;
    return Parsed::Done;
}

void send(QTcpSocket *socket, const Response &response, bool keepAlive) {
    QByteArray out = "HTTP/1.1 " + QByteArray::number(response.status) + ' ' + reason(response.status) + "\r\n";
    if (!response.body.isEmpty() || response.status != 202)
        out += "Content-Type: " + response.type + "\r\n";
    out += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
    for (const auto &[name, value] : response.headers)
        out += name + ": " + value + "\r\n";
    out += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    socket->write(out + response.body);
    if (!keepAlive)
        socket->disconnectFromHost();
}

} // namespace

HttpServer::HttpServer(QObject *parent) : QObject(parent), m_server(new QTcpServer(this)) {}

quint16 HttpServer::port() const { return m_server->serverPort(); }

bool HttpServer::listen(const QHostAddress &address, quint16 port, std::function<Response(const Request &)> handler) {
    m_handler = std::move(handler);
    connect(m_server, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *socket = m_server->nextPendingConnection())
            serve(socket);
    });
    return m_server->listen(address, port);
}

void HttpServer::serve(QTcpSocket *socket) {
    auto buffer = std::make_shared<QByteArray>();
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    timer->setInterval(requestTimeoutMs);
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    // A request has 10 s to arrive whole; an idle keep-alive connection is
    // closed after the same time.
    connect(timer, &QTimer::timeout, socket, [socket, buffer] {
        if (!buffer->isEmpty())
            send(socket, {408, "application/json", errorBody("the request took over 10 seconds to arrive"), {}}, false);
        else
            socket->disconnectFromHost();
    });
    connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer, timer] {
        if (buffer->isEmpty())
            timer->start();
        buffer->append(socket->readAll());
        while (socket->state() == QAbstractSocket::ConnectedState && !buffer->isEmpty()) {
            Request request;
            bool keepAlive = false;
            int status = 400;
            QString why;
            const Parsed p = parse(*buffer, &request, &keepAlive, &status, &why);
            if (p == Parsed::More)
                return;
            if (p == Parsed::Bad) {
                buffer->clear();
                send(socket, {status, "application/json", errorBody(why), {}}, false);
                return;
            }
            send(socket, m_handler(request), keepAlive);
            timer->start();
        }
    });
    timer->start();
}

// --- tokens ---------------------------------------------------------------

namespace {

QByteArray sha256(const QByteArray &s) { return QCryptographicHash::hash(s, QCryptographicHash::Sha256).toHex(); }

bool sameBytes(const QByteArray &a, const QByteArray &b) {
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

} // namespace

Tokens::Tokens(const QString &file) : m_file(file) {}

QVector<Tokens::Line> Tokens::read() const {
    QVector<Line> out;
    QFile file(m_file);
    if (!file.open(QIODevice::ReadOnly))
        return out;
    for (const QByteArray &raw : file.readAll().split('\n')) {
        const QList<QByteArray> parts = raw.trimmed().split(' ');
        if (parts.size() == 3 && parts[1].size() == 64)
            out << Line{QString::fromUtf8(parts[0]), parts[1], QDateTime::fromString(QString::fromUtf8(parts[2]), Qt::ISODate)};
    }
    return out;
}

bool Tokens::write(const QVector<Line> &lines) const {
    if (!QFile::exists(m_file)) {
        QFile create(m_file);
        if (!create.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return false;
    }
    QSaveFile file(m_file);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    for (const Line &l : lines)
        file.write(l.device.toUtf8() + ' ' + l.hash + ' ' + l.created.toUTC().toString(Qt::ISODate).toUtf8() + '\n');
    return file.commit();
}

QString Tokens::add(const QString &device, QString *error) {
    static const QRegularExpression name("^[a-z0-9][a-z0-9-]{0,39}$");
    if (!name.match(device).hasMatch()) {
        *error = "a device name is lower case letters, digits and dashes, like laptop or work-desk";
        return {};
    }
    QVector<Line> lines = read();
    if (std::any_of(lines.begin(), lines.end(), [&](const Line &l) { return l.device == device; })) {
        *error = device + " already has a token; revoke it first with kin token revoke " + device;
        return {};
    }
    QByteArray random(32, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(random.data()), random.size() / 4);
    const QByteArray token = "kin_" + random.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    lines << Line{device, sha256(token), QDateTime::currentDateTimeUtc()};
    if (!write(lines)) {
        *error = "can't write " + m_file;
        return {};
    }
    return QString::fromLatin1(token);
}

bool Tokens::revoke(const QString &device) {
    QVector<Line> lines = read();
    const qsizetype before = lines.size();
    lines.removeIf([&](const Line &l) { return l.device == device; });
    return lines.size() != before && write(lines);
}

QVector<QPair<QString, QDateTime>> Tokens::list() const {
    QVector<QPair<QString, QDateTime>> out;
    for (const Line &l : read())
        out << qMakePair(l.device, l.created);
    return out;
}

QString Tokens::device(const QByteArray &bearer) const {
    if (bearer.isEmpty())
        return {};
    const QByteArray hash = sha256(bearer);
    QString found;
    for (const Line &l : read()) {   // every line is compared, so the time says nothing
        if (sameBytes(hash, l.hash))
            found = l.device;
    }
    return found;
}

// --- Kin over HTTP ----------------------------------------------------------

QString serverLockDirectory() { return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/kin"; }

// QFile::copy synced every file to disk on its own, which at 20,000 files held
// the write lock for most of a minute; backupNow syncs the whole copy once.
static bool copyBytes(const QString &from, const QString &to) {
    QFile in(from), out(to);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::NewOnly, in.permissions()))
        return false;
    const QByteArray bytes = in.readAll();
    return in.error() == QFileDevice::NoError && out.write(bytes) == bytes.size() && out.flush();
}

QString backupNow(const QString &data, QDate day, int keep, QString *error) {
    QString ignored;
    QString &why = error ? *error : ignored;
    why.clear();
    const QString root = data + "/backups", name = day.toString(Qt::ISODate), target = root + '/' + name;
    if (QFileInfo::exists(target))
        return {};
    QDir().mkpath(root);
    QDir().mkpath(serverLockDirectory());
    QLockFile lock(Writer::lockPath(data + "/Kin", serverLockDirectory()));
    if (!lock.tryLock(30000)) {
        why = "a write held Kin's folder for 30 seconds";
        return {};
    }
    // Copied whole into a temporary folder first, so a backup that's there
    // is always complete. Links are skipped: one could point anywhere.
    const QString temporary = root + "/.tmp-" + name, source = data + "/Kin";
    QDir(temporary).removeRecursively();
    QDir().mkpath(temporary);
    QDirIterator it(source, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo info = it.nextFileInfo();
        const QString to = temporary + '/' + QDir(source).relativeFilePath(info.filePath());
        if (info.isSymLink())
            continue;
        if (info.isDir() ? !QDir().mkpath(to) : !copyBytes(info.filePath(), to)) {
            why = "can't copy " + info.filePath() + " to " + to;
            QDir(temporary).removeRecursively();
            return {};
        }
    }
    const int fd = ::open(QFile::encodeName(temporary).constData(), O_RDONLY | O_DIRECTORY);
    const bool synced = fd >= 0 && ::syncfs(fd) == 0;
    if (fd >= 0)
        ::close(fd);
    if (!synced) {
        why = "can't write " + temporary + " to disk";
        QDir(temporary).removeRecursively();
        return {};
    }
    if (!QDir().rename(temporary, target)) {
        why = "can't rename " + temporary + " to " + target;
        QDir(temporary).removeRecursively();
        return {};
    }
    lock.unlock();

    static const QRegularExpression dated("^\\d{4}-\\d{2}-\\d{2}$");
    QStringList days = QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name).filter(dated);
    while (days.size() > keep)
        QDir(root + '/' + days.takeFirst()).removeRecursively();
    return target;
}

namespace {

QString dataFolder(const QString &given) {
    if (!given.isEmpty())
        return given;
    const QString env = qEnvironmentVariable("KIN_DATA");
    return env.isEmpty() ? QDir::currentPath() + "/data" : env;
}

QString randomId(const char *prefix) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    QString id = prefix;
    for (int i = 0; i < 16; ++i)
        id += QChar(alphabet[QRandomGenerator::system()->bounded(36)]);
    return id;
}

Response json(int status, const QJsonObject &body, QList<QPair<QByteArray, QByteArray>> headers = {}) {
    return {status, "application/json", QJsonDocument(body).toJson(QJsonDocument::Compact), headers};
}

class KinServer {
public:
    KinServer(const QString &data)
        : m_writer(data + "/Kin", hostName(), serverLockDirectory()),
          m_tokens(data + "/tokens") {}

    Writer &writer() { return m_writer; }
    Tokens &tokens() { return m_tokens; }

    Response handle(const Request &r) {
        if (r.path == "/health") {
            m_writer.vault().refresh();
            return json(200, {{"ok", true}, {"version", KIN_VERSION}, {"people", people()}});
        }
        const QByteArray auth = r.headers.value("authorization");
        const QString device = auth.startsWith("Bearer ") ? m_tokens.device(auth.mid(7).trimmed()) : QString();
        if (device.isEmpty())
            return json(401, {{"error", "this needs a device token (Authorization: Bearer …)"}}, {{"WWW-Authenticate", "Bearer"}});
        if (r.path.startsWith("/api/") || r.path == "/mcp") {
            if (r.method != "POST")
                return json(405, {{"error", "use POST"}}, {{"Allow", "POST"}});
            // No refresh here: each command refreshes right before it reads,
            // and at 20,000 files a second one is a noticeable cost.
            return r.path == "/mcp" ? mcp(r, device) : api(QString::fromUtf8(r.path.mid(5)), r, device);
        }
        return json(404, {{"error", "Kin has nothing at " + QString::fromUtf8(r.path)}});
    }

    int people() const {
        const auto &all = const_cast<Writer &>(m_writer).vault().records();
        return int(std::count_if(all.begin(), all.end(), [](const Record &x) { return !x.isOrg; }));
    }

private:
    struct Sentence { QString text, about, device; QDateTime at; };
    struct Session { std::unique_ptr<McpSession> mcp; QString device; QDateTime used; };

    static QString clientName(const Request &r) {
        static const QRegularExpression ok("^[A-Za-z0-9._ -]{1,60}$");
        const QString c = QString::fromUtf8(r.headers.value("kin-client")).trimmed();
        // The owner's own window and command line say exactly this; anything that only reads like it doesn't pass.
        return isOwner(c) ? c : ok.match(c).hasMatch() ? agentName(c, "api") : "api";
    }

    Response api(const QString &command, const Request &r, const QString &device) {
        QJsonParseError error;
        const QJsonDocument doc = r.body.trimmed().isEmpty() ? QJsonDocument(QJsonObject()) : QJsonDocument::fromJson(r.body, &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject())
            return json(400, {{"error", "the body is a JSON object"}});
        const QJsonObject args = doc.object();
        if (command == "sentence")
            return sentence(args, device);
        if (!commandNames().contains(command))
            return json(404, {{"error", "there is no command \"" + command + "\""}});
        Actor actor;
        actor.client = clientName(r);
        actor.device = device;
        Context context{m_writer, actor, today(), true};
        const CommandResult result = runCommand(command, args, context);
        if (!result.error.isEmpty())
            return json(400, {{"error", result.error}});
        return json(result.code == 0 ? 200 : 422, result.json);
    }

    // The window registers what was typed, and gives its agent an MCP
    // address with the id: the agent never gets to say what was typed.
    Response sentence(const QJsonObject &args, const QString &device) {
        const QString text = args["text"].toString().trimmed();
        if (text.isEmpty() || text.size() > 2000)
            return json(400, {{"error", "a sentence is 1 to 2000 characters"}});
        expire();
        const QString id = randomId("s-");
        m_sentences.insert(id, {text, args["about"].toString(), device, QDateTime::currentDateTime()});
        return json(200, {{"sentence", id}, {"mcp", "/mcp?sentence=" + id}});
    }

    void expire() {
        const QDateTime now = QDateTime::currentDateTime();
        for (auto it = m_sentences.begin(); it != m_sentences.end();)
            it = it->at.secsTo(now) > 3600 ? m_sentences.erase(it) : std::next(it);
        std::erase_if(m_sessions, [&](const auto &item) { return item.second.used.secsTo(now) > 24 * 3600; });
    }

    Response mcp(const Request &r, const QString &device) {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(r.body, &error);
        if (error.error != QJsonParseError::NoError)
            return json(400, {{"jsonrpc", "2.0"}, {"id", QJsonValue::Null},
                              {"error", QJsonObject{{"code", -32700}, {"message", "not JSON: " + error.errorString()}}}});
        const QJsonValue message = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
        QList<QPair<QByteArray, QByteArray>> headers;
        const QString id = QString::fromUtf8(r.headers.value("mcp-session-id"));
        Session *session = nullptr;
        if (!id.isEmpty()) {
            auto it = m_sessions.find(id);
            if (it == m_sessions.end() || it->second.device != device)
                return json(404, {{"error", "no such session; start again with initialize"}});
            session = &it->second;
        } else if (message.toObject()["method"].toString() == "initialize") {
            expire();
            McpContext context{m_writer, device, r.query.queryItemValue("scope") == "upkeep", {}, {}, {}, true, true, r.query.queryItemValue("cards") == "1"};
            if (const QString s = r.query.queryItemValue("sentence"); !s.isEmpty()) {
                // A sentence opens one session, for the computer it was typed on.
                const Sentence typed = m_sentences.take(s);
                if (typed.text.isEmpty() || typed.device != device)
                    return json(404, {{"error", "no sentence " + s + "; it may be over an hour old, or used already"}});
                context.sentence = s;
                context.sentenceQuote = typed.text;
                context.sentenceAt = typed.at;
            }
            const QString newId = randomId("m-");
            session = &m_sessions.emplace(newId, Session{std::make_unique<McpSession>(context), device, {}}).first->second;
            headers << qMakePair(QByteArray("Mcp-Session-Id"), newId.toUtf8());
        } else {
            return json(400, {{"error", "start with initialize, then send its Mcp-Session-Id"}});
        }
        session->used = QDateTime::currentDateTime();
        const std::optional<QJsonValue> reply = session->mcp->handle(message);
        if (!reply)
            return {202, "application/json", {}, headers};
        return {200, "application/json", QJsonDocument(reply->toObject()).toJson(QJsonDocument::Compact), headers};
    }

    Writer m_writer;
    Tokens m_tokens;
    QHash<QString, Sentence> m_sentences;
    std::unordered_map<QString, Session> m_sessions;
};

bool makeLayout(const QString &data) {
    bool ok = true;
    for (const char *dir : {"Kin/people", "Kin/orgs", "Kin/.kin", "backups"})
        ok &= QDir().mkpath(data + '/' + dir);
    if (!QFile::exists(data + "/Kin/kin.toml")) {
        QSaveFile file(data + "/Kin/kin.toml");
        ok &= file.open(QIODevice::WriteOnly) && file.write(FolderSettings::defaults().toUtf8()) >= 0 && file.commit();
    }
    if (!QFile::exists(data + "/tokens")) {
        QFile file(data + "/tokens");
        ok &= file.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    return ok;
}

// "--name value" options; the rest stay positional.
QHash<QString, QString> options(const QStringList &args, QStringList *rest, QString *error) {
    QHash<QString, QString> out;
    for (int i = 0; i < args.size(); ++i) {
        if (args[i].startsWith("--")) {
            if (i + 1 >= args.size()) {
                *error = args[i] + " needs a value";
                return out;
            }
            out[args[i].mid(2)] = args[i + 1];
            ++i;
        } else {
            *rest << args[i];
        }
    }
    return out;
}

int fail(const QString &message) {
    fprintf(stderr, "kin: %s\n", qPrintable(message));
    return 1;
}

// Each night at 03:15 local time. A failed night is logged and tried again
// the next night; the day's folder isn't there, so nothing is lost.
void scheduleBackups(const QString &data) {
    const QDateTime now = QDateTime::currentDateTime();
    QDateTime next(now.date(), QTime(3, 15));
    if (next <= now)
        next = next.addDays(1);
    QTimer::singleShot(std::max<qint64>(1000, now.msecsTo(next)), qApp, [data] {
        QString error;
        const QString written = backupNow(data, today(), 30, &error);
        if (!written.isEmpty())
            printf("Backed up to %s\n", qPrintable(written));
        else if (!error.isEmpty())
            fprintf(stderr, "kin: the nightly backup failed: %s; trying again tomorrow night\n", qPrintable(error));
        fflush(stdout);
        scheduleBackups(data);
    });
}

} // namespace

int runServe(const QStringList &args) {
    QStringList rest;
    QString error;
    const QHash<QString, QString> o = options(args, &rest, &error);
    if (!error.isEmpty() || !rest.isEmpty())
        return fail(error.isEmpty() ? "kin serve takes --data DIR, --port N and --bind ADDRESS" : error);
    const QString data = QDir(dataFolder(o.value("data"))).absolutePath();
    if (!makeLayout(data))
        return fail("can't make Kin's folders in " + data);
    bool portOk = false;
    const int port = o.value("port", "7350").toInt(&portOk);
    const QHostAddress bind(o.value("bind", "127.0.0.1"));
    if (!portOk || port < 0 || port > 65535 || bind.isNull())
        return fail("--port is a number and --bind an address");

    static KinServer *kin = new KinServer(data);   // lives as long as the process
    kin->writer().vault().refresh();
    HttpServer http;
    if (!http.listen(bind, quint16(port), [](const Request &r) { return kin->handle(r); }))
        return fail(QString("can't listen on %1:%2").arg(bind.toString()).arg(port));
    const QString zone = QString::fromUtf8(QTimeZone::systemTimeZoneId());
    printf("Kin is serving %s\n", qPrintable(data + "/Kin"));
    printf("%d people. Today is %s (%s).\n", kin->people(), qPrintable(inWords(today())), qPrintable(zone));
    printf("Listening on http://%s:%d\n", qPrintable(bind.toString()), http.port());
    if (kin->tokens().list().isEmpty())
        printf("No device tokens yet. Add one with: kin token add <device>\n");
    fflush(stdout);
    scheduleBackups(data);
    return QCoreApplication::exec();
}

int runToken(const QStringList &args) {
    QStringList rest;
    QString error;
    const QHash<QString, QString> o = options(args, &rest, &error);
    const QString what = rest.value(0), device = rest.value(1);
    if (!error.isEmpty() || !(what == "list" ? rest.size() == 1 : (what == "add" || what == "revoke") && rest.size() == 2))
        return fail(error.isEmpty() ? "kin token add|revoke <device>, or kin token list" : error);
    const QString data = QDir(dataFolder(o.value("data"))).absolutePath();
    QDir().mkpath(data);
    Tokens tokens(data + "/tokens");
    if (what == "list") {
        for (const auto &[name, created] : tokens.list())
            printf("%s  %s\n", qPrintable(name), qPrintable(created.toLocalTime().toString("yyyy-MM-dd HH:mm")));
        return 0;
    }
    if (what == "revoke") {
        if (!tokens.revoke(device))
            return fail(device + " has no token");
        fprintf(stderr, "%s's token no longer works.\n", qPrintable(device));
        return 0;
    }
    const QString token = tokens.add(device, &error);
    if (token.isEmpty())
        return fail(error);
    // The token alone on stdout, so it can go straight into a file.
    printf("%s\n", qPrintable(token));
    fprintf(stderr, "That's %s's token; it isn't shown again. On %s, put it in ~/.config/kin/token (mode 600).\n",
            qPrintable(device), qPrintable(device));
    return 0;
}

int runHealth(const QStringList &args) {
    QStringList rest;
    QString error;
    const QHash<QString, QString> o = options(args, &rest, &error);
    if (!error.isEmpty() || !rest.isEmpty())
        return fail("kin health takes --url URL");
    QString url = o.value("url", ClientSettings::read(ClientSettings::defaultPath()).server);
    if (url.isEmpty())
        url = "http://127.0.0.1:7350";
    QNetworkAccessManager network;
    QNetworkRequest request(QUrl(url + "/health"));
    request.setTransferTimeout(3000);
    QNetworkReply *reply = network.get(request);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    reply->deleteLater();
    const QJsonObject j = QJsonDocument::fromJson(reply->readAll()).object();
    if (!j["ok"].toBool())
        return fail("Kin at " + url + " isn't answering (" + reply->errorString() + ")");
    printf("Kin %s at %s: %d people\n", qPrintable(j["version"].toString()), qPrintable(url), j["people"].toInt());
    return 0;
}

int runBackup(const QStringList &args) {
    QStringList rest;
    QString error;
    const QHash<QString, QString> o = options(args, &rest, &error);
    if (!error.isEmpty() || !rest.isEmpty())
        return fail("kin backup takes --data DIR");
    const QString data = QDir(dataFolder(o.value("data"))).absolutePath();
    if (!QFileInfo(data + "/Kin").isDir())
        return fail("there is no Kin folder in " + data);
    const QString written = backupNow(data, today(), 30, &error);
    if (!error.isEmpty())
        return fail(error);
    if (written.isEmpty())
        printf("Today's backup is there already: %s\n", qPrintable(data + "/backups/" + today().toString(Qt::ISODate)));
    else
        printf("Backed up to %s\n", qPrintable(written));
    return 0;
}
