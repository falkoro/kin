#pragma once

#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QUrlQuery>
#include <functional>

class QTcpServer;
class QTcpSocket;

struct Request {
    QByteArray method, path;
    QUrlQuery query;
    QHash<QByteArray, QByteArray> headers;   // names in lower case
    QByteArray body;
};

struct Response {
    int status = 200;
    QByteArray type = "application/json", body;
    QList<QPair<QByteArray, QByteArray>> headers;
};

// ponytail: HTTP/1.1 with Content-Length bodies only, which is all a client
// on loopback or behind a tunnel sends. Anything that could be read two
// ways (Transfer-Encoding, two Content-Length headers, a folded header) is
// refused rather than guessed at.
class HttpServer : public QObject {
    Q_OBJECT
public:
    explicit HttpServer(QObject *parent = nullptr);
    bool listen(const QHostAddress &address, quint16 port, std::function<Response(const Request &)> handler);
    quint16 port() const;

    static constexpr int maxHeaders = 16 * 1024;
    static constexpr qint64 maxBody = 8 * 1024 * 1024;
    static constexpr int requestTimeoutMs = 10000;

private:
    void serve(QTcpSocket *socket);
    QTcpServer *m_server;
    std::function<Response(const Request &)> m_handler;
};

// The device tokens, one per line: "<device> <sha256 hex> <created>". Only
// the hash is kept; the token itself is shown once, when it's made.
class Tokens {
public:
    explicit Tokens(const QString &file);
    QString add(const QString &device, QString *error);     // the token, or "" with the reason
    bool revoke(const QString &device);
    QVector<QPair<QString, QDateTime>> list() const;
    QString device(const QByteArray &bearer) const;         // "" when unknown or revoked

private:
    struct Line { QString device; QByteArray hash; QDateTime created; };
    QVector<Line> read() const;
    bool write(const QVector<Line> &lines) const;
    QString m_file;
};

int runServe(const QStringList &args);    // kin serve [--data DIR] [--port 7350] [--bind 127.0.0.1]
int runToken(const QStringList &args);    // kin token add|list|revoke <device> [--data DIR]
int runHealth(const QStringList &args);   // kin health [--url U]
