#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <optional>

#include "dispatch.h"

// One sentence typed into Kin that the short form didn't cover, for the agent.
struct Job {
    QString id, sentence, about;
    QString status = "queued";   // queued, running, done
    QString outcome;             // applied, asked, partial, not_logged_in, rate_limited, failed, timeout
    QString reply;               // what the agent said, in one or two sentences
    QDateTime queued, started, finished;
    int writes = 0;
    QJsonObject toJson() const;
    static Job fromJson(const QJsonObject &);
};

// The client's queue: jobs/<id>.json, 0600, in Kin's state folder. One job
// runs at a time, whoever started it: a kin tell, or the window's runner.
class AgentJobs {
public:
    explicit AgentJobs(const QString &stateDirectory = defaultDirectory());
    static QString defaultDirectory();   // $XDG_STATE_HOME/kin

    QString enqueue(const QString &sentence, const QString &about);
    QVector<Job> jobs() const;           // newest first
    std::optional<Job> job(const QString &id) const;
    bool runnerActive() const;
    // While holding jobs.lock: runs queued jobs oldest first, one at a time,
    // then returns. Returns at once when another runner holds the lock.
    void runQueue(const QString &kin, const ClientSettings &, Dispatch &, QDate today);

    static QJsonObject mcpConfig(const Dispatch &, const QString &kin, const QString &sentenceId, const QString &token);
    static QStringList arguments(const ClientSettings &, const QString &mcpConfigPath, const QString &systemPrompt);
    static QString systemPrompt(QDate today, const QString &timezone, const QString &aboutLine);
    static QString outcome(const QByteArray &streamJson, int writes, int exitCode, QString *reply);

private:
    void run(Job &job, const QString &kin, const ClientSettings &, Dispatch &, QDate today);
    bool save(const Job &job) const;
    QString m_dir;
};
