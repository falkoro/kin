#include "agent.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QLockFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimeZone>

namespace {

QString iso(const QDateTime &t) { return t.isValid() ? t.toString(Qt::ISODate) : QString(); }

// A file only this user can read: made 0600 first, then replaced atomically,
// which keeps the mode.
bool writePrivate(const QString &path, const QByteArray &data) {
    if (!QFile::exists(path)) {
        QFile create(path);
        if (!create.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return false;
    }
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

// A job file counts only once it holds its own id: enqueue creates it empty
// a moment before writing it, and a runner reading it then must not start a
// job with no sentence. The *.mcp.json configs fail the same test.
std::optional<Job> readJob(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    Job job = Job::fromJson(QJsonDocument::fromJson(file.readAll()).object());
    if (job.id.isEmpty() || job.id + ".json" != QFileInfo(path).fileName())
        return std::nullopt;
    return job;
}

} // namespace

QJsonObject Job::toJson() const {
    return {{"id", id}, {"sentence", sentence}, {"about", about}, {"status", status}, {"outcome", outcome}, {"reply", reply},
            {"queued", iso(queued)}, {"started", iso(started)}, {"finished", iso(finished)}, {"writes", writes}};
}

Job Job::fromJson(const QJsonObject &o) {
    Job j;
    j.id = o["id"].toString();
    j.sentence = o["sentence"].toString();
    j.about = o["about"].toString();
    j.status = o["status"].toString("queued");
    j.outcome = o["outcome"].toString();
    j.reply = o["reply"].toString();
    j.queued = QDateTime::fromString(o["queued"].toString(), Qt::ISODate);
    j.started = QDateTime::fromString(o["started"].toString(), Qt::ISODate);
    j.finished = QDateTime::fromString(o["finished"].toString(), Qt::ISODate);
    j.writes = o["writes"].toInt();
    return j;
}

AgentJobs::AgentJobs(const QString &stateDirectory) : m_dir(stateDirectory + "/jobs") {
    QDir().mkpath(m_dir);
    QFile::setPermissions(m_dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

QString AgentJobs::defaultDirectory() { return QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/kin"; }

bool AgentJobs::save(const Job &job) const {
    return writePrivate(m_dir + '/' + job.id + ".json", QJsonDocument(job.toJson()).toJson(QJsonDocument::Indented));
}

QString AgentJobs::enqueue(const QString &sentence, const QString &about) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    Job job;
    job.queued = QDateTime::currentDateTime();
    job.id = "j-" + job.queued.toString("yyyyMMdd-HHmmss-");
    for (int i = 0; i < 4; ++i)
        job.id += QChar(alphabet[QRandomGenerator::global()->bounded(36)]);
    job.sentence = sentence;
    job.about = about;
    return save(job) ? job.id : QString();
}

QVector<Job> AgentJobs::jobs() const {
    QVector<Job> out;
    for (const QFileInfo &info : QDir(m_dir).entryInfoList({"j-*.json"}, QDir::Files))
        if (const std::optional<Job> job = readJob(info.filePath()))
            out << *job;
    std::sort(out.begin(), out.end(), [](const Job &a, const Job &b) { return a.queued != b.queued ? a.queued > b.queued : a.id > b.id; });
    return out;
}

std::optional<Job> AgentJobs::job(const QString &id) const {
    return id.contains('/') ? std::nullopt : readJob(m_dir + '/' + id + ".json");
}

bool AgentJobs::runnerActive() const {
    QLockFile lock(m_dir + "/jobs.lock");
    lock.setStaleLockTime(0);   // a job runs for minutes; only a dead runner's lock is stale
    if (!lock.tryLock(0))
        return true;
    lock.unlock();
    return false;
}

void AgentJobs::runQueue(const QString &kin, const ClientSettings &settings, Dispatch &dispatch, QDate today) {
    QLockFile lock(m_dir + "/jobs.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0))
        return;
    // Holding the lock, nothing else is running: a job still marked running
    // belonged to a runner that was stopped, and its config file, which
    // holds the token, goes too.
    for (const QFileInfo &left : QDir(m_dir).entryInfoList({"*.mcp.json"}, QDir::Files))
        QFile::remove(left.filePath());
    for (Job &j : jobs()) {
        if (j.status == "running") {
            j.status = "done", j.outcome = "failed", j.reply = "The run was interrupted.";
            j.finished = QDateTime::currentDateTime();
            save(j);
        }
    }
    while (true) {
        const QVector<Job> all = jobs();
        auto next = std::find_if(all.crbegin(), all.crend(), [](const Job &j) { return j.status == "queued"; });
        if (next == all.crend())
            return;
        Job job = *next;
        run(job, kin, settings, dispatch, today);
    }
}

void AgentJobs::run(Job &job, const QString &kin, const ClientSettings &settings, Dispatch &dispatch, QDate today) {
    job.status = "running";
    job.started = QDateTime::currentDateTime();
    save(job);
    const auto finish = [&](const QString &outcome, const QString &reply) {
        job.status = "done", job.outcome = outcome, job.reply = reply;
        job.finished = QDateTime::currentDateTime();
        save(job);
    };

    // With a server, the server keeps the sentence and stamps it on every
    // write; locally, kin mcp reads it from this job's file.
    QString sentenceId = job.id;
    if (dispatch.remote()) {
        const CommandResult r = dispatch.call("sentence", {{"text", job.sentence}, {"about", job.about}});
        if (!r.error.isEmpty() || r.json["sentence"].toString().isEmpty())
            return finish("failed", "Kin's server didn't take the sentence: " + r.error);
        sentenceId = r.json["sentence"].toString();
    }
    const QString config = m_dir + '/' + job.id + ".mcp.json";
    if (!writePrivate(config, QJsonDocument(mcpConfig(dispatch, kin, sentenceId, dispatch.token())).toJson()))
        return finish("failed", "Can't write " + config);

    const QString aboutLine = job.about.isEmpty() ? QString()
        : "The sentence was typed on " + job.about + "'s page in Kin: it is about them unless it names someone else.";
    QProcess agent;
    agent.setProgram(settings.agent);
    agent.setArguments(arguments(settings, config, systemPrompt(today, QString::fromUtf8(QTimeZone::systemTimeZoneId()), aboutLine)));
    agent.setWorkingDirectory(m_dir);
    agent.start();
    if (!agent.waitForStarted(10000)) {
        QFile::remove(config);
        return finish("failed", "Can't start " + settings.agent + ": " + agent.errorString());
    }
    agent.write(job.sentence.toUtf8());
    agent.closeWriteChannel();
    const int seconds = qEnvironmentVariableIsSet("KIN_AGENT_TIMEOUT") ? qEnvironmentVariableIntValue("KIN_AGENT_TIMEOUT") : 120;
    const bool done = agent.waitForFinished(seconds * 1000);
    if (!done) {
        agent.kill();
        agent.waitForFinished(5000);
    }
    QFile::remove(config);   // it holds the token

    const CommandResult changes = dispatch.call("changes", {{"sentence", sentenceId}, {"limit", 1000}});
    for (const QJsonValue &c : changes.json["changes"].toArray()) {
        if (c.toObject()["status"].toString() == "applied")
            ++job.writes;
    }
    if (!done)
        return finish("timeout", QString("The agent took over %1 seconds and was stopped.").arg(seconds));
    QString reply;
    const QString outcome = AgentJobs::outcome(agent.readAllStandardOutput(), job.writes,
                                               agent.exitStatus() == QProcess::NormalExit ? agent.exitCode() : -1, &reply);
    // A login can come from the settings Kin skips (an API key helper, say),
    // so the reply names the way back to the plain invocation.
    if (outcome == "not_logged_in")
        reply = settings.ownSettings
            ? "Claude Code isn't logged in. Run claude in a terminal and log in."
            : "Claude Code isn't logged in for Kin. Run claude in a terminal and log in. Kin starts it without your "
              "Claude Code settings and hooks; if claude -p works in a terminal but not here, your login comes from "
              "those settings: set own_settings = true under [agent] in ~/.config/kin/kin.toml.";
    finish(outcome, reply);
}

QJsonObject AgentJobs::mcpConfig(const Dispatch &dispatch, const QString &kin, const QString &sentenceId, const QString &token) {
    QJsonObject server;
    if (dispatch.remote())
        server = {{"type", "http"}, {"url", dispatch.settings().server + "/mcp?sentence=" + sentenceId},
                  {"headers", QJsonObject{{"Authorization", "Bearer " + token}}}};
    else
        server = {{"command", kin}, {"args", QJsonArray{"mcp", "--sentence", sentenceId}}};
    return {{"mcpServers", QJsonObject{{"kin", server}}}};
}

QStringList AgentJobs::arguments(const ClientSettings &settings, const QString &mcpConfigPath, const QString &systemPrompt) {
    // The sentence goes in on stdin, never here, where any process can read it.
    // The user's own settings are skipped: their hooks would add start-up time
    // to every job and their own text to what the agent reads.
    QStringList a{"-p"};
    if (!settings.ownSettings)
        a << "--setting-sources" << "";
    a << QStringList{"--strict-mcp-config", "--mcp-config", mcpConfigPath, "--tools", "", "--allowedTools", "mcp__kin__*",
                     "--no-session-persistence", "--output-format", "stream-json", "--verbose", "--model", settings.model,
                     "--append-system-prompt", systemPrompt};
    // A budget only means something when the key pays per call.
    if (qEnvironmentVariableIsSet("ANTHROPIC_API_KEY"))
        a << "--max-budget-usd" << QString::number(settings.maxBudgetUsd);
    return a;
}

QString AgentJobs::systemPrompt(QDate today, const QString &timezone, const QString &aboutLine) {
    QString p = "Today is " + QLocale(QLocale::English).toString(today, "dddd d MMMM yyyy") + " (" + timezone + ").\n"
        "You file what the user typed into Kin, their personal CRM. The message is that sentence, exactly as typed.\n"
        "- Use only Kin's tools.\n"
        "- Make one record call per person, with the entry, follow-ups and facts together.\n"
        "- Write only what the sentence states: no guesses, no advice.\n"
        "- Dates are relative to today, and a follow-up is never in the past.\n"
        "- If record answers pending, stop there: the user chooses in Kin.\n"
        "- Don't ask questions. If you can't act, say why in one sentence.\n"
        "- When you're done, say what you filed in one sentence.\n";
    if (!aboutLine.isEmpty())
        p += aboutLine + '\n';
    return p;
}

QString AgentJobs::outcome(const QByteArray &streamJson, int writes, int exitCode, QString *reply) {
    std::optional<QJsonObject> result;
    for (const QByteArray &line : streamJson.split('\n')) {
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        if (o["type"].toString() == "result")
            result = o;
    }
    if (!result) {
        *reply = "The agent stopped without an answer.";
        return writes > 0 ? "partial" : "failed";
    }
    const QString text = (*result)["result"].toString().trimmed();
    *reply = text.left(600);
    const bool error = (*result)["is_error"].toBool() || exitCode != 0 || (*result)["subtype"].toString().startsWith("error");
    if (!error)
        return writes > 0 ? "applied" : "asked";
    const QString lower = text.toLower();
    for (const char *s : {"not logged in", "/login", "invalid api key", "authenticat"}) {
        if (lower.contains(s))
            return "not_logged_in";
    }
    for (const char *s : {"rate limit", "429", "usage limit", "overloaded"}) {
        if (lower.contains(s))
            return "rate_limited";
    }
    return writes > 0 ? "partial" : "failed";
}
