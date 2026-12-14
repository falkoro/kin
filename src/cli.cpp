#include "cli.h"

#include "agent.h"
#include "dates.h"
#include "mcp.h"
#include "server.h"
#include "shortform.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>
#include <cstdio>

#include "dispatch.h"
#include "privatestore.h"

namespace {

const char *usage =
    "Usage: kin [command] [arguments] [--json]\n"
    "\n"
    "  kin                                 open the window\n"
    "\n"
    "Read:\n"
    "  kin today                           everything the Today screen shows\n"
    "  kin due                             follow-ups due today or late\n"
    "  kin quiet [--limit N]               people past their rhythm, at most 5\n"
    "  kin who <text>                      who a name, email or id means\n"
    "  kin show <person>                   one person\n"
    "  kin search <text>                   lines that mention it\n"
    "  kin people [--kind K]               everyone, with the kinds and their counts\n"
    "  kin changes [--since DATE|ID] [--sentence ID] [--limit N]\n"
    "\n"
    "Write:\n"
    "  kin record <json|->                 an entry, follow-ups and facts in one call\n"
    "  kin log <person> <what> [--type T] [--when W] [--follow-up WHEN WHAT] [--source TEXT]\n"
    "  kin follow-up <person> <when> <what> [--allow-past]\n"
    "  kin fact <person> <key> <value>\n"
    "  kin done <person> <line>            a follow-up by its id or its text\n"
    "  kin snooze <person> <line>\n"
    "  kin not-now <person>                pause their rhythm for a month\n"
    "  kin drop-rhythm <person>\n"
    "  kin clear-deck [--drop]             move late follow-ups to next Monday, or drop them\n"
    "  kin new <name> [--kind K] [--org O] [--email E] [--yes]\n"
    "  kin choose <pending> <person|new|drop>\n"
    "  kin import vcard <file.vcf>         each card waits in To review as a choice\n"
    "  kin import records <file.jsonl> [--title <text>]\n"
    "                                      another system's people, orgs and notes, written at once\n"
    "                                      as one change; on this computer's folder only\n"
    "  kin add-new                         every imported card that matched no one becomes a person\n"
    "  kin seen                            mark To review as read\n"
    "  kin undo [change] [--edit N] [--restore-anyway]\n"
    "  kin merge <keep> <gone>\n"
    "  kin forget <person> --yes\n"
    "  kin lint [--fix]\n"
    "\n"
    "Free text:\n"
    "  kin tell <sentence|-> [--about P]   the short form at once, anything else to the agent\n"
    "  kin jobs [run]                      the agent's jobs, or run the queued ones\n"
    "\n"
    "This computer:\n"
    "  kin private <person>                the path of their private facts file\n"
    "  kin mcp [--scope upkeep]            Kin's tools for an agent, over MCP on stdio\n"
    "  kin skill [install]                 the agent skill, or install it for Claude Code\n"
    "\n"
    "The server:\n"
    "  kin serve [--data DIR] [--port 7350] [--bind 127.0.0.1]\n"
    "  kin token add|revoke <device> [--data DIR], kin token list\n"
    "  kin health [--url URL]\n"
    "  kin backup [--data DIR]             today's copy of the folder, as the server makes each night\n"
    "  kin --help | --version\n"
    "\n"
    "With --json every command prints JSON. Exit 0 on success; 1 with the reason\n"
    "on stderr, or with the JSON on stdout when a write was refused.\n";

// Positional arguments by name; "?" marks an optional one, "..." takes the rest.
const QHash<QString, QStringList> &positionals() {
    static const QHash<QString, QStringList> p = {
        {"due", {}}, {"quiet", {}}, {"who", {"text..."}}, {"show", {"person..."}}, {"search", {"text..."}},
        {"people", {}}, {"today", {}}, {"record", {"payload"}}, {"log", {"person", "what..."}},
        {"follow-up", {"person", "when", "what..."}}, {"fact", {"person", "key", "value..."}},
        {"done", {"person", "line..."}}, {"snooze", {"person", "line..."}}, {"not-now", {"person..."}},
        {"drop-rhythm", {"person..."}}, {"clear-deck", {}}, {"new", {"name..."}}, {"choose", {"pending", "choice"}},
        {"add-new", {}}, {"seen", {}}, {"undo", {"change?"}}, {"changes", {}}, {"merge", {"keep", "gone"}}, {"forget", {"person..."}},
        {"lint", {}},
    };
    return p;
}

const QSet<QString> booleanFlags{"json", "drop", "yes", "fix", "restore-anyway", "allow-past"};
const QSet<QString> numberFlags{"limit", "edit"};

// Text from the records, or from a server, could carry terminal escape
// sequences. None reach the terminal: JSON gets them as \u escapes, text
// loses them.
QString clean(const QString &s, bool json = false) {
    QString r;
    r.reserve(s.size());
    for (const QChar c : s) {
        const ushort u = c.unicode();
        if ((u >= 0x20 && u < 0x7f) || u > 0x9f || c == '\n' || c == '\t')
            r += c;
        else if (json)
            r += QString("\\u%1").arg(u, 4, 16, QChar('0'));
    }
    return r;
}

void out(const QString &text) { fputs(clean(text).toUtf8().constData(), stdout); }
int fail(const QString &message) {
    fputs(("kin: " + clean(message) + "\n").toUtf8().constData(), stderr);
    return 1;
}

QString readStdin() {
    QFile in;
    return in.open(stdin, QIODevice::ReadOnly) ? QString::fromUtf8(in.readAll()) : QString();
}

// argv → the command's JSON arguments, or an error.
std::optional<QJsonObject> parseArgs(const QString &command, const QStringList &args, bool *json, QString *error) {
    QJsonObject o;
    QStringList rest;
    for (int i = 0; i < args.size(); ++i) {
        const QString &a = args[i];
        if (!a.startsWith("--") || a == "--") {
            rest << a;
            continue;
        }
        QString flag = a.mid(2), value;
        const bool inlineValue = flag.contains('=');
        if (inlineValue) {
            value = flag.section('=', 1);
            flag = flag.section('=', 0, 0);
        }
        const QString key = QString(flag).replace('-', '_');
        if (flag == "json") {
            *json = true;
        } else if (flag == "follow-up" && command == "log") {
            if (i + 2 >= args.size()) {
                *error = "--follow-up takes a date and what to do: --follow-up fri \"Send the deck\"";
                return std::nullopt;
            }
            o["follow_up"] = QJsonObject{{"when", args[i + 1]}, {"what", args[i + 2]}};
            i += 2;
        } else if (booleanFlags.contains(flag)) {
            o[key] = inlineValue ? value != "false" : true;
        } else {
            if (!inlineValue) {
                if (i + 1 >= args.size()) {
                    *error = "--" + flag + " needs a value";
                    return std::nullopt;
                }
                value = args[++i];
            }
            if (numberFlags.contains(flag)) {
                bool ok = false;
                o[key] = value.toInt(&ok);
                if (!ok) {
                    *error = "--" + flag + " takes a number";
                    return std::nullopt;
                }
            } else {
                o[key] = value;
            }
        }
    }
    const QStringList names = positionals().value(command);
    for (int i = 0; i < names.size(); ++i) {
        QString name = names[i];
        const bool optional = name.endsWith('?'), restOf = name.endsWith("...");
        name.remove('?').remove("...");
        if (i >= rest.size()) {
            if (optional)
                break;
            *error = "kin " + command + " needs <" + name + ">; see kin --help";
            return std::nullopt;
        }
        o[name] = restOf ? QStringList(rest.mid(i)).join(' ') : rest[i];
    }
    if (rest.size() > names.size() && (names.isEmpty() || !names.last().endsWith("..."))) {
        *error = "kin " + command + " doesn't take \"" + rest[names.size()] + "\"; see kin --help";
        return std::nullopt;
    }
    if (command == "record") {
        const QString text = o["payload"].toString() == "-" ? readStdin() : o["payload"].toString();
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &parseError);
        if (!doc.isObject()) {
            *error = "the record isn't a JSON object: " + (parseError.error ? parseError.errorString() : QString("not an object"));
            return std::nullopt;
        }
        o = doc.object();
    }
    return o;
}

QString personLine(const QJsonObject &p) {
    QString s = p["name"].toString();
    const QString org = p["org"].toObject()["name"].toString();
    if (!org.isEmpty())
        s += ", " + org;
    return s;
}

QString dueLine(const QJsonObject &d) {
    const int late = d["late_days"].toInt();
    return d["due_words"].toString() + "  " + d["person"].toObject()["name"].toString() + ": " + d["text"].toString()
           + (late > 0 ? QString(" (%1 day%2 late)").arg(late).arg(late == 1 ? "" : "s") : QString()) + "\n";
}

QString quietLine(const QJsonObject &q) {
    const QJsonObject last = q["last"].toObject();
    return q["person"].toObject()["name"].toString() + ": last " + last["type"].toString() + " " + last["date"].toString()
           + QString(", %1 days ago (%2)").arg(q["days_since"].toInt()).arg(q["rhythm_words"].toString()) + "\n";
}

QString changeLine(const QJsonObject &c) {
    return c["at"].toString().left(16).replace('T', ' ') + "  " + c["actor"].toString() + "  " + c["status"].toString() + "  "
           + c["echo"].toString(c["op"].toString()) + (c["undone"].toBool() ? " (undone)" : "") + "  " + c["id"].toString() + "\n";
}

// What a person reads without --json.
QString text(const QString &command, const QJsonObject &j) {
    QString s;
    if (command == "due" || command == "today") {
        const QJsonArray due = j[command == "due" ? "due" : "owed"].toArray();
        for (const QJsonValue &v : due)
            s += dueLine(v.toObject());
        if (due.isEmpty())
            s += "Nothing is due.\n";
        if (command == "due")
            return s;
        for (const QJsonValue &v : j["quiet"].toArray())
            s += "Going quiet: " + quietLine(v.toObject());
        for (const QJsonValue &v : j["waiting"].toArray())
            s += "Waiting: " + v.toObject()["echo"].toString() + "  " + v.toObject()["id"].toString() + "\n";
        const int review = j["counts"].toObject()["review"].toInt();
        if (review)
            s += QString("%1 change%2 to review (kin changes)\n").arg(review).arg(review == 1 ? "" : "s");
        return s;
    }
    if (command == "quiet") {
        for (const QJsonValue &v : j["quiet"].toArray())
            s += quietLine(v.toObject());
        return s.isEmpty() ? "No one is going quiet.\n" : s;
    }
    if (command == "who") {
        if (j["found"].toString() == "one")
            return personLine(j["person"].toObject()) + " (" + j["person"].toObject()["id"].toString() + ")\n";
        for (const QJsonValue &v : j["candidates"].toArray())
            s += "  " + personLine(v.toObject()) + " (" + v.toObject()["id"].toString() + ", " + v.toObject()["why"].toString() + ")\n";
        return s.isEmpty() ? "No one in Kin matches that.\n" : "Could be:\n" + s;
    }
    if (command == "show") {
        s += personLine(j) + (j["kind"].toString().isEmpty() ? QString() : " (" + j["kind"].toString() + ")") + "\n";
        for (const QJsonValue &v : j["emails"].toArray())
            s += "  " + v.toString() + "\n";
        if (!j["rhythm_words"].toString().isEmpty())
            s += "  " + j["rhythm_words"].toString() + "\n";
        const QJsonObject q = j["quoted"].toObject();
        s += "\nNext\n";
        for (const QJsonValue &v : q["next"].toArray()) {
            const QJsonObject t = v.toObject();
            s += QString("  [%1] %2 %3\n").arg(t["state"].toString() == "done" ? "x" : t["state"].toString() == "dropped" ? "-" : " ",
                                               t["due_words"].toString(), t["text"].toString());
        }
        s += "\nFacts\n";
        for (const QJsonValue &v : q["facts"].toArray())
            s += "  " + v.toObject()["key"].toString() + ": " + v.toObject()["value"].toString() + "\n";
        s += "\nTimeline\n";
        for (const QJsonValue &v : q["timeline"].toArray())
            s += "  " + v.toObject()["date"].toString() + " " + v.toObject()["type"].toString() + ": " + v.toObject()["text"].toString() + "\n";
        if (!q["notes"].toString().trimmed().isEmpty())
            s += "\nNotes\n" + q["notes"].toString().trimmed() + "\n";
        return s;
    }
    if (command == "search") {
        for (const QJsonValue &v : j["hits"].toArray())
            s += v.toObject()["person"].toObject()["name"].toString() + ": " + v.toObject()["line"].toString() + "\n";
        return s.isEmpty() ? "Nothing found.\n" : s;
    }
    if (command == "people") {
        for (const QJsonValue &v : j["people"].toArray()) {
            const QJsonObject p = v.toObject();
            s += personLine(p) + (p["kind"].toString().isEmpty() ? QString() : " (" + p["kind"].toString() + ")");
            if (p.contains("next"))
                s += "; next " + p["next"].toObject()["due"].toString() + ": " + p["next"].toObject()["text"].toString();
            s += "\n";
        }
        return s.isEmpty() ? "No one in Kin yet.\n" : s;
    }
    if (command == "changes") {
        for (const QJsonValue &v : j["changes"].toArray())
            s += changeLine(v.toObject());
        return s.isEmpty() ? "No changes.\n" : s;
    }
    if (command == "lint") {
        for (const QJsonValue &v : j["fixed"].toArray())
            s += "Fixed " + v.toString() + "\n";
        for (const QJsonValue &v : j["problems"].toArray()) {
            const QJsonObject p = v.toObject();
            s += p["file"].toString() + (p["line"].toInt() ? ":" + QString::number(p["line"].toInt()) : QString()) + ": " + p["message"].toString() + "\n";
        }
        return s.isEmpty() ? "No problems.\n" : s;
    }
    // A write's result.
    const QString status = j["status"].toString();
    if (status == "applied" || status == "already_recorded")
        return j["echo"].toString() + "\n";
    if (status == "pending") {
        s = j["echo"].toString() + "\n";
        for (const QJsonValue &v : j["candidates"].toArray())
            s += "  " + personLine(v.toObject()) + " (" + v.toObject()["id"].toString() + ")\n";
        return s + "Choose with: kin choose " + j["pending"].toString() + " <id|new|drop>\n";
    }
    if (status == "conflict") {
        s = "Not undone: the line changed since. " + j["reason"].toString() + "\n";
        for (const QJsonValue &v : j["candidates"].toArray())
            s += "  now:  " + v.toObject()["now"].toString() + "\n  undo: " + v.toObject()["undo"].toString() + "\n";
        return s + "Undo anyway with --restore-anyway.\n";
    }
    if (!status.isEmpty())
        return status.left(1).toUpper() + status.mid(1) + ": " + j["reason"].toString() + "\n";
    return QString::fromUtf8(QJsonDocument(j).toJson(QJsonDocument::Indented));
}

// Private facts stay on this computer: only the path is ever printed.
int privateCommand(Dispatch &dispatch, const QStringList &args) {
    if (args.isEmpty())
        return fail("kin private needs <person>; see kin --help");
    const CommandResult r = dispatch.call("show", {{"person", args.join(' ')}});
    if (r.code)
        return fail(r.error);
    PrivateStore store(PrivateStore::defaultDirectory());
    const QString path = store.ensure(r.json["id"].toString(), r.json["name"].toString());
    if (path.isEmpty())
        return fail("can't make the private file in " + PrivateStore::defaultDirectory());
    out(path + "\n");
    return 0;
}

QString printed(const QJsonObject &j, bool json, const QString &text) {
    return json ? clean(QString::fromUtf8(QJsonDocument(j).toJson(QJsonDocument::Indented)), true) : text;
}

QString jobLine(const Job &j) {
    const QString state = j.status == "done" ? j.outcome : j.status;
    return j.id + "  " + state + "  " + j.sentence.simplified().left(60) + (j.reply.isEmpty() ? "" : "\n    " + j.reply.simplified()) + "\n";
}

// A sentence typed into Kin: the short form is recorded at once; anything
// else becomes a job for the agent, and this waits for it.
int tellCommand(Dispatch &dispatch, const QStringList &args) {
    bool json = false;
    QString about;
    QStringList words;
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] == "--json")
            json = true;
        else if (args[i] == "--about" && i + 1 < args.size())
            about = args[++i];
        else if (args[i].startsWith("--"))
            return fail("kin tell takes a sentence, --about <person> and --json");
        else
            words << args[i];
    }
    const QString sentence = (words == QStringList{"-"} ? readStdin() : words.join(' ')).trimmed();
    if (sentence.isEmpty() || sentence.size() > 2000)
        return fail("kin tell needs a sentence of 1 to 2000 characters");

    if (const ShortForm form = parseShortForm(sentence, today(), about); form.ok) {
        const CommandResult r = dispatch.call("record", form.payload);
        if (!r.error.isEmpty())
            return fail(r.error);
        out(printed(r.json, json, text("record", r.json)));
        return r.code;
    }

    AgentJobs jobs;
    const QString id = jobs.enqueue(sentence, about);
    if (id.isEmpty())
        return fail("can't write the job in " + AgentJobs::defaultDirectory());
    // runQueue returns at once while another runner holds the queue; trying
    // again each time covers a runner that let go just after this job came.
    while (true) {
        jobs.runQueue(QCoreApplication::applicationFilePath(), dispatch.settings(), dispatch, today());
        const std::optional<Job> job = jobs.job(id);
        if (!job)
            return fail("the job " + id + " is gone");
        if (job->status == "done") {
            out(printed(job->toJson(), json, jobLine(*job)));
            return job->outcome == "applied" || job->outcome == "asked" ? 0 : 1;
        }
        QThread::msleep(250);
    }
}

// Another system's records, as JSON Lines (see Writer::importRecords). They
// are written straight into the folder, not sent to a server: an import this
// size outgrows a request, and it is the operator's own, not an agent's.
int importRecords(Dispatch &dispatch, QStringList rest, bool json) {
    QString title;
    if (const qsizetype t = rest.indexOf("--title"); t >= 0 && t + 1 < rest.size()) {
        title = rest[t + 1];
        rest.remove(t, 2);
    }
    if (rest.size() != 1)
        return fail("kin import records takes <file.jsonl> [--title <text>]");
    if (dispatch.remote())
        return fail("kin import records writes Kin's folder itself; run it where the folder is, with no server set");
    QFile file(rest[0]);
    if (!file.open(QIODevice::ReadOnly))
        return fail("can't read " + rest[0] + ": " + file.errorString());
    QVector<QJsonObject> items;
    for (int n = 1; !file.atEnd(); ++n) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty())
            continue;
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &error);
        if (!doc.isObject())
            return fail(QString("line %1 of %2 isn't a JSON object").arg(n).arg(rest[0]));
        items << doc.object();
    }
    const QString name = QFileInfo(rest[0]).fileName();
    Writer writer(dispatch.where(), hostName(), dispatch.lockDirectory());
    const Result r = writer.importRecords(items, title.isEmpty() ? "Imported from " + name : title, name, dispatch.actor(), today());
    if (r.status == "error")
        return fail(r.reason);
    out(printed(r.toJson(), json, (r.echo.isEmpty() ? r.reason : r.echo) + "\n"));
    return r.ok() ? 0 : 1;
}

// The file is read here, on the client: only the cards go to Kin, so a
// server never opens a file.
int importCommand(Dispatch &dispatch, const QStringList &args) {
    const bool json = args.contains("--json");
    QStringList rest = args;
    rest.removeAll("--json");
    if (rest.value(0) == "records")
        return importRecords(dispatch, rest.mid(1), json);
    if (rest.size() != 2 || rest[0] != "vcard")
        return fail("kin import takes vcard <file.vcf> or records <file.jsonl>");
    QFile file(rest[1]);
    if (!file.open(QIODevice::ReadOnly))
        return fail("can't read " + rest[1] + ": " + file.errorString());
    QStringList problems;
    const QVector<Card> cards = readVcards(file.readAll(), &problems);
    for (const QString &problem : std::as_const(problems))
        fail(problem);
    if (cards.isEmpty())
        return 1;
    QJsonArray list;
    for (const Card &c : cards)
        list << c.toJson();
    const CommandResult r = dispatch.call("import", {{"cards", list}, {"file", QFileInfo(rest[1]).fileName()}});
    if (!r.error.isEmpty())
        return fail(r.error);
    out(printed(r.json, json, r.json["echo"].toString() + "\n"));
    return r.code;
}

int jobsCommand(Dispatch &dispatch, const QStringList &args) {
    const bool json = args.contains("--json");
    AgentJobs jobs;
    if (args.value(0) == "run") {
        jobs.runQueue(QCoreApplication::applicationFilePath(), dispatch.settings(), dispatch, today());
        return 0;
    }
    if (!args.isEmpty() && args != QStringList{"--json"})
        return fail("kin jobs takes run or --json");
    QJsonArray list;
    QString lines;
    for (const Job &j : jobs.jobs()) {
        list << j.toJson();
        lines += jobLine(j);
    }
    out(printed({{"jobs", list}}, json, lines.isEmpty() ? "No jobs.\n" : lines));
    return 0;
}

} // namespace

bool wantsWindow(const QStringList &args) {
    if (!args.isEmpty() && args.first() != "open")
        return false;
    return qEnvironmentVariableIsSet("WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("DISPLAY")
        || qEnvironmentVariableIsSet("QT_QPA_PLATFORM");
}

bool isCommand(const QStringList &args) {
    return !args.isEmpty() && (positionals().contains(args.first()) || QStringList{"private", "tell", "import", "jobs", "skill", "mcp", "serve", "token", "health", "backup"}.contains(args.first()));
}

int runCli(const QStringList &args) {
    const QString command = args.value(0);
    if (command == "--version") {
        out(QString("kin %1\n").arg(KIN_VERSION));
        return 0;
    }
    if (command == "--help" || command == "help") {
        out(usage);
        return 0;
    }
    if (!isCommand(args)) {
        if (!command.isEmpty() && command != "open")
            fail("there is no command \"" + command + "\"");
        fputs(usage, stderr);
        return 1;
    }
    if (command == "mcp")
        return runMcp(args.mid(1));
    if (command == "skill")
        return runSkill(args.mid(1));
    if (command == "serve")
        return runServe(args.mid(1));
    if (command == "token")
        return runToken(args.mid(1));
    if (command == "health")
        return runHealth(args.mid(1));
    if (command == "backup")
        return runBackup(args.mid(1));
    Dispatch dispatch = Dispatch::fromEnvironment();
    if (command == "private")
        return privateCommand(dispatch, args.mid(1));
    if (command == "tell")
        return tellCommand(dispatch, args.mid(1));
    if (command == "jobs")
        return jobsCommand(dispatch, args.mid(1));
    if (command == "import")
        return importCommand(dispatch, args.mid(1));

    bool json = false;
    QString error;
    const std::optional<QJsonObject> parsed = parseArgs(command, args.mid(1), &json, &error);
    if (!parsed)
        return fail(error);
    const CommandResult r = dispatch.call(command, *parsed);
    if (!r.error.isEmpty())
        return fail(r.error);

    // The private file follows a merge or a forget made from this computer.
    // A server's answer moves or deletes only the files of the ids typed
    // here, so a server that answers wrongly can't touch anyone else's.
    if (r.code == 0 && r.json["status"].toString() == "applied") {
        PrivateStore store(PrivateStore::defaultDirectory());
        const auto typed = [&](const QString &key, const QString &id) { return !dispatch.remote() || (*parsed)[key].toString() == id; };
        const QString keep = r.json["keep"].toString(), gone = r.json["gone"].toString(), forgot = r.json["forgot"].toString();
        if (command == "merge" && typed("keep", keep) && typed("gone", gone))
            store.move(gone, keep);
        else if (command == "forget" && typed("person", forgot))
            store.remove(forgot);
        else if (command == "forget" && QFile::exists(store.path(forgot)))
            fail("your private notes on them stay on this computer, in " + store.path(forgot) + "; delete that file to drop them too");
    }
    out(printed(r.json, json, text(command, r.json)));
    return r.code;
}
