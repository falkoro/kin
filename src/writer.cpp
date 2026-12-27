#include "writer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStringDecoder>
#include <QThread>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "dates.h"
#include "frontmatter.h"
#include "outbound.h"
#include "signature.h"

namespace {

Edit at(Edit e, const QString &file, const QString &subject) {
    e.file = file;
    e.subject = subject;
    return e;
}

QStringList stringList(const QJsonValue &value) {
    QStringList out;
    if (value.isString() && !value.toString().trimmed().isEmpty())
        out << value.toString().trimmed();
    for (const QJsonValue &v : value.toArray()) {
        if (!v.toString().trimmed().isEmpty())
            out << v.toString().trimmed();
    }
    return out;
}

bool saveText(const QString &folder, const QString &path, const QString &text, QString *error) {
    QDir().mkpath(QFileInfo(folder + '/' + path).absolutePath());
    QSaveFile file(folder + '/' + path);
    file.setDirectWriteFallback(false);
    const QByteArray bytes = text.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        *error = "can't save " + path + ": " + file.errorString();
        return false;
    }
    return true;
}

// The phrase an echo opens with for each entry type.
QString entryPhrase(const QString &type, const QString &name) {
    if (type == "mail in")
        return "Mail from " + name;
    if (type == "mail out")
        return "Mail to " + name;
    if (type == "note")
        return "Note about " + name;
    return type.left(1).toUpper() + type.mid(1) + " with " + name;
}

Section sectionOf(const QString &line) {
    static const QRegularExpression entry("^- \\d{4}-\\d\\d-\\d\\d ");
    if (line.startsWith("- ["))
        return Section::Next;
    if (entry.match(line).hasMatch())
        return Section::Timeline;
    return Section::Facts;
}

QString listText(const QStringList &names) {
    if (names.size() < 2)
        return names.value(0);
    return QStringList(names.mid(0, names.size() - 1)).join(", ") + " or " + names.last();
}

} // namespace

QJsonObject Result::toJson() const {
    QJsonObject o = extra;
    o.insert("status", status);
    for (const auto &[key, value] : {std::pair{"change", change}, {"echo", echo}, {"reason", reason}, {"pending", pending}}) {
        if (!value.isEmpty())
            o.insert(key, value);
    }
    if (!candidates.isEmpty())
        o.insert("candidates", candidates);
    return o;
}

QJsonArray candidatesJson(const QVector<Candidate> &candidates, const Vault &vault) {
    QJsonArray out;
    for (const Candidate &c : candidates) {
        const Record *org = c.record->isOrg ? nullptr : vault.orgOf(*c.record);
        out << QJsonObject{{"id", c.record->id}, {"name", c.record->name}, {"kind", c.record->kind},
                           {"org", org ? org->name : c.record->org}, {"why", c.why}};
    }
    return out;
}

// Kin writes only people/<name>.md, orgs/<name>.md, drafts/<id>.md and
// signature.json. Paths also come from
// the journal (undo), which a synced folder may have received from elsewhere,
// so every file access checks the path first.
bool Writer::Files::allowed(const QString &path) {
    static const QRegularExpression shape("^((people|orgs|drafts)/[^/\\\\]+\\.md|signature\\.json)$");
    return shape.match(path).hasMatch() && !path.contains("..") && !QFileInfo(path).fileName().startsWith('.');
}

PersonText *Writer::Files::open(const QString &path, QString *error) {
    if (!allowed(path)) {
        *error = "\"" + path + "\" isn't a file Kin writes";
        return nullptr;
    }
    if (removed.contains(path)) {
        *error = path + " is gone";
        return nullptr;
    }
    auto it = texts.find(path);
    if (it != texts.end())
        return &*it;
    QFile file(folder + '/' + path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.exists() ? "can't read " + path + ": " + file.errorString() : path + " is gone";
        return nullptr;
    }
    // A link may point anywhere; Kin only reads and writes inside its folder.
    if (!QFileInfo(file).canonicalFilePath().startsWith(QFileInfo(folder).canonicalFilePath() + '/')) {
        *error = path + " leads outside Kin's folder";
        return nullptr;
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString text = decoder(file.readAll());
    if (decoder.hasError()) {
        *error = path + " is not valid UTF-8";
        return nullptr;
    }
    original.insert(path, text);
    return &*texts.insert(path, PersonText(text));
}

PersonText &Writer::Files::create(const QString &path, const QString &text) {
    if (!allowed(path))
        refused << path;
    created << path;
    removed.remove(path);
    original.insert(path, QString());
    return *texts.insert(path, PersonText(text));
}

void Writer::Files::remove(const QString &path) {
    if (!allowed(path)) {
        refused << path;
        return;
    }
    QString ignored;
    if (!created.contains(path))
        open(path, &ignored);   // so a failed commit can put it back
    removed << path;
}

bool Writer::Files::exists(const QString &path) const {
    if (removed.contains(path))
        return false;
    return texts.contains(path) || QFileInfo::exists(folder + '/' + path);
}

FolderLock::FolderLock(const QString &folder, const QString &lockDirectory)
    : m_folder(folder), m_file(path(folder, lockDirectory)) {
    QDir().mkpath(lockDirectory);
}

FolderLock::~FolderLock() {
    if (m_open >= 0)
        ::close(m_open);
}

bool FolderLock::take(int ms) {
    const QDeadlineTimer end(ms);
    // A try at a time: left to itself, QLockFile sleeps twice as long after each
    // one, and in a burst of writes it sleeps through every chance it has.
    while (!m_file.tryLock(0)) {
        if (end.hasExpired() || m_file.error() != QLockFile::LockFailedError)
            return false;
        QThread::msleep(10);
    }
    QDir().mkpath(m_folder);
    m_open = ::open(QFile::encodeName(m_folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while (m_open >= 0 && ::flock(m_open, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EINTR)
            continue;
        if (errno != EWOULDBLOCK)
            break;   // this disk can't lock a folder; the file is all there is
        if (end.hasExpired())
            return false;
        QThread::msleep(10);
    }
    return true;
}

Writer::Writer(const QString &folder, const QString &host, const QString &lockDirectory)
    : m_folder(folder), m_lockDirectory(lockDirectory), m_vault(folder), m_journal(folder, host) {}

Writer::Turn::Turn(Writer &writer) : m_writer(writer) {
    if (writer.m_turns++ > 0)
        return;
    writer.m_lock = std::make_unique<FolderLock>(writer.m_folder, writer.m_lockDirectory);
    if (!writer.m_lock->take(10000))
        writer.m_lock.reset();
}

Writer::Turn::~Turn() {
    if (--m_writer.m_turns == 0)
        m_writer.m_lock.reset();
}

Result Writer::noTurn() {
    return {"failed", {}, {}, "another write held Kin's folder for 10 seconds; nothing was changed", {}, {}, {}};
}

QString FolderLock::path(const QString &folder, const QString &lockDirectory) {
    const QByteArray key = QFileInfo(folder).absoluteFilePath().toUtf8();
    return lockDirectory + '/' + QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex() + ".lock";
}

Change Writer::start(const QString &op, const Actor &actor, const Source &source, const QJsonObject &call) const {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    Change c;
    c.at = QDateTime::currentDateTime();
    c.id = "c-" + c.at.toString("yyyyMMdd-HHmmss-");
    for (int i = 0; i < 4; ++i)
        c.id += QChar(alphabet[QRandomGenerator::global()->bounded(36)]);
    c.host = m_journal.host();
    c.actor = actor.name();
    c.op = op;
    c.status = "applied";
    c.source = source;
    c.call = call;
    c.sentence = actor.sentence;
    return c;
}

Result Writer::commit(Change change, const Build &build, bool refuseOnFalse) {
    const Turn turn(*this);
    if (!turn)
        return noTurn();
    m_vault.refresh();
    Files files;
    files.folder = m_folder;
    QString reason;
    if (!build(change, files, &reason)) {
        if (change.status == "conflict" || change.status == "error" || !refuseOnFalse)
            return {change.status == "applied" ? QString("error") : change.status, {}, {}, reason, {}, change.candidates, {}};
        change.status = "refused";
        change.reason = reason;
        change.edits.clear();
        m_journal.append(change);
        return {"refused", change.id, {}, reason, {}, change.candidates, {}};
    }

    if (!files.refused.isEmpty()) {
        change.status = "refused";
        change.reason = "Nothing saved: \"" + *files.refused.begin() + "\" isn't a file Kin writes.";
        change.edits.clear();
        m_journal.append(change);
        return {"refused", change.id, {}, change.reason, {}, {}, {}};
    }

    // Save each changed file; if one fails, put back the ones already saved.
    QStringList saved, deleted;
    QString error;
    auto rollback = [&] {
        QString ignored;
        for (const QString &path : saved) {
            if (files.created.contains(path))
                QFile::remove(m_folder + '/' + path);
            else
                saveText(m_folder, path, files.original.value(path), &ignored);
        }
        for (const QString &path : deleted)
            saveText(m_folder, path, files.original.value(path), &ignored);
    };
    auto fail = [&](const QString &why) -> Result {
        rollback();
        for (const QString &path : saved + deleted)
            m_vault.invalidate(path);
        change.status = "failed";
        change.reason = why;
        change.edits.clear();
        m_journal.append(change);
        m_vault.refresh();
        return {"failed", change.id, {}, why, {}, {}, {}};
    };
    for (auto it = files.texts.cbegin(); it != files.texts.cend(); ++it) {
        const QString &path = it.key();
        if (files.removed.contains(path))
            continue;
        const QString text = it->text();
        if (!files.created.contains(path) && text == files.original.value(path))
            continue;
        if (!saveText(m_folder, path, text, &error))
            return fail(error);
        saved << path;
    }
    for (const QString &path : std::as_const(files.removed)) {
        if (!QFileInfo::exists(m_folder + '/' + path))
            continue;
        if (!QFile::remove(m_folder + '/' + path))
            return fail("can't delete " + path);
        deleted << path;
    }
    for (const QString &path : saved + deleted)
        m_vault.invalidate(path);
    if (!m_journal.append(change, &error))
        return fail(error);
    m_vault.refresh();
    return {"applied", change.id, change.echo, {}, {}, {}, {}};
}

Result Writer::refuse(const QString &op, const QJsonObject &call, const QString &reason, const Source &source, const Actor &actor) {
    const Turn turn(*this);
    if (!turn)
        return noTurn();
    Change c = start(op, actor, source, call);
    c.status = "refused";
    c.reason = reason;
    m_journal.append(c);
    return {"refused", c.id, {}, reason, {}, {}, {}};
}

Result Writer::found(const QString &who, const Record **record) {
    *record = nullptr;
    m_vault.refresh();
    const Resolution r = m_vault.resolve(who);
    if (r.kind == Resolution::Found) {
        *record = r.record;
        return {};
    }
    if (r.kind == Resolution::Unsure) {
        QStringList names;
        for (const Candidate &c : r.candidates)
            names << c.record->name;
        return {"error", {}, {}, "\"" + who + "\" could mean " + listText(names), {}, candidatesJson(r.candidates, m_vault), {}};
    }
    return {"error", {}, {}, "no one called \"" + who + "\" in Kin", {}, {}, {}};
}

QString Writer::newPersonText(const QJsonObject &fields, const QString &id, QString orgId) const {
    QStringList lines{"---", "id: " + id, "name: " + yamlValue(cleanText(fields["name"].toString()))};
    for (const char *key : {"kind"}) {
        if (!fields[key].toString().trimmed().isEmpty())
            lines << QString(key) + ": " + yamlValue(fields[key].toString().trimmed());
    }
    if (!orgId.isEmpty())
        lines << "org: " + orgId;
    for (const char *key : {"aliases", "emails", "phones"}) {
        const QStringList items = stringList(fields[key]);
        if (items.isEmpty())
            continue;
        lines << QString(key) + ":";
        for (const QString &item : items)
            lines << "  - " + yamlValue(cleanText(item));
    }
    for (const char *key : {"rhythm", "how_we_met"}) {
        if (!fields[key].toString().trimmed().isEmpty())
            lines << QString(key) + ": " + yamlValue(cleanText(fields[key].toString()));
    }
    const QStringList distinct = stringList(fields["distinct_from"]);
    if (!distinct.isEmpty()) {
        lines << "distinct_from:";
        for (const QString &d : distinct)
            lines << "  - " + d;
    }
    if (const QString ref = cleanText(fields["import_ref"].toString()); !ref.isEmpty())
        lines << "import_ref: " + yamlValue(ref);
    lines << "---" << "" << "## Next" << "" << "## Facts" << "" << "## Timeline" << "" << "## Notes" << "";
    return lines.join('\n');
}

namespace {

QSet<QString> takenIds(const Vault &vault) {
    QSet<QString> ids;
    for (const Record &r : vault.records())
        ids << r.id;
    return ids;
}

QString freePath(const Writer::Files &files, const QString &folder, const QString &slug) {
    QString path = folder + '/' + slug + ".md";
    for (int n = 2; files.exists(path); ++n)
        path = folder + '/' + slug + '-' + QString::number(n) + ".md";
    return path;
}

// Why a fact can't take this name, in words a reader of the journal
// follows; empty when it can.
QString factNameProblem(const QString &key) {
    if (key.isEmpty())
        return "the fact has no name";
    if (key.contains(':'))
        return "\"" + key + "\" isn't a fact name";
    if (key.size() > 60)
        return "\"" + key.left(30) + "…\" is too long for a fact name";
    return {};
}

} // namespace

// Creates a person (and their org, if it's new) inside a change. Returns the id.
static QString createIn(Writer &w, Change &c, Writer::Files &files, QJsonObject fields, const QStringList &distinct, QString *path) {
    Vault &vault = w.vault();
    QString orgId;
    const QString org = fields["org"].toString().trimmed();
    if (!org.isEmpty()) {
        const Record *known = vault.byId(org);
        if (!known || !known->isOrg) {
            known = nullptr;
            const Resolution r = vault.resolve(org);
            if (r.kind == Resolution::Found && r.record->isOrg)
                known = r.record;
        }
        if (known) {
            orgId = known->id;
        } else {
            const QString slug = Vault::slug(org);
            orgId = "o-" + slug;
            for (int n = 2; vault.byId(orgId); ++n)
                orgId = "o-" + slug + '-' + QString::number(n);
            const QString orgPath = freePath(files, "orgs", slug);
            const QString text = w.newPersonText({{"name", org}}, orgId, {});
            files.create(orgPath, text);
            c.edits << Edit{orgPath, orgId, "file", "file", {}, text};
        }
    }
    QSet<QString> taken = takenIds(vault);
    const QString id = newId("p-", taken);
    fields["distinct_from"] = QJsonArray::fromStringList(distinct);
    *path = freePath(files, "people", Vault::slug(fields["name"].toString()));
    const QString text = w.newPersonText(fields, id, orgId);
    files.create(*path, text);
    c.edits << Edit{*path, id, "file", "file", {}, text};
    return id;
}

Result Writer::createPerson(const QJsonObject &fields, bool confirmNew, const Source &source, const Actor &actor, const QString &resolves) {
    const QString name = cleanText(fields["name"].toString());
    if (name.isEmpty())
        return {"error", {}, {}, "a new person needs a name", {}, {}, {}};
    m_vault.refresh();
    const QVector<Candidate> similar = m_vault.similar(name, stringList(fields["emails"]));
    QJsonObject call = fields;
    if (confirmNew)
        call.insert("confirm_new", true);
    Change c = start("create_person", actor, source, call);
    if (!similar.isEmpty() && !(confirmNew && actor.interactive)) {
        c.status = "pending";
        c.candidates = candidatesJson(similar, m_vault);
        c.echo = "Is " + name + " someone already in Kin?";
        m_journal.append(c);
        return {"pending", c.id, c.echo, {}, c.id, c.candidates, {}};
    }
    QStringList distinct;
    for (const Candidate &s : similar)
        distinct << s.record->id;
    c.resolves = resolves;
    return commit(c, [&](Change &c, Files &files, QString *) {
        QString path;
        createIn(*this, c, files, fields, distinct, &path);
        c.echo = "New person: " + name;
        return true;
    });
}

namespace {

// Opens the file of the record with `id`, found again after the lock's refresh.
PersonText *openRecord(Vault &vault, Writer::Files &files, const QString &id, const QString &name, QString *path, QString *reason) {
    const Record *r = vault.byId(id);
    if (!r) {
        *reason = name + " is no longer in Kin";
        return nullptr;
    }
    *path = r->path;
    return files.open(r->path, reason);
}

// Whether a mail from them on `date` answers the outreach: they were contacted,
// and no later mail went out since (an old mail logged afterwards is no reply).
bool isReply(const PersonText &p, QDate date) {
    if (outreachStatus(p.frontMatter().scalar("outreach")) != "contacted")
        return false;
    const QVector<Entry> timeline = p.timeline();
    return std::none_of(timeline.begin(), timeline.end(), [&](const Entry &e) { return e.type == "mail out" && e.date > date; });
}

std::optional<Task> taskAt(const PersonText &p, int line) {
    for (const Task &t : p.next()) {
        if (t.line == line)
            return t;
    }
    return std::nullopt;
}

// A follow-up by its ^id, or, for one written by hand without an id, by its
// text: the whole text, or the start of exactly one open follow-up's text.
int followupLine(const PersonText &p, const QString &ref) {
    if (const int n = p.lineOf(ref); n >= 0)
        return n;
    const QString want = ref.trimmed();
    if (want.isEmpty())
        return -1;
    QVector<int> starts;
    for (const Task &t : p.next()) {
        if (t.text.compare(want, Qt::CaseInsensitive) == 0)
            return t.line;
        if (t.state == ' ' && t.text.startsWith(want, Qt::CaseInsensitive))
            starts << t.line;
    }
    return starts.size() == 1 ? starts[0] : -1;
}

} // namespace

Result Writer::addFollowup(const QString &who, QDate due, const QString &text, const Source &source, bool allowPast,
                           const Actor &actor, QDate today) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    const QJsonObject call{{"who", who}, {"due", due.toString(Qt::ISODate)}, {"text", text}};
    if (!due.isValid())
        return {"error", {}, {}, "the follow-up needs a date", {}, {}, {}};
    if (due < today && !allowPast)
        return refuse("add_followup", call, "Follow-up not saved: " + inWords(due) + " is in the past.", source, actor);
    if (cleanText(text).isEmpty())
        return refuse("add_followup", call, "Follow-up not saved: it has no text.", source, actor);
    return commit(start("add_followup", actor, source, call), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        c.edits << at(p->addTask(due, text, viaText(source, c.at)), path, id);
        c.echo = "Follow-up for " + name + ", " + inWords(due) + ": " + cleanText(text);
        return true;
    });
}

Result Writer::completeFollowup(const QString &who, const QString &line, const Actor &actor) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    return commit(start("complete_followup", actor, {}, {{"who", who}, {"line", line}}), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        const int n = followupLine(*p, line);
        const std::optional<Task> task = n < 0 ? std::nullopt : taskAt(*p, n);
        if (n < 0) {
            *reason = "that line is gone";
            return false;
        }
        if (!task) {
            *reason = "that line isn't a follow-up";
            return false;
        }
        if (task->state != ' ') {
            *reason = task->state == 'x' ? "that follow-up is already done" : "that follow-up was dropped";
            return false;
        }
        c.edits << at(p->setState(n, 'x'), path, id);
        c.echo = "Done: " + task->text + " (" + name + ")";
        return true;
    });
}

Result Writer::setFact(const QString &who, const QString &key, const QString &value, const Source &source, const Actor &actor, QDate today) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    const QJsonObject call{{"who", who}, {"key", key}, {"value", value}};
    const QString k = cleanText(key), v = cleanText(value);
    if (const QString problem = factNameProblem(k); !problem.isEmpty())
        return refuse("set_fact", call, "Fact not saved: " + problem + ".", source, actor);
    if (v.isEmpty())
        return refuse("set_fact", call, "Fact not saved: \"" + k + "\" has no value.", source, actor);
    for (const Fact &f : r->facts) {
        if (f.key.compare(k, Qt::CaseInsensitive) == 0 && f.value == v)
            return {"applied", {}, name + "'s " + f.key + " is already " + v, {}, {}, {}, {}};
    }
    return commit(start("set_fact", actor, source, call), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        QString old;
        for (const Fact &f : p->facts()) {
            if (f.key.compare(k, Qt::CaseInsensitive) == 0)
                old = f.value;
        }
        c.edits << at(p->setFact(k, v, viaText(source, c.at), today), path, id);
        c.echo = name + ", " + k + ": " + v + (old.isEmpty() ? QString() : " (was " + old + ")");
        return true;
    });
}

Result Writer::snooze(const QString &who, const QString &line, const Actor &actor, QDate today) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    return commit(start("snooze", actor, {}, {{"who", who}, {"line", line}}), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        const int n = followupLine(*p, line);
        const std::optional<Task> task = n < 0 ? std::nullopt : taskAt(*p, n);
        if (!task) {
            *reason = n < 0 ? "that line is gone" : "that line isn't a follow-up";
            return false;
        }
        const QDate due = !task->due.isValid() || task->due <= today ? today.addDays(1) : today.addDays(7);
        c.edits << at(p->setDue(n, due), path, id);
        c.echo = "Snoozed to " + inWords(due) + ": " + task->text + " (" + name + ")";
        return true;
    });
}

Result Writer::notNow(const QString &who, const Actor &actor, QDate today) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    const QDate until = today.addMonths(1);
    return commit(start("not_now", actor, {}, {{"who", who}}), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        c.edits << at(p->setKey("rhythm_paused_until", until.toString(Qt::ISODate)), path, id);
        c.echo = "Not now for " + name + ", until " + inWords(until);
        return true;
    });
}

Result Writer::dropRhythm(const QString &who, const Actor &actor) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    if (r->rhythm.isEmpty())
        return refuse("drop_rhythm", {{"who", who}}, "Nothing changed: " + name + " has no rhythm.", {}, actor);
    return commit(start("drop_rhythm", actor, {}, {{"who", who}}), [&](Change &c, Files &files, QString *reason) {
        QString path;
        PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
        if (!p)
            return false;
        c.edits << at(p->setKey("rhythm", {}), path, id);
        c.echo = "No rhythm for " + name;
        return true;
    });
}

Result Writer::clearDeck(bool drop, const Actor &actor, QDate today) {
    m_vault.refresh();
    const QVector<Owed> owed = m_vault.owed(today);
    const bool late = std::any_of(owed.begin(), owed.end(), [](const Owed &o) { return o.lateDays > 0; });
    if (!late)
        return {"applied", {}, "Nothing is late.", {}, {}, {}, {}};
    const QDate monday = today.addDays(8 - today.dayOfWeek());
    return commit(start("clear_deck", actor, {}, {{"drop", drop}}), [&](Change &c, Files &files, QString *reason) {
        QStringList ids;
        for (const Owed &o : m_vault.owed(today)) {
            if (o.lateDays > 0 && !ids.contains(o.person->id))
                ids << o.person->id;
        }
        for (const QString &id : ids) {
            QString path;
            PersonText *p = openRecord(m_vault, files, id, id, &path, reason);
            if (!p)
                return false;
            for (const Task &t : p->next()) {
                if (t.state == ' ' && t.due.isValid() && t.due < today)
                    c.edits << at(drop ? p->setState(t.line, '-') : p->setDue(t.line, monday), path, id);
            }
        }
        const int n = int(c.edits.size());
        c.echo = drop ? QString("Dropped %1 late follow-up%2").arg(n).arg(n == 1 ? "" : "s")
                      : QString("Moved %1 late follow-up%2 to %3").arg(n).arg(n == 1 ? "" : "s", inWords(monday));
        return true;
    });
}

Result Writer::markSeen(const Actor &actor) {
    return commit(start("seen", actor), [](Change &c, Files &, QString *) {
        c.echo = "Seen";
        return true;
    });
}

Result Writer::record(const QJsonObject &payload, const Actor &actor, QDate today) {
    return recordImpl(payload, actor, today, {});
}

Result Writer::recordImpl(QJsonObject payload, Actor actor, QDate today, const QString &resolves) {
    Source source = sourceFrom(payload["source"].toObject());
    if (source.kind.isEmpty())
        source.kind = "said";
    // A typed sentence came through the window's line: nobody can be asked
    // there, so it can't settle anything itself (only a later choice can).
    if (source.kind == "typed" && resolves.isEmpty())
        actor.interactive = false;
    const QString who = payload["who"].toString().trimmed();
    const bool allowPast = payload["allow_past"].toBool();
    QStringList problems;

    struct Followup { QDate due; QString text; };
    struct FactIn { QString key, value; };
    std::optional<Entry> entry;
    QVector<Followup> followups;
    QVector<FactIn> facts;

    if (payload.contains("entry") && !payload["entry"].isNull()) {
        const QJsonObject e = payload["entry"].toObject();
        Entry in;
        in.type = e["type"].toString().trimmed().toLower();
        if (!entryTypes().contains(in.type))
            problems << "\"" + in.type + "\" isn't an entry type";
        const QString date = e["date"].toString().trimmed();
        in.date = date.isEmpty() ? today : parsePast(date, today).value_or(QDate::fromString(date, Qt::ISODate));
        if (!in.date.isValid())
            problems << "Kin can't read the date \"" + date + "\"";
        else if (in.date > today)
            problems << inWords(in.date) + " is still to come";
        in.text = cleanText(e["text"].toString());
        entry = in;
    }
    for (const QJsonValue &v : payload["followups"].toArray()) {
        const QJsonObject f = v.toObject();
        const QString dueText = f["due"].toString().trimmed();
        QDate due = QDate::fromString(dueText, Qt::ISODate);
        if (!due.isValid())
            due = parseWhen(dueText, today).value_or(QDate());
        const QString text = cleanText(f["text"].toString());
        if (!due.isValid())
            problems << "Kin can't read the date \"" + dueText + "\"";
        else if (due < today && !allowPast)
            problems << inWords(due) + " is in the past";
        if (text.isEmpty())
            problems << "a follow-up has no text";
        followups << Followup{due, text};
    }
    for (const QJsonValue &v : payload["facts"].toArray()) {
        const QJsonObject f = v.toObject();
        const QString key = cleanText(f["key"].toString()), value = cleanText(f["value"].toString());
        if (const QString problem = factNameProblem(key); !problem.isEmpty())
            problems << problem;
        else if (value.isEmpty())
            problems << "\"" + key + "\" has no value";
        facts << FactIn{key, value};
    }
    if (!entry && followups.isEmpty() && facts.isEmpty())
        problems << "there was no entry, follow-up or fact";
    if (who.isEmpty())
        problems << "it doesn't say who it's about";
    // A record is saved whole or not at all, so the sentence names all of it.
    if (!problems.isEmpty()) {
        const qsizetype parts = (entry ? 1 : 0) + followups.size() + facts.size();
        const QString what = parts != 1 ? "Nothing" : entry ? "Entry not" : followups.isEmpty() ? "Fact not" : "Follow-up not";
        return refuse("record", payload, what + " saved: " + problems.join("; ") + ".", source, actor);
    }

    const QString pending = payload["pending"].toString();
    QString settles = resolves;
    if (!pending.isEmpty()) {
        if (!actor.interactive)
            return refuse("record", payload, "waiting for you to choose in Kin", source, actor);
        const QVector<Change> waiting = m_journal.waiting();
        if (!std::any_of(waiting.begin(), waiting.end(), [&](const Change &c) { return c.id == pending; }))
            return {"error", {}, {}, "nothing is waiting as " + pending, {}, {}, {}};
        settles = pending;
        payload.remove("pending");
    }

    m_vault.refresh();
    const Resolution res = m_vault.resolve(who, payload["about"].toString());
    const bool confirmNew = payload["confirm_new"].toBool() && actor.interactive;
    const bool sure = res.kind == Resolution::Found && (res.why == "id" || res.why == "email" || res.why == "phone");
    const bool makeNew = (confirmNew && !sure) || (res.kind == Resolution::None && actor.interactive);
    QStringList distinct;
    if (makeNew) {
        for (const Candidate &c : res.candidates)
            distinct << c.record->id;
        if (res.record && res.kind == Resolution::Found)
            distinct << res.record->id;
    } else if (res.kind != Resolution::Found) {
        if (!settles.isEmpty() && !pending.isEmpty())
            return {"error", {}, {}, "\"" + who + "\" still isn't one person; use an id", {}, candidatesJson(res.candidates, m_vault), {}};
        Change c = start("record", actor, source, payload);
        c.status = "pending";
        c.candidates = candidatesJson(res.candidates, m_vault);
        c.echo = res.kind == Resolution::Unsure ? "Who is \"" + who + "\"?" : "\"" + who + "\" is new to Kin. Add them?";
        m_journal.append(c);
        return {"pending", c.id, c.echo, {}, c.id, c.candidates, {}};
    } else if (const auto earlier = m_journal.sameSource(source, res.record->id)) {
        return {"already_recorded", earlier->id, "Already recorded: " + earlier->echo, {}, {}, {}, {}};
    }

    const QString foundId = makeNew ? QString() : res.record->id;
    const QString foundName = makeNew ? QString() : res.record->name;
    Change change = start("record", actor, source, payload);
    change.resolves = settles;
    return commit(change, [&](Change &c, Files &files, QString *reason) {
        QString path, id = foundId, name = foundName;
        PersonText *p = nullptr;
        if (makeNew) {
            QJsonObject fields{{"name", who}};
            if (who.contains('@'))
                fields["emails"] = QJsonArray{who};
            id = createIn(*this, c, files, fields, distinct, &path);
            name = who;
            p = files.open(path, reason);
        } else {
            p = openRecord(m_vault, files, id, name, &path, reason);
        }
        if (!p)
            return false;
        const QString via = viaText(source, c.at);
        QStringList echo{entry ? entryPhrase(entry->type, name) : name};
        if (entry)
            c.edits << at(p->addEntry(entry->date, entry->type, entry->text, via), path, id);
        if (entry && entry->type == "mail in" && isReply(*p, entry->date)) {
            Edit e = at(p->setKey("outreach", "replied"), path, id);
            e.kind = "outreach";
            c.edits << e;
            echo << "outreach: replied";
        }
        for (const Followup &f : followups) {
            c.edits << at(p->addTask(f.due, f.text, via), path, id);
            echo << "follow-up " + inWords(f.due);
        }
        for (const FactIn &f : facts) {
            QString old;
            for (const Fact &existing : p->facts()) {
                if (existing.key.compare(f.key, Qt::CaseInsensitive) == 0)
                    old = existing.value;
            }
            const Edit e = p->setFact(f.key, f.value, via, today);
            if (e.before != e.after)
                c.edits << at(e, path, id);
            echo << f.key + ": " + f.value + (old.isEmpty() || old == f.value ? QString() : " (was " + old + ")");
        }
        if (makeNew)
            echo << "new in Kin";
        c.echo = echo.join(", ");
        return true;
    });
}

Result Writer::resolvePending(const QString &pending, const QString &choice, const Actor &actor, QDate today) {
    const QJsonObject call{{"pending", pending}, {"choice", choice}};
    if (!actor.interactive)
        return refuse("resolve", call, "waiting for you to choose in Kin", {}, actor);
    std::optional<Change> item;
    for (const Change &c : m_journal.waiting()) {
        if (c.id == pending)
            item = c;
    }
    if (!item)
        return {"error", {}, {}, "nothing is waiting as " + pending, {}, {}, {}};
    if (choice == "drop") {
        Change c = start("resolve", actor, {}, call);
        c.resolves = pending;
        return commit(c, [&](Change &c, Files &, QString *) {
            c.echo = "Dropped: " + item->echo;
            return true;
        });
    }
    if (item->op == "import") {
        if (choice == "new")
            return createPerson(item->call, true, item->source, actor, pending);
        m_vault.refresh();
        const Record *r = m_vault.byId(choice);
        if (!r)
            return {"error", {}, {}, "no one has the id " + choice, {}, {}, {}};
        const Card card = Card::fromJson(item->call);
        const QString id = r->id, name = r->name;
        Change c = start("resolve", actor, item->source, call);
        c.resolves = pending;
        return commit(c, [&](Change &c, Files &files, QString *reason) {
            QString path;
            PersonText *p = openRecord(m_vault, files, id, name, &path, reason);
            if (!p)
                return false;
            const FrontMatter fm = p->frontMatter();
            QStringList added;
            for (const auto &[key, items] : {std::pair{"emails", card.emails}, {"phones", card.phones}}) {
                QStringList list = fm.list(key);
                for (const QString &item : items) {
                    if (!list.contains(item, Qt::CaseInsensitive))
                        list << item, added << item;
                }
                if (list != fm.list(key))
                    c.edits << at(p->setListKey(key, list), path, id);
            }
            c.echo = added.isEmpty() ? "Kept " + name : "Added " + added.join(", ") + " to " + name;
            return true;
        });
    }
    if (item->op == "create_person") {
        if (choice == "new")
            return createPerson(item->call, true, item->source, actor, pending);
        m_vault.refresh();
        const Record *r = m_vault.byId(choice);
        if (!r)
            return {"error", {}, {}, "no one has the id " + choice, {}, {}, {}};
        Change c = start("resolve", actor, {}, call);
        c.resolves = pending;
        const QString name = r->name;
        return commit(c, [&](Change &c, Files &, QString *) {
            c.echo = "Kept " + name;
            return true;
        });
    }
    QJsonObject payload = item->call;
    payload.remove("pending");
    if (choice == "new") {
        payload["confirm_new"] = true;
    } else {
        payload["who"] = choice;
        payload.remove("confirm_new");
    }
    return recordImpl(payload, actor, today, pending);
}

Result Writer::stageImport(const QVector<Card> &cards, const QString &file, const Actor &actor) {
    if (cards.isEmpty())
        return {"error", {}, {}, "there are no cards to import", {}, {}, {}};
    const Turn turn(*this);
    if (!turn)
        return noTurn();
    m_vault.refresh();
    const QString name = QFileInfo(file).fileName().isEmpty() ? QString("contacts.vcf") : QFileInfo(file).fileName();
    const QDateTime now = QDateTime::currentDateTime();
    const Source source{"import", {}, name, QString("%1, %2 %3").arg(name).arg(cards.size()).arg(cards.size() == 1 ? "person" : "people"),
                        now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODate)};
    QSet<QString> ids;
    int matched = 0;
    for (const Card &card : cards) {
        // Ids carry the second and four random letters; a thousand cards in
        // one second would share some, so draw again until each is new.
        Change c = start("import", actor, source, card.toJson());
        while (ids.contains(c.id))
            c = start("import", actor, source, card.toJson());
        ids << c.id;
        const QVector<Candidate> found = m_vault.similar(card.name, card.emails, card.phones);
        matched += found.isEmpty() ? 0 : 1;
        c.status = "pending";
        c.candidates = candidatesJson(found, m_vault);
        c.echo = "Add " + card.name + " from " + name + "?";
        QString error;
        if (!m_journal.append(c, &error))
            return {"failed", {}, {}, error, {}, {}, {}};
    }
    const int staged = int(cards.size());
    return {"pending", {}, QString("%1 from %2 to review, %3 matching someone in Kin").arg(staged).arg(name).arg(matched), {}, {}, {},
            QJsonObject{{"staged", staged}, {"matched", matched}}};
}

Result Writer::addAllNew(const Actor &actor) {
    if (!actor.interactive)
        return refuse("add_new", {}, "Nothing saved: new people from an import wait for you to add them in Kin.", {}, actor);
    int added = 0;
    QStringList problems;
    for (const Change &c : m_journal.waiting()) {
        if (c.op != "import" || !c.candidates.isEmpty())
            continue;
        const Result r = createPerson(c.call, true, c.source, actor, c.id);
        if (r.status == "applied")
            ++added;
        else
            problems << c.call["name"].toString() + ": " + r.reason;
    }
    Result r{"applied", {}, QString("Added %1 new %2").arg(added).arg(added == 1 ? "person" : "people"), problems.join("; "), {}, {}, {}};
    r.extra = QJsonObject{{"added", added}};
    return r;
}

// Items, one JSON object each:
//   {"item": "org", "ref": "crm:company:1", "name": "Acme", "facts": {"Website": "acme.example"}}
//   {"item": "person", "ref": "crm:person:7", "name": "Sanne Bakker", "org": "crm:company:1",
//    "emails": […], "phones": […], "facts": {"Job title": "CTO"}}
//   {"item": "entry", "ref": "crm:note:3", "on": ["crm:person:7", "crm:company:1"],
//    "type": "note", "date": "2026-11-02", "text": "…"}
// A ref names the item in the system it came from. People and orgs keep it as
// import_ref, and each line carries it in its [via:: import …] marker, so a
// second run skips what is there and adds the rest. Nothing is matched by name:
// two people with one name stay two people. Entry text may run to 4000
// characters, since a note from another system is often longer than a line
// Kin writes itself.
Result Writer::importRecords(const QVector<QJsonObject> &items, const QString &title, const QString &file, const Actor &actor, QDate today) {
    if (items.isEmpty())
        return {"error", {}, {}, "there is nothing to import", {}, {}, {}};
    const QDateTime now = QDateTime::currentDateTime();
    const Source source{"import", {}, file, title, now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODate)};
    Change change = start("import_records", actor, source, {{"file", file}, {"items", int(items.size())}});
    int people = 0, orgs = 0, entries = 0, kept = 0;
    Result r = commit(change, [&](Change &c, Files &files, QString *reason) {
        auto bad = [&](int i, const QString &why) {
            *reason = QString("item %1: %2").arg(i + 1).arg(why);
            return false;
        };
        auto via = [&](const QString &ref) { return viaText(Source{"import", {}, ref, {}, {}}, now); };
        QHash<QString, const Record *> known;
        for (const Record &record : m_vault.records()) {
            if (!record.importRef.isEmpty())
                known.insert(record.importRef, &record);
        }
        QSet<QString> taken = takenIds(m_vault), entryRefs;
        struct Made { QString ref, path, id; PersonText text; };
        QVector<Made> made;
        QHash<QString, qsizetype> madeAt;   // by ref
        QHash<QString, int> nextFree;       // by folder and slug, so a common name costs no search
        QSet<QString> issued;
        auto freeIn = [&](const QString &sub, const QString &slug) {
            int &n = nextFree[sub + '/' + slug];   // 0 tries the bare name first
            QString path;
            do {
                path = sub + '/' + slug + (n ? '-' + QString::number(n) : QString()) + ".md";
                n = n ? n + 1 : 2;
            } while (issued.contains(path) || files.exists(path));
            issued << path;
            return path;
        };
        // Orgs first and people second, so the order of the items doesn't matter.
        for (const QString &kind : {QString("org"), QString("person"), QString("entry")}) {
            for (int i = 0; i < items.size(); ++i) {
                const QJsonObject &o = items[i];
                const QString item = o["item"].toString(), ref = o["ref"].toString().trimmed();
                if (item != "org" && item != "person" && item != "entry")
                    return bad(i, "\"" + item + "\" isn't org, person or entry");
                if (item != kind)
                    continue;
                if (ref.isEmpty())
                    return bad(i, "it has no ref");
                if (kind == "entry") {
                    if (entryRefs.contains(ref))
                        return bad(i, "the ref \"" + ref + "\" comes twice");
                    entryRefs << ref;
                    const QDate date = QDate::fromString(o["date"].toString(), Qt::ISODate);
                    const QString type = o["type"].toString().isEmpty() ? QString("note") : o["type"].toString();
                    const QJsonArray on = o["on"].toArray();
                    if (!date.isValid())
                        return bad(i, "\"" + o["date"].toString() + "\" isn't a date (YYYY-MM-DD)");
                    if (!entryTypes().contains(type))
                        return bad(i, "\"" + type + "\" isn't a timeline type");
                    if (on.isEmpty())
                        return bad(i, "it is on no one");
                    const QString line = via(ref), detail = parseVia(line).detail;
                    for (const QJsonValue &target : on) {
                        const QString t = target.toString();
                        if (madeAt.contains(t)) {
                            made[madeAt[t]].text.addEntry(date, type, o["text"].toString(), line, 4000);
                        } else if (const Record *record = known.value(t)) {
                            const bool there = std::any_of(record->timeline.begin(), record->timeline.end(),
                                                           [&](const Entry &e) { return e.via.kind == "import" && e.via.detail == detail; });
                            if (there) {
                                ++kept;
                                continue;
                            }
                            PersonText *p = files.open(record->path, reason);
                            if (!p)
                                return false;
                            c.edits << at(p->addEntry(date, type, o["text"].toString(), line, 4000), record->path, record->id);
                        } else {
                            return bad(i, "no person or org has the ref \"" + t + "\"");
                        }
                        ++entries;
                    }
                    continue;
                }
                const QString name = cleanText(o["name"].toString());
                if (name.isEmpty())
                    return bad(i, "it has no name");
                if (madeAt.contains(ref))
                    return bad(i, "the ref \"" + ref + "\" comes twice");
                if (known.contains(ref)) {
                    ++kept;
                    continue;
                }
                QString orgId;
                if (const QString org = o["org"].toString().trimmed(); kind == "person" && !org.isEmpty()) {
                    if (madeAt.contains(org) && made[madeAt[org]].id.startsWith("o-"))
                        orgId = made[madeAt[org]].id;
                    else if (const Record *known_org = known.value(org); known_org && known_org->isOrg)
                        orgId = known_org->id;
                    else
                        return bad(i, "no org has the ref \"" + org + "\"");
                }
                const QString slug = Vault::slug(name);
                QString id = kind == "org" ? "o-" + slug : newId("p-", taken);
                for (int n = 2; kind == "org" && taken.contains(id); ++n)
                    id = "o-" + slug + '-' + QString::number(n);
                taken << id;
                QJsonObject fields{{"name", name}, {"import_ref", ref}};
                for (const char *key : {"emails", "phones"})
                    fields[key] = o[key];
                PersonText text(newPersonText(fields, id, orgId));
                const QJsonObject facts = o["facts"].toObject();
                for (auto f = facts.begin(); f != facts.end(); ++f) {
                    if (const QString problem = factNameProblem(cleanText(f.key())); !problem.isEmpty())
                        return bad(i, problem);
                    if (!cleanText(f->toString()).isEmpty())
                        text.setFact(f.key(), f->toString(), via(ref), today);
                }
                madeAt.insert(ref, made.size());
                made << Made{ref, freeIn(kind == "org" ? "orgs" : "people", slug), id, text};
                ++(kind == "org" ? orgs : people);
            }
        }
        for (const Made &m : std::as_const(made)) {
            const QString text = m.text.text();
            files.create(m.path, text);
            c.edits << Edit{m.path, m.id, "file", "file", {}, text};
        }
        if (c.edits.isEmpty()) {
            c.status = "already_recorded";
            *reason = "Nothing new: everything in " + file + " is in Kin already";
            return false;
        }
        c.echo = QString("%1: %2 people, %3 orgs, %4 entries").arg(title).arg(people).arg(orgs).arg(entries);
        if (kept)
            c.echo += QString(" (%1 already in Kin)").arg(kept);
        return true;
    }, false);
    if (r.status == "already_recorded")
        std::swap(r.echo, r.reason);
    r.extra = QJsonObject{{"people", people}, {"orgs", orgs}, {"entries", entries}, {"kept", kept}};
    return r;
}

Result Writer::undo(const QString &changeId, int edit, const Actor &actor, bool restoreAnyway) {
    std::optional<Change> target;
    if (changeId.isEmpty()) {
        const QVector<Change> all = m_journal.all();
        for (auto it = all.crbegin(); it != all.crend(); ++it) {
            const bool keepsBooks = it->op == "mail_started" || it->op == "mail_not_sent" || it->op == "mail_unsure";
            if (it->status != "applied" || it->edits.isEmpty() || it->op == "undo" || it->op == "forget" || keepsBooks || m_journal.undone(it->id))
                continue;
            if (!target)
                target = *it;
            if (target->op != "mail_sent")
                break;
            // The latest change is a mail that went: say so, and name the one before it.
            const bool sentDraft = std::all_of(it->edits.begin(), it->edits.end(), [&](const Edit &e) {
                return e.file.startsWith("drafts/") && mailSent(QFileInfo(e.file).completeBaseName());
            });
            if (it->op != "mail_sent" && !sentDraft)
                return refuse("undo", {{"change", target->id}, {"who", target->subject()}},
                              "A sent mail can't be unsent, so its line stays: " + target->echo + ". To undo the change before it: kin undo "
                                  + it->id + ".", {}, actor);
        }
        if (!target)
            return {"error", {}, {}, "nothing to undo", {}, {}, {}};
    } else {
        target = m_journal.find(changeId);
        if (!target)
            return {"error", {}, {}, "no change " + changeId, {}, {}, {}};
    }
    const QJsonObject call{{"change", target->id}, {"edit", edit}};
    if (target->status != "applied" || target->edits.isEmpty())
        return {"error", {}, {}, "change " + target->id + " wrote nothing to undo", {}, {}, {}};
    if (target->op == "forget")
        return {"error", {}, {}, "a forget can't be undone", {}, {}, {}};
    if (target->op == "mail_sent")
        return refuse("undo", {{"change", target->id}, {"who", target->subject()}},
                      "A sent mail can't be unsent, so its line stays: " + target->echo + ".", {}, actor);
    if (target->op.startsWith("mail_"))
        return {"error", {}, {}, "change " + target->id + " is Kin's own note about sending a mail; there is nothing to undo", {}, {}, {}};
    if (edit >= target->edits.size())
        return {"error", {}, {}, QString("change %1 has %2 edits").arg(target->id).arg(target->edits.size()), {}, {}, {}};
    if (m_journal.undone(target->id, edit))
        return refuse("undo", call, "that change is already undone", {}, actor);
    QVector<int> indices;
    for (int i = 0; i < target->edits.size(); ++i) {
        if ((edit < 0 || i == edit) && !m_journal.undone(target->id, i))
            indices << i;
    }
    Change change = start("undo", actor, {}, call);
    change.undoes = target->id;
    if (edit >= 0)
        change.undoEdits = {edit};
    return commit(change, [&](Change &c, Files &files, QString *reason) {
        QJsonArray conflicts;
        // Undo never brings a mail that went back to the outbox, nor touches
        // one while it is being sent.
        qsizetype gone = 0;
        for (const Edit &e : target->edits) {
            if (!e.file.startsWith("drafts/"))
                continue;
            QString ignored;
            PersonText *p = files.exists(e.file) ? files.open(e.file, &ignored) : nullptr;
            if (p && !draftFrom(e.file, *p).state.isEmpty()) {
                *reason = "Not undone: that draft is being sent, or Kin isn't sure whether it was. Settle that first.";
                return false;
            }
            gone += mailSent(QFileInfo(e.file).completeBaseName());
        }
        if (gone && gone == target->edits.size()) {
            *reason = "Not undone: that mail was sent, and a sent mail can't be unsent.";
            return false;
        }
        for (auto i = indices.crbegin(); i != indices.crend(); ++i) {
            const Edit &e = target->edits[*i];
            if (e.file.startsWith("drafts/") && mailSent(QFileInfo(e.file).completeBaseName()))
                continue;
            QString path = e.file;
            if (e.line != "file" && !files.exists(path)) {
                if (const Record *r = m_vault.byId(e.subject))
                    path = r->path;
            }
            auto conflict = [&](const QString &now) { conflicts << QJsonObject{{"file", path}, {"line", e.line}, {"now", now}, {"undo", e.before}}; };
            if (e.line == "file") {
                const bool exists = files.exists(path);
                PersonText *p = exists ? files.open(path, reason) : nullptr;
                if (exists && !p)
                    return false;
                const QString now = p ? p->text() : QString();
                if (e.after.isEmpty()) {   // it was deleted: put it back
                    if (exists && now != e.before && !restoreAnyway) {
                        conflict(now);
                        continue;
                    }
                    if (!exists || now != e.before) {
                        files.create(path, e.before);
                        c.edits << Edit{path, e.subject, "file", e.kind, now, e.before};
                    }
                } else if (!exists) {
                    continue;   // already gone
                } else if (now != e.after && !restoreAnyway) {
                    conflict(now);
                } else if (e.before.isEmpty()) {
                    files.remove(path);
                    c.edits << Edit{path, e.subject, "file", e.kind, now, {}};
                } else {
                    *p = PersonText(e.before);
                    c.edits << Edit{path, e.subject, "file", e.kind, now, e.before};
                }
                continue;
            }
            PersonText *p = files.open(path, reason);
            if (!p)
                return false;
            if (e.line.startsWith("fm:")) {
                const QString key = e.line.mid(3);
                const QString now = p->keyText(key);
                if (now != e.after && !restoreAnyway) {
                    conflict(now);
                    continue;
                }
                p->restoreKey(key, e.before);
                c.edits << Edit{path, e.subject, e.line, e.kind, now, e.before};
                continue;
            }
            const int n = p->lineOf(e.line);
            const QString now = n < 0 ? QString() : p->lines()[n];
            if (e.before.isEmpty()) {   // it was added: take it out
                if (n < 0)
                    continue;
                if (now != e.after && !restoreAnyway) {
                    conflict(now);
                    continue;
                }
                p->replaceLine(e.line, {});
            } else if (e.after.isEmpty() || n < 0) {   // it was removed (or is gone): put it back
                if (n >= 0 && now != e.before && !restoreAnyway) {
                    conflict(now);
                    continue;
                }
                if (n < 0 && !e.after.isEmpty() && !restoreAnyway) {
                    conflict(now);
                    continue;
                }
                if (n >= 0)
                    p->replaceLine(e.line, e.before);
                else
                    p->insertLine(sectionOf(e.before), e.before);
            } else {
                if (now != e.after && !restoreAnyway) {
                    conflict(now);
                    continue;
                }
                p->replaceLine(e.line, e.before);
            }
            c.edits << Edit{path, e.subject, e.line, e.kind, now, e.before};
        }
        if (!conflicts.isEmpty()) {
            c.status = "conflict";
            c.candidates = conflicts;
            *reason = conflicts.size() == 1 ? "that line was edited since; restore it anyway?"
                                            : QString("%1 lines were edited since; restore them anyway?").arg(conflicts.size());
            return false;
        }
        if (const auto it = files.texts.constFind(signaturePath()); it != files.texts.cend() && !files.removed.contains(signaturePath())) {
            if (const QString lost = lostSignatureImage(m_folder, it->text()); !lost.isEmpty()) {
                *reason = "Not undone: Kin no longer has the picture \"" + lost + "\" that signature showed.";
                return false;
            }
        }
        // Whatever the change was, an agent's undo leaves a "not interested" standing.
        for (const Record &r : m_vault.records()) {
            const auto now = files.texts.constFind(r.path);
            if (isOwner(actor.client) || !maybeNo(r.outreach) || now == files.texts.cend())
                continue;
            if (files.removed.contains(r.path) || !maybeNo(now->frontMatter().scalar("outreach"))) {
                *reason = "Not undone: that would take \"" + r.outreach + "\" off " + r.name + ", and only you can do that, not " + actor.client + ".";
                return false;
            }
        }
        c.echo = "Undid: " + target->echo;
        return true;
    });
}

Result Writer::merge(const QString &keepWho, const QString &goneWho, const Actor &actor) {
    const Record *r;
    if (Result e = found(keepWho, &r); !r)
        return e;
    const QString keepId = r->id;
    if (Result e = found(goneWho, &r); !r)
        return e;
    const QString goneId = r->id;
    const Record *keep = m_vault.byId(keepId), *gone = m_vault.byId(goneId);
    if (keepId == goneId)
        return {"error", {}, {}, keep->name + " is already one record", {}, {}, {}};
    if (keep->isOrg != gone->isOrg)
        return {"error", {}, {}, "a person and an org can't be merged", {}, {}, {}};
    Change change = start("merge", actor, {}, {{"keep", keepId}, {"gone", goneId}});
    Result result = commit(change, [&](Change &c, Files &files, QString *reason) {
        const Record *keep = m_vault.byId(keepId), *gone = m_vault.byId(goneId);
        if (!keep || !gone) {
            *reason = "one of the two is no longer in Kin";
            return false;
        }
        PersonText *pk = files.open(keep->path, reason);
        PersonText *pg = pk ? files.open(gone->path, reason) : nullptr;
        if (!pg)
            return false;
        const QString goneText = pg->text();

        // Gone's lines join keep's, each with its source; an id keep already
        // uses gets a new one, and a fact keep already holds isn't repeated.
        static const QRegularExpression idAtEnd("(?:^|\\s)\\^([A-Za-z0-9-]+)\\s*$");
        QSet<QString> taken = pk->ids();
        QSet<QString> keepFacts;
        for (const Fact &f : pk->facts())
            keepFacts << f.key.toLower() + '\n' + f.value;
        QHash<QString, Fact> goneFacts;
        for (const Fact &f : pg->facts())
            goneFacts.insert(pg->lines()[f.line], f);
        for (Section section : {Section::Next, Section::Facts, Section::Timeline}) {
            for (QString line : pg->sectionLines(section)) {
                if (section == Section::Facts && goneFacts.contains(line)) {
                    const Fact &f = goneFacts[line];
                    if (keepFacts.contains(f.key.toLower() + '\n' + f.value))
                        continue;
                }
                if (const auto m = idAtEnd.match(line); m.hasMatch()) {
                    if (taken.contains(m.captured(1)))
                        line = line.left(m.capturedStart(1)) + newId("k-", taken);
                    taken << idAtEnd.match(line).captured(1);
                }
                pk->insertLine(section, line);
            }
        }

        const FrontMatter kf = pk->frontMatter(), gf = pg->frontMatter();
        auto join = [](QStringList list, const QStringList &more, const QString &except = {}) {
            for (const QString &item : more) {
                const bool known = item.compare(except, Qt::CaseInsensitive) == 0
                                   || std::any_of(list.begin(), list.end(), [&](const QString &x) { return x.compare(item, Qt::CaseInsensitive) == 0; });
                if (!known && !item.trimmed().isEmpty())
                    list << item;
            }
            return list;
        };
        const QStringList aliases = join(kf.list("aliases"), QStringList{gone->name} + gone->aliases, keep->name);
        if (aliases != kf.list("aliases"))
            pk->setListKey("aliases", aliases);
        for (const char *key : {"emails", "phones"}) {
            const QStringList joined = join(kf.list(key), gf.list(key));
            if (joined != kf.list(key))
                pk->setListKey(key, joined);
        }
        for (const char *key : {"kind", "org", "rhythm", "how_we_met"}) {
            if (kf.scalar(key).trimmed().isEmpty() && !gf.scalar(key).trimmed().isEmpty())
                pk->setKey(key, gf.scalar(key).trimmed());
        }
        // Whoever got furthest decides, so a "not interested" on either stays.
        // One Kin can't read might be a no, so it stays too, unless the other is a plain no.
        const auto rank = [](const QString &status) {
            const qsizetype i = outreachStatuses().indexOf(status), no = outreachStatuses().size();
            return status.isEmpty() ? -1 : i < 0 ? no : status == "not interested" ? no + 1 : i;
        };
        if (rank(gone->outreach) > rank(keep->outreach))
            pk->setKey("outreach", gone->outreach);
        for (const Draft &d : readDrafts(m_folder)) {
            if (d.person != goneId)
                continue;
            PersonText *p = files.open(d.path, reason);
            if (!p)
                return false;
            p->setKey("person", keepId);
        }
        QStringList distinct = join(kf.list("distinct_from"), gf.list("distinct_from"));
        distinct.removeAll(goneId);
        distinct.removeAll(keepId);
        if (distinct != kf.list("distinct_from"))
            pk->setListKey("distinct_from", distinct);
        const QString notes = pg->notes().trimmed();
        if (!notes.isEmpty())
            pk->appendToNotes(QStringList{"From " + gone->name + ":"} + notes.split('\n'));

        // Links to gone, and ids that name gone, now point at keep.
        const QString goneSlug = QFileInfo(gone->path).completeBaseName(), keepSlug = QFileInfo(keep->path).completeBaseName();
        const QRegularExpression link("\\[\\[((?:people/|orgs/)?)" + QRegularExpression::escape(goneSlug) + "(?:\\.md)?(\\|[^\\]]*)?\\]\\]");
        for (const Record &other : m_vault.records()) {
            if (other.id == goneId)
                continue;
            QFile file(m_folder + '/' + other.path);
            if (other.id != keepId && (!file.open(QIODevice::ReadOnly) || !QString::fromUtf8(file.readAll()).contains(QRegularExpression(
                    QRegularExpression::escape(goneSlug) + "|" + QRegularExpression::escape(goneId)))))
                continue;
            PersonText *p = files.open(other.path, reason);
            if (!p)
                return false;
            const QString text = p->text();
            QString linked = text;
            linked.replace(link, "[[\\1" + keepSlug + "\\2]]");
            if (linked != text)
                *p = PersonText(linked);
            const FrontMatter fm = p->frontMatter();
            if (fm.list("distinct_from").contains(goneId)) {
                QStringList list = fm.list("distinct_from");
                list.replaceInStrings(QRegularExpression("^" + QRegularExpression::escape(goneId) + "$"), keepId);
                list.removeDuplicates();
                list.removeAll(other.id);
                p->setListKey("distinct_from", list);
            }
            if (fm.scalar("org") == goneId)
                p->setKey("org", keepId);
        }
        for (auto it = files.texts.cbegin(); it != files.texts.cend(); ++it) {
            if (it.key() != gone->path && it->text() != files.original.value(it.key())) {
                const Record *owner = m_vault.byPath(it.key());
                c.edits << Edit{it.key(), owner ? owner->id : it.key().startsWith("drafts/") ? keepId : QString(), "file", "merge", files.original.value(it.key()), it->text()};
            }
        }
        files.remove(gone->path);
        c.edits << Edit{gone->path, goneId, "file", "merge", goneText, {}};
        c.echo = "Merged " + gone->name + " into " + keep->name;
        return true;
    });
    if (result.status == "applied")
        result.extra = {{"keep", keepId}, {"gone", goneId}};
    return result;
}

Result Writer::forget(const QString &who, const Actor &actor, bool backups, QDate today) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    const QStringList names = QStringList{name, who} + r->aliases + r->emails + r->phones;
    QStringList unclear;   // drafts Kin can't tell whose they are
    // The journal keeps only the id: no name, no text.
    Result result = commit(start("forget", actor, {}, {{"subject", id}}), [&](Change &c, Files &files, QString *reason) {
        const Record *now = m_vault.byId(id);
        if (!now) {
            *reason = "they are no longer in Kin";
            return false;
        }
        if (!m_journal.scrub(id, names, reason))
            return false;
        files.remove(now->path);
        // Every file in drafts/ that names them, also a copy or one Kin doesn't load.
        const QDir drafts(m_folder + "/drafts");
        for (const QString &file : drafts.entryList({"*.md"}, QDir::Files, QDir::Name)) {
            const QString path = "drafts/" + file;
            QFile in(drafts.filePath(file));
            const QString person = in.open(QIODevice::ReadOnly) ? draftFrom(path, PersonText(QString::fromUtf8(in.readAll()))).person : QString();
            if (person == id && Files::allowed(path))
                files.remove(path);
            else if (person == id || person.isEmpty())
                unclear << path;
        }
        c.echo = "Forgot a person";
        return true;
    });
    if (result.status != "applied")
        return result;
    result.echo = "Forgot " + name + ".";
    result.extra = {{"forgot", id}};
    if (!unclear.isEmpty()) {
        result.extra["unclear"] = QJsonArray::fromStringList(unclear);
        result.echo += " Kin can't read who " + unclear.join(", ") + (unclear.size() == 1 ? " is" : " are") + " for; look at "
                       + (unclear.size() == 1 ? "it" : "them") + " yourself.";
    }
    if (backups) {
        const QDate until = today.addDays(30);
        result.extra["backups_until"] = until.toString(Qt::ISODate);
        result.echo += " " + name + " stays in the nightly backups until " + inWords(until) + ".";
    }
    return result;
}
