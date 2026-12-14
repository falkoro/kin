#include "cli.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <cstdio>

#include "dispatch.h"
#include "privatestore.h"

// The core library's resources need loading by hand, outside any namespace.
static void loadCoreResources() { Q_INIT_RESOURCE(core); }

namespace {

QString skillText() {
    loadCoreResources();
    QFile file(":/kin/skill.md");
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

bool save(const QString &path, const QByteArray &data) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

// As Hype does: the skill in ~/.agents/skills/kin, and Claude Code's
// ~/.claude/skills/kin a relative link to it. A real folder there is the
// user's own and stays.
QString installSkill(const QString &home, QStringList *problems) {
    const QString folder = home + "/.agents/skills/kin", link = home + "/.claude/skills/kin";
    if (!QDir().mkpath(folder) || !save(folder + "/SKILL.md", skillText().toUtf8())) {
        *problems << "can't write " + folder + "/SKILL.md";
        return {};
    }
    const QFileInfo existing(link);
    if (existing.exists() && !existing.isSymLink()) {
        *problems << link + " is a folder of its own; Kin left it alone";
        return {};
    }
    QDir().mkpath(home + "/.claude/skills");
    QFile::remove(link);
    if (!QFile::link("../../.agents/skills/kin", link)) {
        *problems << "can't link " + link;
        return {};
    }
    return link;
}

// Claude Code's own Read and Edit tools are kept out of the private folder.
QJsonArray addDenyRules(const QString &home, QStringList *problems) {
    const QString privateFolder = QDir::cleanPath(PrivateStore::defaultDirectory());
    const QString pattern = privateFolder.startsWith(home + '/') ? "~/" + privateFolder.mid(home.size() + 1) + "/**"
                                                                  : '/' + privateFolder + "/**";
    const QStringList rules{"Read(" + pattern + ")", "Edit(" + pattern + ")"};
    const QString path = home + "/.claude/settings.json";

    QJsonObject settings;
    QFile file(path);
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) {
            *problems << "can't read " + path;
            return {};
        }
        const QByteArray data = file.readAll();
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(data, &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            *problems << path + " isn't a JSON object Kin can read; it left it alone. Add " + rules.join(" and ")
                    + " to permissions.deny yourself";
            return {};
        }
        settings = doc.object();
    }
    QJsonObject permissions = settings["permissions"].toObject();
    QJsonArray deny = permissions["deny"].toArray();
    bool changed = false;
    for (const QString &rule : rules) {
        if (!deny.contains(rule)) {
            deny << rule;
            changed = true;
        }
    }
    if (changed) {
        // Qt writes the keys sorted, so the file as it was is kept once.
        if (file.exists() && !QFile::exists(path + ".kin-backup") && !QFile::copy(path, path + ".kin-backup")) {
            *problems << "can't back up " + path;
            return {};
        }
        permissions["deny"] = deny;
        settings["permissions"] = permissions;
        QDir().mkpath(home + "/.claude");
        if (!save(path, QJsonDocument(settings).toJson(QJsonDocument::Indented))) {
            *problems << "can't write " + path;
            return {};
        }
    }
    QJsonArray out;
    for (const QString &rule : rules)
        out << rule;
    return out;
}

int run(const QString &program, const QStringList &args, const QByteArray &input = {}) {
    QProcess p;
    p.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    p.start(program, args);
    p.write(input);
    p.closeWriteChannel();
    if (!p.waitForFinished(30000))
        return -1;
    p.readAllStandardOutput();
    return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}

// Registers Kin's MCP server with Claude Code once, for this user.
QString registerMcp(Dispatch &dispatch, QString *tokenNote, QStringList *problems) {
    const QString claude = QStandardPaths::findExecutable("claude");
    if (claude.isEmpty())
        return "no claude on PATH";
    if (run(claude, {"mcp", "get", "kin"}) == 0)
        return "already there";
    if (dispatch.remote()) {
        // A token the server refuses would be registered for nothing.
        const CommandResult check = dispatch.call("due", {});
        if (!check.error.isEmpty()) {
            *problems << check.error;
            return "not added";
        }
        // The entry goes in on stdin, so the token never shows in a process list.
        const QJsonObject entry{{"type", "http"}, {"url", dispatch.settings().server + "/mcp"},
                                {"headers", QJsonObject{{"Authorization", "Bearer " + dispatch.token()}}}};
        if (run(claude, {"mcp", "add-json", "--scope", "user", "kin", "-"}, QJsonDocument(entry).toJson(QJsonDocument::Compact)) != 0) {
            *problems << "claude mcp add-json didn't take Kin's server; add " + dispatch.settings().server
                    + "/mcp with this computer's token yourself";
            return "not added";
        }
        *tokenNote = "Claude Code keeps this computer's token in ~/.claude.json, readable only by you.";
        return "added";
    }
    const QStringList args{"mcp", "add", "--scope", "user", "kin", "--", QCoreApplication::applicationFilePath(), "mcp"};
    if (run(claude, args) != 0) {
        *problems << "claude mcp add didn't work; run it yourself: claude " + args.join(' ');
        return "not added";
    }
    return "added";
}

} // namespace

int runSkill(const QStringList &args) {
    if (args.isEmpty()) {
        fputs(skillText().toUtf8().constData(), stdout);
        return 0;
    }
    const bool json = args.contains("--json");
    if (args.value(0) != "install" || args.size() > 2 || (args.size() == 2 && !json)) {
        fputs("kin: kin skill prints the skill; kin skill install [--json] installs it\n", stderr);
        return 1;
    }
    const QString home = QDir::homePath();
    QStringList problems;
    QString tokenNote;
    Dispatch dispatch = Dispatch::fromEnvironment();
    const QString link = installSkill(home, &problems);
    const QJsonArray deny = addDenyRules(home, &problems);
    // Without the deny rules in place, Kin isn't added either.
    const QString mcp = deny.isEmpty() ? "not added" : registerMcp(dispatch, &tokenNote, &problems);

    if (json) {
        const QJsonObject result{{"skill", home + "/.agents/skills/kin/SKILL.md"}, {"link", link}, {"deny_rules", deny},
                                 {"mcp", mcp}, {"token_note", tokenNote}};
        fputs(QJsonDocument(result).toJson(QJsonDocument::Indented).constData(), stdout);
    } else {
        QString text = "The skill is in " + home + "/.agents/skills/kin\n";
        if (!deny.isEmpty())
            text += "Claude Code can't read or edit your private notes.\n";
        text += "Kin's MCP server: " + mcp + "\n";
        if (!tokenNote.isEmpty())
            text += tokenNote + "\n";
        fputs(text.toUtf8().constData(), stdout);
    }
    for (const QString &problem : problems)
        fputs(("kin: " + problem + "\n").toUtf8().constData(), stderr);
    return problems.isEmpty() ? 0 : 1;
}
