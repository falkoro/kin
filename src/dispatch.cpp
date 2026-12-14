#include "dispatch.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include "dates.h"
#include "journal.h"

Dispatch Dispatch::fromEnvironment() {
    const ClientSettings settings = ClientSettings::read(ClientSettings::defaultPath());
    QString token = qEnvironmentVariable("KIN_TOKEN").trimmed();
    if (token.isEmpty()) {
        QFile file(tokenPath());
        if (file.open(QIODevice::ReadOnly))
            token = QString::fromUtf8(file.readAll()).trimmed();
    }
    QString folder = qEnvironmentVariable("KIN_DIR");
    if (folder.isEmpty())
        folder = QDir::homePath() + "/Kin";
    return Dispatch(settings, token, folder, QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/kin");
}

Dispatch::Dispatch(const ClientSettings &settings, const QString &token, const QString &folder, const QString &lockDirectory)
    : m_settings(settings), m_token(token), m_folder(folder), m_lockDirectory(lockDirectory), m_actor(defaultActor()) {}

Dispatch::~Dispatch() = default;

QString Dispatch::where() const { return remote() ? m_settings.server : m_folder; }

QString Dispatch::tokenPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/kin/token";
}

Actor Dispatch::defaultActor() {
    Actor a;
    a.client = qEnvironmentVariable("CLAUDECODE") == "1" ? "claude-code"
               : qEnvironmentVariableIsSet("KIN_ACTOR") ? qEnvironmentVariable("KIN_ACTOR")
                                                        : "cli";
    a.device = hostName();
    return a;
}

CommandResult Dispatch::call(const QString &name, const QJsonObject &args, int timeoutMs) {
    if (remote())
        return callRemote(name, args, timeoutMs);
    if (!m_writer) {
        // The first write makes the folder, with the default kinds written out
        // so every window can name them in its own language.
        if (isWrite(name) && !QFile::exists(m_folder + "/kin.toml")) {
            QDir().mkpath(m_folder);
            QSaveFile file(m_folder + "/kin.toml");
            if (file.open(QIODevice::WriteOnly)) {
                file.write(FolderSettings::defaults().toUtf8());
                file.commit();
            }
        }
        m_writer = std::make_unique<Writer>(m_folder, hostName(), m_lockDirectory);
    }
    Context context{*m_writer, m_actor, today()};
    return runCommand(name, args, context);
}

CommandResult Dispatch::callRemote(const QString &name, const QJsonObject &args, int timeoutMs) {
    const QString host = QUrl(m_settings.server).host();
    if (m_token.isEmpty())
        return CommandResult::fail("this computer has no token for Kin at " + host + "; on the server run kin token add <name>, "
                                   "and put what it prints in " + tokenPath());
    QNetworkAccessManager network;
    QNetworkRequest request(QUrl(m_settings.server + "/api/" + name));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    request.setRawHeader("Kin-Client", m_actor.client.toUtf8());
    request.setTransferTimeout(timeoutMs);
    QNetworkReply *reply = network.post(request, QJsonDocument(args).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QJsonObject json = QJsonDocument::fromJson(reply->readAll()).object();
    if (status == 200)
        return {0, json, {}};
    if (status == 422)
        return {1, json, {}};
    if (status == 401)
        return CommandResult::fail("this computer's token was refused; add one on the server with kin token add");
    if (status == 400 || status == 404)
        return CommandResult::fail(json["error"].toString("Kin at " + host + " didn't understand the request"));
    if (status == 0)
        return CommandResult::fail("can't reach Kin at " + m_settings.server + " (" + reply->errorString() + ")");
    return CommandResult::fail(QString("Kin at %1 answered %2").arg(host).arg(status));
}
