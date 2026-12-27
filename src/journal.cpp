#include "journal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSysInfo>
#include <algorithm>

namespace {

void put(QJsonObject &o, const char *key, const QString &value) {
    if (!value.isEmpty())
        o.insert(key, value);
}

QJsonObject editJson(const Edit &e) {
    return {{"file", e.file}, {"subject", e.subject}, {"line", e.line}, {"kind", e.kind}, {"before", e.before}, {"after", e.after}};
}

Edit editFrom(const QJsonObject &o) {
    return {o["file"].toString(), o["subject"].toString(), o["line"].toString(), o["kind"].toString(),
            o["before"].toString(), o["after"].toString()};
}

} // namespace

QJsonObject sourceJson(const Source &s) {
    QJsonObject o{{"kind", s.kind.isEmpty() ? QString("said") : s.kind}};
    put(o, "quote", s.quote);
    put(o, "ref", s.ref);
    put(o, "title", s.title);
    put(o, "at", s.at);
    return o;
}

Source sourceFrom(const QJsonObject &o) {
    Source s;
    s.kind = o["kind"].toString("said");
    s.quote = o["quote"].toString();
    s.ref = o["ref"].toString();
    s.title = o["title"].toString();
    s.at = o["at"].toString();
    return s;
}

QString hostName() {
    QString host = qEnvironmentVariable("KIN_HOST");
    if (host.isEmpty())
        host = QSysInfo::machineHostName();
    host = host.toLower().replace(QRegularExpression("[^a-z0-9-]+"), "-");
    return host.isEmpty() ? QString("kin") : host;
}

QJsonObject Change::toJson() const {
    QJsonObject o{{"id", id}, {"at", at.toOffsetFromUtc(at.offsetFromUtc()).toString(Qt::ISODate)}, {"host", host},
                  {"actor", actor}, {"op", op}, {"status", status}};
    if (!source.kind.isEmpty() || !source.quote.isEmpty() || !source.ref.isEmpty())
        o.insert("source", sourceJson(source));
    if (!call.isEmpty())
        o.insert("call", call);
    if (!edits.isEmpty()) {
        QJsonArray list;
        for (const Edit &e : edits)
            list << editJson(e);
        o.insert("edits", list);
    }
    put(o, "echo", echo);
    put(o, "reason", reason);
    put(o, "undoes", undoes);
    put(o, "resolves", resolves);
    put(o, "sentence", sentence);
    if (!undoEdits.isEmpty()) {
        QJsonArray list;
        for (int i : undoEdits)
            list << i;
        o.insert("undo_edits", list);
    }
    if (!candidates.isEmpty())
        o.insert("candidates", candidates);
    return o;
}

Change Change::fromJson(const QJsonObject &o) {
    Change c;
    c.id = o["id"].toString();
    c.at = QDateTime::fromString(o["at"].toString(), Qt::ISODate);
    c.host = o["host"].toString();
    c.actor = o["actor"].toString();
    c.op = o["op"].toString();
    c.status = o["status"].toString();
    if (o.contains("source"))
        c.source = sourceFrom(o["source"].toObject());
    else
        c.source.kind.clear();
    c.call = o["call"].toObject();
    for (const QJsonValue &e : o["edits"].toArray())
        c.edits << editFrom(e.toObject());
    c.echo = o["echo"].toString();
    c.reason = o["reason"].toString();
    c.undoes = o["undoes"].toString();
    c.resolves = o["resolves"].toString();
    c.sentence = o["sentence"].toString();
    for (const QJsonValue &i : o["undo_edits"].toArray())
        c.undoEdits << i.toInt();
    c.candidates = o["candidates"].toArray();
    return c;
}

QString Change::subject() const {
    for (const Edit &e : edits) {
        if (!e.subject.isEmpty())
            return e.subject;
    }
    return call["subject"].toString();
}

Journal::Journal(const QString &folder, const QString &host) : m_folder(folder), m_host(host) {}

bool Journal::append(const Change &change, QString *error) {
    QDir().mkpath(m_folder + "/.kin");
    QFile file(m_folder + "/.kin/changes-" + m_host + ".jsonl");
    if (!file.open(QIODevice::ReadWrite | QIODevice::Append | QIODevice::Unbuffered)) {
        if (error)
            *error = "can't write the journal: " + file.errorString();
        return false;
    }
    // A full disk can cut a line off. What was written of it goes again; where
    // that didn't work, the next line at least starts on its own.
    const qint64 size = file.size();
    QByteArray line = QJsonDocument(change.toJson()).toJson(QJsonDocument::Compact) + '\n';
    if (size > 0 && file.seek(size - 1) && file.read(1) != "\n")
        line.prepend('\n');
    if (file.write(line) != line.size()) {
        if (error)
            *error = "can't write the journal: " + file.errorString();
        file.resize(size);
        return false;
    }
    return true;
}

void Journal::load() const {
    const QDir dir(m_folder + "/.kin");
    const QStringList names = dir.entryList({"changes-*.jsonl"}, QDir::Files, QDir::Name);
    bool changed = false;
    for (auto it = m_files.begin(); it != m_files.end();) {
        if (!names.contains(it.key())) {
            it = m_files.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    for (const QString &name : names) {
        const QFileInfo info(dir.filePath(name));
        FileState &state = m_files[name];
        // A rewrite (forget) replaces the file, so a new birth time or a
        // shorter file means reading it again from the start.
        if (state.born != info.birthTime() || info.size() < state.offset) {
            state = FileState{info.birthTime(), 0, {}, 0};
            changed = true;
        }
        if (info.size() == state.offset)
            continue;
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly) || !file.seek(state.offset))
            continue;
        const QByteArray tail = file.readAll();
        const qsizetype end = tail.lastIndexOf('\n');
        if (end < 0)
            continue;   // a line still being written
        for (const QByteArray &line : tail.left(end).split('\n')) {
            if (line.trimmed().isEmpty())
                continue;
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
            Change c = Change::fromJson(doc.object());
            if (err.error != QJsonParseError::NoError || !doc.isObject() || c.id.isEmpty() || !c.at.isValid()) {
                ++state.bad;
                continue;
            }
            state.changes << c;
        }
        state.offset += end + 1;
        changed = true;
    }
    if (!changed && !m_all.isEmpty())
        return;
    m_all.clear();
    for (const FileState &state : std::as_const(m_files))
        m_all << state.changes;
    // Times are kept to the second, so changes made within one second tie;
    // the stable sort keeps them in the order their file has them in, which
    // is the order they were made on that computer.
    std::stable_sort(m_all.begin(), m_all.end(), [](const Change &a, const Change &b) { return a.at < b.at; });
    m_byId.clear();
    for (int i = 0; i < m_all.size(); ++i)
        m_byId.insert(m_all[i].id, i);
}

QVector<Change> Journal::all() const {
    load();
    return m_all;
}

int Journal::badLines() const {
    load();
    int bad = 0;
    for (const FileState &state : std::as_const(m_files))
        bad += state.bad;
    return bad;
}

QDateTime Journal::seenAt() const {
    load();
    for (auto it = m_all.crbegin(); it != m_all.crend(); ++it) {
        if (it->op == "seen" && it->status == "applied")
            return it->at;
    }
    return {};
}

QVector<Change> Journal::waiting() const {
    load();
    QSet<QString> resolved;
    for (const Change &c : std::as_const(m_all)) {
        if (!c.resolves.isEmpty() && c.status == "applied")
            resolved << c.resolves;
    }
    QVector<Change> out;
    for (const Change &c : std::as_const(m_all)) {
        if (c.status == "pending" && !resolved.contains(c.id))
            out << c;
    }
    return out;
}

bool Journal::undone(const QString &change, int edit) const {
    load();
    for (const Change &c : std::as_const(m_all)) {
        if (c.op != "undo" || c.status != "applied" || c.undoes != change)
            continue;
        const bool covers = c.undoEdits.isEmpty() || (edit >= 0 && c.undoEdits.contains(edit));
        if (covers && !undone(c.id))
            return true;
    }
    return false;
}

std::optional<Change> Journal::find(const QString &id) const {
    load();
    const auto it = m_byId.find(id);
    if (it == m_byId.end())
        return std::nullopt;
    return m_all[*it];
}

std::optional<Change> Journal::sameSource(const Source &source, const QString &subject) const {
    if (source.ref.isEmpty() && source.quote.isEmpty())
        return std::nullopt;
    load();
    for (auto it = m_all.crbegin(); it != m_all.crend(); ++it) {
        const Change &c = *it;
        if (c.status != "applied" || c.op == "undo" || c.edits.isEmpty())
            continue;
        const bool same = !source.ref.isEmpty() ? c.source.ref == source.ref
                                                : (c.source.ref.isEmpty() && c.source.kind == source.kind && c.source.quote == source.quote);
        if (!same)
            continue;
        const bool about = std::any_of(c.edits.begin(), c.edits.end(), [&](const Edit &e) { return e.subject == subject; });
        if (about && !undone(c.id))
            return c;
    }
    return std::nullopt;
}

bool Journal::scrub(const QString &subject, const QStringList &names, QString *error) {
    const QDir dir(m_folder + "/.kin");
    const QString forgotten = "[forgotten]";
    struct Line { QByteArray raw; Change change; bool parsed = false; };
    QHash<QString, QVector<Line>> files;
    const QStringList fileNames = dir.entryList({"changes-*.jsonl"}, QDir::Files, QDir::Name);
    for (const QString &name : fileNames) {
        QFile in(dir.filePath(name));
        if (!in.open(QIODevice::ReadOnly)) {
            *error = "can't read " + name + ": " + in.errorString();
            return false;
        }
        for (const QByteArray &raw : in.readAll().split('\n')) {
            if (raw.isEmpty())
                continue;
            const QJsonObject o = QJsonDocument::fromJson(raw).object();
            files[name] << Line{raw, Change::fromJson(o), !o.isEmpty()};
        }
    }
    // A change is about them when it names them, lists them as a candidate, or
    // is linked to a change that is: it settles or undoes one, or one settles
    // or undoes it (each repeats the other's text). Someone merged into them
    // is them too, so their own earlier changes go as well.
    QSet<QString> subjects{subject}, about, linked;
    auto direct = [&](const Change &c) {
        const QString who = c.call["who"].toString().trimmed();
        return (!c.subject().isEmpty() && subjects.contains(c.subject())) || (!who.isEmpty() && subjects.contains(who))
               || std::any_of(names.begin(), names.end(), [&](const QString &n) { return !n.isEmpty() && n.compare(who, Qt::CaseInsensitive) == 0; })
               || std::any_of(c.edits.begin(), c.edits.end(), [&](const Edit &e) { return subjects.contains(e.subject); })
               || std::any_of(c.candidates.begin(), c.candidates.end(), [&](const QJsonValue &v) { return subjects.contains(v.toObject()["id"].toString()); });
    };
    for (bool grew = true; grew;) {
        grew = false;
        for (const QVector<Line> &lines : std::as_const(files)) {
            for (const Line &l : lines) {
                const Change &c = l.change;
                if (!l.parsed)
                    continue;
                const QString gone = c.call["gone"].toString();
                // A merge still stands unless a whole undo of it stands; a redone merge counts.
                if (c.op == "merge" && c.status == "applied" && !undone(c.id) && !gone.isEmpty()
                    && subjects.contains(c.call["keep"].toString()) && !subjects.contains(gone)) {
                    subjects << gone;
                    grew = true;
                }
                if (about.contains(c.id))
                    continue;
                if (direct(c) || linked.contains(c.id) || about.contains(c.resolves) || about.contains(c.undoes)) {
                    about << c.id;
                    for (const QString &other : {c.resolves, c.undoes}) {
                        if (!other.isEmpty())
                            linked << other;
                    }
                    grew = true;
                }
            }
        }
    }
    for (const QString &name : fileNames) {
        QByteArray out;
        bool touched = false;
        for (const Line &l : std::as_const(files[name])) {
            if (!l.parsed || !about.contains(l.change.id)) {
                out += l.raw + '\n';
                continue;
            }
            Change c = l.change;
            for (Edit &e : c.edits) {
                // A merge's whole-file edits hold both people's lines, whoever's file
                // they are, and another person's line may name them.
                const bool names_them = std::any_of(names.begin(), names.end(), [&](const QString &n) {
                    return n.size() > 2 && (e.before.contains(n, Qt::CaseInsensitive) || e.after.contains(n, Qt::CaseInsensitive));
                });
                if (!subjects.contains(e.subject) && c.op != "merge" && !names_them)
                    continue;
                if (!e.before.isEmpty())
                    e.before = forgotten;
                if (!e.after.isEmpty())
                    e.after = forgotten;
                e.file = forgotten;
            }
            QJsonArray candidates;
            for (const QJsonValue &v : std::as_const(c.candidates)) {
                if (!subjects.contains(v.toObject()["id"].toString()))
                    candidates << v;
            }
            c.candidates = candidates;
            if (!c.source.quote.isEmpty())
                c.source.quote = forgotten;
            if (!c.source.title.isEmpty())
                c.source.title = forgotten;
            c.call = c.call.isEmpty() ? QJsonObject() : QJsonObject{{"subject", subject}};
            if (!c.echo.isEmpty())
                c.echo = forgotten;
            if (!c.reason.isEmpty())
                c.reason = forgotten;
            out += QJsonDocument(c.toJson()).toJson(QJsonDocument::Compact) + '\n';
            touched = true;
        }
        if (!touched)
            continue;
        QSaveFile save(dir.filePath(name));
        save.setDirectWriteFallback(false);
        if (!save.open(QIODevice::WriteOnly) || save.write(out) != out.size() || !save.commit()) {
            *error = "can't rewrite " + name + ": " + save.errorString();
            return false;
        }
        m_files.remove(name);
    }
    m_all.clear();
    return true;
}
