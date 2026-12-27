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
#include <QProcess>
#include <QThread>
#include <cstdio>
#include <termios.h>
#include <unistd.h>

#include "dispatch.h"
#include "mail.h"
#include "outbound.h"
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
    "Outreach and e-mail:\n"
    "  kin outreach [--status S]           who is to contact, contacted, replied or not interested\n"
    "  kin set-outreach <person> <status|none>\n"
    "  kin draft <person> --subject S [--to ADDRESS] <text|->\n"
    "  kin outbox [draft]                  the drafts waiting, or one in full\n"
    "  kin change-draft <draft> [--to ADDRESS] [--subject S] [--text TEXT|-]\n"
    "  kin drop-draft <draft>\n"
    "  kin preview <draft>                 the mail as it would go, in your browser\n"
    "  kin send <draft>                    send one; only you, in a terminal, after reading it\n"
    "  kin signature                       the signature under every mail\n"
    "  kin signature set [--name N] [--role R] [--organisation O] [--phone P] [--email E]\n"
    "                    [--website W] [--address A] [--note T] [--accent #RRGGBB] [--image ID]\n"
    "  kin signature set <json|->          a layout of your own (docs/signature.md)\n"
    "  kin signature image <id> <file>     add or replace a picture: PNG, JPEG or GIF\n"
    "  kin signature remove-image <id>\n"
    "  kin signature preview [json|-]      in your browser, without saving it\n"
    "  kin signature reset | schema\n"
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
        {"lint", {}}, {"outreach", {}}, {"set-outreach", {"person", "status..."}}, {"outbox", {"draft?"}},
        {"draft", {"person", "text..."}}, {"change-draft", {"draft"}}, {"drop-draft", {"draft"}},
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
    if ((command == "draft" || command == "change-draft") && o["text"].toString() == "-")
        o["text"] = readStdin();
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

QString by(const QJsonObject &d) {
    const QString changed = d["changed_by"].toString();
    return "by " + d["by"].toString() + (changed.isEmpty() ? QString() : ", changed by " + changed);
}

QString draftLine(const QJsonObject &d) {
    const QString state = d["state"].toString(), problem = d["problem"].toString();
    return d["id"].toString() + "  to " + d["person"].toObject()["name"].toString() + " <" + d["to"].toString() + ">: "
           + d["quoted"].toObject()["subject"].toString() + "  (" + by(d) + ")" + (state == "sending" ? "  being sent" : state == "unsure" ? "  not sure it was sent: kin send " + d["id"].toString() : "")
           + (problem.isEmpty() ? QString() : "  can't be sent: " + problem) + "\n";
}

// The whole mail. Each line of its text is marked, so nothing in it can pass
// for something Kin says.
QString draftText(const QJsonObject &d, const QString &from, const QString &mail = {}) {
    const QJsonObject quoted = d["quoted"].toObject();
    QString s = (from.isEmpty() ? QString() : "From:    " + from + "\n") + "To:      " + d["to"].toString() + " (" + d["person"].toObject()["name"].toString()
                + ")\nSubject: " + quoted["subject"].toString() + "\nWritten " + by(d) + "\n\n";
    for (const QString &line : (mail.isEmpty() ? quoted["text"].toString() : mail).split('\n'))
        s += "  | " + line + "\n";
    return s;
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
    if (command == "outreach") {
        for (const QJsonValue &v : j["outreach"].toArray()) {
            const QJsonArray people = v["people"].toArray();
            const QString status = v["status"].toString();
            if (!people.isEmpty())
                s += status.left(1).toUpper() + status.mid(1) + "\n";
            for (const QJsonValue &p : people) {
                const QJsonObject last = p["last_contact"].toObject(), next = p["next"].toObject();
                s += "  " + personLine(p.toObject()) + (last.isEmpty() ? "; no contact yet" : "; last " + last["type"].toString() + " " + last["date"].toString())
                     + (next.isEmpty() ? QString() : "; next " + next["due"].toString() + ": " + next["text"].toString()) + "\n";
            }
        }
        return s.isEmpty() ? "No one is in outreach. Add someone with: kin set-outreach <person> to contact\n" : s;
    }
    if (command == "outbox") {
        for (const QJsonValue &v : j["drafts"].toArray())
            s += draftLine(v.toObject());
        for (const QJsonValue &v : j["problems"].toArray())
            s += v["file"].toString() + ": " + v["message"].toString() + "\n";
        return s.isEmpty() ? "Nothing waits in the outbox.\n" : s;
    }
    if (command == "draft" && j["status"].toString() == "applied")
        return j["echo"].toString() + "\nIt waits in the outbox. Send it with: kin send " + j["draft"].toString() + "\n";
    if (command == "changes") {
        for (const QJsonValue &v : j["changes"].toArray())
            s += changeLine(v.toObject());
        return s.isEmpty() ? "No changes.\n" : s;
    }
    if (command == "lint" && !j.contains("status")) {   // a status: it got no turn to fix anything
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

// One line typed at the terminal. What was typed before the question showed
// doesn't count as an answer to it.
QString ask(const QString &question) {
    tcflush(STDIN_FILENO, TCIFLUSH);
    out(question);
    fflush(stdout);
    char line[200];
    return fgets(line, sizeof line, stdin) ? QString::fromUtf8(line).trimmed().toLower() : QString();
}

// Who changed the signature last, and what the plain version doesn't show.
QString signatureNote(const QJsonObject &answer, const Signature &signature) {
    QString s;
    if (const QString at = answer["changed"].toString(); !at.isEmpty()) {
        const QString who = answer["changed_by"].toString();
        s = QString(signature.isEmpty() ? "Without a signature; it was taken away " : "Your signature was last changed ") + (who.isEmpty() ? QString("outside Kin") : "by " + who) + ", "
            + at.left(16).replace('T', ' ') + ".\n";
    }
    if (const QVector<SignatureImage> images = signature.used(); !images.isEmpty()) {
        QStringList ids;
        for (const SignatureImage &i : images)
            ids << i.id;
        s += QString("It has %1 picture%2 you can't see here, nor whether %3 damaged: ").arg(ids.size()).arg(ids.size() == 1 ? "" : "s", ids.size() == 1 ? "it is" : "one is") + ids.join(", ") + ".\n";
    }
    return s;
}

// What a reader may get that neither the page nor the plain text says by itself:
// where a link goes, and the words that stand in for a picture.
QString besides(const QJsonArray &links, const QJsonArray &alts) {
    QString s;
    for (const QJsonValue &l : links) {
        if (!l["named"].toBool())
            s += (l["text"].toString().isEmpty() ? QString("The picture") : '"' + l["text"].toString() + '"') + " links to " + l["target"].toString() + "\n";
    }
    for (const QJsonValue &a : alts)
        s += "Without pictures, \"" + a["image"].toString() + "\" reads: \"" + a["text"].toString() + "\"\n";
    return s;
}

// Opens HTML in the browser, and prints where it is for when there is none.
int openPreview(const QString &name, const QString &html, const QString &note) {
    QString problem;
    const QString path = writePreview(name, html, &problem);
    if (path.isEmpty())
        return fail(problem);
    out(path + "\n" + note);
    if (qEnvironmentVariableIsSet("WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("DISPLAY"))
        QProcess::startDetached("xdg-open", {path});
    return 0;
}

// kin preview <draft>: what kin send would hand over, with the pictures in the
// page itself instead of beside it.
int previewCommand(Dispatch &dispatch, const QStringList &args) {
    if (args.size() != 1 || args[0].startsWith('-'))
        return fail("kin preview takes one draft's id");
    const CommandResult r = dispatch.call("outbox", {{"draft", args[0]}}), own = dispatch.call("signature", {{"images", true}});
    if (!r.error.isEmpty() || !own.error.isEmpty())
        return fail(r.error.isEmpty() ? own.error : r.error);
    QString unusable;
    const Signature signature = Signature::fromJson(own.json, &unusable);
    if (!unusable.isEmpty())
        return fail(unusable);
    const QString text = r.json["drafts"][0]["quoted"]["text"].toString();
    return openPreview("mail", mailHtml(text, signature, embedded), besides(mailLinks(text, signature), signatureAlts(signature)));
}

// kin signature …: the same commands an interface uses, with the picture read
// here, on the client, so a server never opens a file.
int signatureCommand(Dispatch &dispatch, QStringList args) {
    const bool json = args.removeAll("--json") > 0;
    const QString what = args.value(0);
    CommandResult r;
    const auto object = [](const QString &text, QString *error) {
        QJsonParseError e;
        const QJsonDocument doc = QJsonDocument::fromJson((text == "-" ? readStdin() : text).toUtf8(), &e);
        if (!doc.isObject())
            *error = "the signature isn't a JSON object: " + (e.error ? e.errorString() : QString("not an object"));
        return doc.object();
    };
    QString error;
    if (args.isEmpty()) {
        r = dispatch.call("signature", {});
        if (r.error.isEmpty() && !json) {
            const QString plain = r.json["plain"].toString(), problem = r.json["problem"].toString();
            QString s = plain.isEmpty() ? "There is no signature. Make one with: kin signature set --name \"Your Name\"\n" : plain + "\n";
            for (const QJsonValue &v : r.json["images"].toArray())
                s += "Picture " + v["id"].toString() + QString(": %1 by %2, %3 KB\n").arg(v["width"].toInt()).arg(v["height"].toInt()).arg((v["bytes"].toInt() + 1023) / 1024);
            if (!problem.isEmpty())
                return fail(problem);
            out(s);
            return 0;
        }
    } else if (what == "set" && args.size() > 1) {
        QJsonObject layout;
        if (args[1].startsWith("--")) {
            static const QStringList known{"name", "role", "organisation", "phone", "email", "website", "address", "note", "accent", "image"};
            QJsonObject details;
            for (int i = 1; i < args.size(); i += 2) {
                if (!args[i].startsWith("--") || !known.contains(args[i].mid(2)) || i + 1 >= args.size())
                    return fail("kin signature set takes --" + known.join(", --") + ", each with a value, or one JSON object");
                details[args[i].mid(2)] = args[i + 1];
            }
            layout["details"] = details;
        } else if (args.size() == 2) {
            layout = object(args[1], &error);
        } else {
            return fail("kin signature set takes one JSON object, or - to read it from stdin");
        }
        if (!error.isEmpty())
            return fail(error);
        r = dispatch.call("set-signature", {{"signature", layout}});
    } else if (what == "image" && args.size() == 3) {
        QFile file(args[2]);
        if (!file.open(QIODevice::ReadOnly))
            return fail("can't read " + args[2] + ": " + file.errorString());
        if (file.size() > 5 * 1024 * 1024)
            return fail(args[2] + " is over 5 MB; a picture for a signature is 200 KB at most");
        r = dispatch.call("add-signature-image", {{"id", args[1]}, {"data", QString::fromLatin1(file.readAll().toBase64())}});
    } else if (what == "remove-image" && args.size() == 2) {
        r = dispatch.call("remove-signature-image", {{"id", args[1]}});
    } else if (what == "reset" && args.size() == 1) {
        r = dispatch.call("reset-signature", {});
    } else if (what == "schema" && args.size() == 1) {
        r = dispatch.call("signature-schema", {});
        out(r.error.isEmpty() ? QString::fromUtf8(QJsonDocument(r.json).toJson(QJsonDocument::Indented)) : QString());
        return r.error.isEmpty() ? 0 : fail(r.error);
    } else if (what == "preview" && args.size() <= 2) {
        QJsonObject call{{"embed_images", true}};
        if (args.size() == 2)
            call["signature"] = object(args[1], &error);
        if (!error.isEmpty())
            return fail(error);
        r = dispatch.call("preview-signature", call);
        if (r.error.isEmpty() && r.code == 0 && !json)
            return openPreview("signature", r.json["html"].toString(), besides(r.json["links"].toArray(), r.json["alts"].toArray()));
    } else {
        return fail("kin signature takes set, image <id> <file>, remove-image <id>, preview, reset or schema; see kin --help");
    }
    if (!r.error.isEmpty())
        return fail(r.error);
    const QJsonObject said = r.json;
    QString lines = said["reason"].toString(said["echo"].toString()) + '\n';
    if (const QJsonArray errors = said["errors"].toArray(); errors.size() > 1) {
        lines = "Signature not changed:\n";
        for (const QJsonValue &v : errors)
            lines += "  " + v["field"].toString() + ": " + v["message"].toString() + '\n';
    }
    out(printed(r.json, json, lines));
    return r.code;
}

// kin send <draft>: the one command that sends. It wants a person at a real
// terminal, shows the mail as it will go, and asks. There is no flag for yes.
int sendCommand(Dispatch &dispatch, const QStringList &args) {
    if (args.size() != 1 || args[0].startsWith('-'))
        return fail("kin send takes one draft's id and nothing else; it always asks before it sends");
    if (!isOwner(dispatch.actor().client))
        return fail(onlyTheOwner(dispatch.actor().client));
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return fail("kin send works only in a terminal, where you read the mail and confirm it yourself; nothing was sent");
    while (true) {
        const CommandResult r = dispatch.call("outbox", {{"draft", args[0]}});
        if (!r.error.isEmpty())
            return fail(r.error);
        const QJsonObject draft = r.json["drafts"].toArray()[0].toObject();
        const QString state = draft["state"].toString();
        if (state == "sending")
            return fail("that mail is being sent, since " + draft["started"].toString().mid(11, 5)
                        + "; if nothing is heard of it in 5 minutes, Kin asks you what came of it");
        if (state == "unsure") {
            out(draftText(draft, {}) + "\nKin started sending this at " + draft["started"].toString().left(16).replace('T', ' ')
                + " and doesn't know whether it went.\nLook for it in your Sent folder. Its Message-ID is " + draft["message_id"].toString() + "\n\n");
            const QString answer = ask("Type sent if it went, not sent if it didn't, or anything else to leave it: ");
            if (answer != "sent" && answer != "not sent") {
                out("Left as it is.\n");
                return 1;
            }
            const CommandResult settled = settleMail(dispatch, draft, answer == "sent");
            if (!settled.error.isEmpty())
                return fail(settled.error);
            out(settled.code == 0 ? settled.json["echo"].toString() + "\n" : settled.json["reason"].toString() + "\n");
            return settled.code;
        }
        if (const QString problem = draft["problem"].toString(); !problem.isEmpty())
            return fail("this can't be sent: " + problem);
        if (const QString off = mailOff(dispatch.settings()); !off.isEmpty())
            return fail(off);
        const CommandResult own = dispatch.call("signature", {{"images", true}});
        if (!own.error.isEmpty())
            return fail(own.error);
        QString unusable;
        const Signature signature = Signature::fromJson(own.json, &unusable);
        if (!unusable.isEmpty())
            return fail("this can't be sent: " + unusable);
        const QString text = draft["quoted"].toObject()["text"].toString();
        out(draftText(draft, dispatch.settings().mailFrom.trimmed(), mailText(text, signature)) + "\n"
            + signatureNote(own.json, signature) + besides(mailLinks(text, {}), signatureAlts(signature)) + "It also goes as HTML; kin preview " + draft["id"].toString() + " shows that.\n\n");
        if (ask("A sent mail can't be unsent. Type send to send it, or anything else to leave it: ") != "send") {
            out("Nothing was sent. The draft is still in the outbox.\n");
            return 1;
        }
        const CommandResult sent = sendMail(dispatch, draft, own.json);
        if (!sent.error.isEmpty())
            return fail(sent.error);
        out(sent.json["reason"].toString() + "\n");
        if (!sent.json["changed"].toBool())
            return sent.code;
        out("Here it is as it is now.\n\n");
    }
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
    return !args.isEmpty() && (positionals().contains(args.first()) || QStringList{"private", "send", "preview", "signature", "tell", "import", "jobs", "skill", "mcp", "serve", "token", "health", "backup"}.contains(args.first()));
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
    if (command == "send")
        return sendCommand(dispatch, args.mid(1));
    if (command == "preview")
        return previewCommand(dispatch, args.mid(1));
    if (command == "signature")
        return signatureCommand(dispatch, args.mid(1));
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
    if (command == "outbox" && !json && parsed->contains("draft")) {
        const QJsonObject draft = r.json["drafts"].toArray()[0].toObject();
        out(draftLine(draft) + "\n" + draftText(draft, {}));
        return 0;
    }
    out(printed(r.json, json, text(command, r.json)));
    return r.code;
}
