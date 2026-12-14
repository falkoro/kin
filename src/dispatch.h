#pragma once

#include <memory>

#include "commands.h"
#include "settings.h"

// The one way a client runs a command: on the local folder when no server is
// set, else over HTTP to the server's /api, with this computer's token.
class Dispatch {
public:
    static Dispatch fromEnvironment();
    Dispatch(const ClientSettings &settings, const QString &token, const QString &folder, const QString &lockDirectory);
    Dispatch(Dispatch &&) = default;
    ~Dispatch();

    bool remote() const { return !m_settings.server.isEmpty(); }
    QString where() const;                // "http://127.0.0.1:7350" or the folder
    const ClientSettings &settings() const { return m_settings; }
    Actor actor() const { return m_actor; }
    QString token() const { return m_token; }
    QString lockDirectory() const { return m_lockDirectory; }
    void setActor(const Actor &actor) { m_actor = actor; }

    CommandResult call(const QString &name, const QJsonObject &args, int timeoutMs = 10000);

    static QString tokenPath();           // $XDG_CONFIG_HOME/kin/token
    static Actor defaultActor();          // claude-code inside Claude Code, else $KIN_ACTOR, else cli

private:
    CommandResult callRemote(const QString &name, const QJsonObject &args, int timeoutMs);

    ClientSettings m_settings;
    QString m_token, m_folder, m_lockDirectory;
    Actor m_actor;
    std::unique_ptr<Writer> m_writer;
};
