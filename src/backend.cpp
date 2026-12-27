#include "backend.h"

#include <QDir>
#include <QFileInfo>
#include <QEventLoopLocker>
#include <QGuiApplication>
#include <QBuffer>
#include <QClipboard>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

#include "agent.h"
#include "mail.h"
#include "outbound.h"
#include "portalfilepicker.h"
#include "privatestore.h"
#include "shortform.h"
#include "vcard.h"

namespace {

// A line as the files keep it, without its [via:: …] and ^k- id.
QString clean(QString line) {
    static const QRegularExpression id(R"( \^k-\w+\s*$)"), via(R"( \[via:: [^\]]*\]\s*$)");
    line.remove(id);
    line.remove(via);
    return line.trimmed();
}

// A fact's value, the latest one after an arrow, without the date it changed.
QString factValue(const QString &rest) {
    static const QRegularExpression date(R"( \(\d{4}-\d\d-\d\d\)$)");
    QString v = rest.section(QStringLiteral(" → "), -1);
    v.remove(date);
    return v.trimmed();
}

QVariantMap item(const QJsonObject &change, int index, const QJsonObject &edit, const QHash<QString, QString> &names) {
    static const QRegularExpression entry(R"(^- (\d{4}-\d\d-\d\d) ([^:]+?)(?:: (.*))?$)"), followup(R"(^- \[(.)\] (\d{4}-\d\d-\d\d) (.*)$)"),
        fact(R"(^- ([^:]+): (.*)$)");
    const QString op = change["op"].toString(), kind = edit["kind"].toString(), subject = edit["subject"].toString();
    QVariantMap i{{"change", change["id"].toString()}, {"edit", index}, {"person", subject}, {"name", names.value(subject, subject)},
                  {"label", op == "record" || op == "log" || op == "mail_sent" ? kind : op}, {"kind", kind}, {"undone", change["undone"].toBool()},
                  {"file", edit["file"].toString()}, {"before", edit["before"].toString()}, {"after", edit["after"].toString()}};
    const QString after = clean(edit["after"].toString()), before = clean(edit["before"].toString());
    if (kind == "entry") {
        const auto m = entry.match(after.isEmpty() ? before : after);
        i["date"] = m.captured(1);
        i["type"] = m.captured(2);
        i["text"] = m.captured(3);
    } else if (kind == "followup") {
        const auto m = followup.match(after.isEmpty() ? before : after);
        i["done"] = m.captured(1) == "x";
        i["due"] = m.captured(2);
        i["text"] = m.captured(3);
    } else if (kind == "fact") {
        const auto now = fact.match(after), was = fact.match(before);
        i["key"] = now.hasMatch() ? now.captured(1) : was.captured(1);
        i["value"] = now.hasMatch() ? factValue(now.captured(2)) : QString();
        i["was"] = was.hasMatch() ? factValue(was.captured(2)) : QString();
    } else if (kind == "outreach") {
        i["text"] = after.section(':', 1).trimmed();
    } else if (kind == "draft") {
        // The mail in it, not the file around it.
        for (const QString side : {"before", "after"}) {
            const Draft d = draftFrom({}, PersonText(edit[side].toString()));
            if (d.subject.isEmpty())
                continue;
            i[side] = d.to + '\n' + d.subject + "\n\n" + d.text;
            i["text"] = d.subject;
        }
    } else if (kind == "signature") {
        // How it reads, or where that is the same, the part of the file that isn't.
        QStringList sides[2];
        int same = 0;
        for (int n = 0; n < 2; ++n) {
            const QJsonObject file = QJsonDocument::fromJson(edit[n ? "after" : "before"].toString().toUtf8()).object();
            QJsonObject layout = file;
            layout.remove("images");
            sides[n] = QString::fromUtf8(QJsonDocument(file).toJson()).split('\n');
            i[n ? "after" : "before"] = file.isEmpty() ? QString() : Signature{layout, {}}.plain();
        }
        if (i["before"] == i["after"]) {
            while (same < sides[0].size() && same < sides[1].size() && sides[0][same] == sides[1][same])
                ++same;
            i["before"] = sides[0].mid(std::max(0, same - 2)).join('\n');
            i["after"] = sides[1].mid(std::max(0, same - 2)).join('\n');
        }
        i["text"] = change["echo"].toString().section("Signature: ", -1);
    } else {
        i["text"] = after.isEmpty() ? before : after;
    }
    return i;
}

// A picture as Qt's rich text can show it: decoded here, because that text
// hangs on one it can't read, and with its corners rounded, because it doesn't
// do that. Twice the size, for a sharp screen.
QString onScreen(const SignatureImage &image, QSize shown, int radius) {
    QImage from = QImage::fromData(image.picture.data);
    if (from.isNull())
        return {};
    from = from.scaled(shown * 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage to(from.size(), QImage::Format_ARGB32_Premultiplied);
    to.fill(Qt::transparent);
    QPainter painter(&to);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath corners;
    corners.addRoundedRect(QRectF(to.rect()), radius * 2, radius * 2);
    painter.setClipPath(corners);
    painter.drawImage(0, 0, from);
    painter.end();
    QByteArray png;
    QBuffer buffer(&png);
    return buffer.open(QIODevice::WriteOnly) && to.save(&buffer, "PNG") ? "data:image/png;base64," + QString::fromLatin1(png.toBase64()) : QString();
}

// What caused a change: its sentence, else the mail or note it came from.
QString cause(const QJsonObject &c) {
    const QJsonObject s = c["source"].toObject();
    const QString what = s["quote"].toString() + s["ref"].toString() + s["title"].toString();
    return c["actor"].toString() + '\n' + (what.isEmpty() ? c["id"].toString() : what);
}

bool cantReach(const QString &error) { return error.startsWith("can't reach"); }

} // namespace

Backend::Backend(Dispatch dispatch, const QString &stateDir, const QString &privateDir, QDate today, const QString &kin,
                 QObject *parent)
    : QObject(parent), m_dispatch(std::make_unique<Dispatch>(std::move(dispatch))), m_stateDir(stateDir),
      m_privateDir(privateDir), m_kin(kin), m_today(today) {
    // One worker, so commands run in the order they were given and Dispatch
    // (and its writer, in local mode) is only ever used by one thread.
    m_pool.setMaxThreadCount(1);
    Actor actor = m_dispatch->actor();
    m_openedBy = actor.client;
    actor.client = "window";
    m_dispatch->setActor(actor);
    m_opener = !QStandardPaths::findExecutable("omarchy-launch-editor").isEmpty() ? "omarchy-launch-editor" : "xdg-open";
    setPicker(new PortalFilePicker);

    // While the window is active, a cheap look at the newest change every 3 s
    // shows what an agent or another computer wrote (the server can't push).
    m_poll.setInterval(3000);
    connect(&m_poll, &QTimer::timeout, this, [this] {
        if (!m_online || m_busy) {
            if (!m_busy)
                refresh();
            return;
        }
        ++m_busy;
        m_pool.start([this] {
            const CommandResult r = m_dispatch->call("changes", {{"limit", 1}}, 5000);
            QMetaObject::invokeMethod(this, [this, r] {
                --m_busy;
                const QJsonArray last = r.json["changes"].toArray();
                const QString newest = last.isEmpty() ? QString() : last.last()["id"].toString();
                if (!r.error.isEmpty() || newest != m_newest)
                    refresh();
            }, Qt::QueuedConnection);
        });
    });

    QDir().mkpath(m_stateDir + "/jobs");
    m_watcher.addPath(m_stateDir + "/jobs");
    PrivateStore store(m_privateDir);   // makes the folder, so it can be watched
    m_watcher.addPath(m_privateDir);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &path) {
        if (path == m_privateDir)
            loadPrivate();
        else
            readJobs();
        emit changed();
    });
    readJobs();
    refresh();
}

Backend::~Backend() {
    m_pool.clear();
    m_pool.waitForDone();
}

QString Backend::where() const {
    if (m_dispatch->remote())
        return QUrl(m_dispatch->where()).host();
    QString folder = QDir::cleanPath(m_dispatch->where());
    const QString home = QDir::homePath();
    if (folder == home || folder.startsWith(home + '/'))
        folder.replace(0, home.size(), "~");
    return folder;
}

QString Backend::agentName() const {
    const QString agent = QFileInfo(m_dispatch->settings().agent).fileName();
    return agent == "claude" ? QStringLiteral("Claude Code") : agent;
}

bool Backend::agentReady() const { return !QStandardPaths::findExecutable(m_dispatch->settings().agent).isEmpty(); }

void Backend::setActive(bool active) {
    if (active == m_active)
        return;
    m_active = active;
    if (active) {
        refresh();
        m_poll.start();
    } else {
        m_poll.stop();
    }
    emit changed();
}

void Backend::setQuery(const QString &query) {
    if (query == m_query)
        return;
    m_query = query;
    const QString q = query.trimmed();
    if (q.isEmpty()) {
        m_found.clear();
        emit changed();
        return;
    }
    // Names and organisations at once; the words in their files from the
    // search command, after.
    m_found.clear();
    for (const QVariant &p : std::as_const(m_people)) {
        const QVariantMap m = p.toMap();
        if (m["name"].toString().contains(q, Qt::CaseInsensitive) || m["org"].toMap()["name"].toString().contains(q, Qt::CaseInsensitive))
            m_found << QVariantMap{{"person", m["id"]}, {"name", m["name"]}, {"line", QString()}};
    }
    emit changed();
    ++m_busy;
    m_pool.start([this, q] {
        const CommandResult r = m_dispatch->call("search", {{"text", q}});
        QMetaObject::invokeMethod(this, [this, q, r] {
            --m_busy;
            if (q != m_query.trimmed() || !r.error.isEmpty())
                return;
            QStringList have;
            for (const QVariant &f : std::as_const(m_found))
                have << f.toMap()["person"].toString();
            for (const QJsonValue &h : r.json["hits"].toArray()) {
                const QJsonObject p = h["person"].toObject();
                if (have.contains(p["id"].toString()))
                    continue;
                have << p["id"].toString();
                m_found << QVariantMap{{"person", p["id"].toString()}, {"name", p["name"].toString()}, {"line", h["line"].toString()}};
            }
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void Backend::run(const QString &name, const QJsonObject &args, std::function<void(const CommandResult &)> after) {
    act(name.isEmpty() ? std::function<CommandResult()>() : [this, name, args, opener = m_openedBy] {
        // In a window that an agent opened, these are the agent's: it can't take back a "not interested".
        const Actor window = m_dispatch->actor();
        if (Actor agent = window; !isOwner(opener) && (name == "set-outreach" || name == "undo")) {
            agent.client = opener;
            m_dispatch->setActor(agent);
        }
        const CommandResult r = m_dispatch->call(name, args);
        m_dispatch->setActor(window);
        return r;
    }, after);
}

void Backend::act(std::function<CommandResult()> action, std::function<void(const CommandResult &)> after) {
    // The app stays up, windowless, until a write it was given has finished.
    auto lock = std::make_shared<QEventLoopLocker>();
    const QString open = m_openId, known = m_signature["version"].toString();
    ++m_busy;
    m_pool.start([this, action, after, open, known, lock] {
        Snapshot s;
        if (action)
            s.action = action();
        s.today = m_dispatch->call("today", {});
        if (s.today.error.isEmpty()) {
            s.people = m_dispatch->call("people", {});
            s.changes = m_dispatch->call("changes", {{"limit", 1000}});
            s.outreach = m_dispatch->call("outreach", {});
            s.outbox = m_dispatch->call("outbox", {});
            s.signature = m_dispatch->call("signature", {{"images", true}, {"known", known}});
            if (!open.isEmpty())
                s.show = m_dispatch->call("show", {{"person", open}});
        }
        QMetaObject::invokeMethod(this, [this, s, action, after, lock] {
            --m_busy;
            if (action) {
                const QString status = s.action.json["status"].toString();
                if (!s.action.error.isEmpty() && !cantReach(s.action.error))
                    m_notice = s.action.error;
                else if (status == "conflict")
                    emit conflict(s.action.json.toVariantMap());
                else if (status == "refused" || status == "failed")
                    m_notice = s.action.json["reason"].toString();
                if (after)
                    after(s.action);
            }
            apply(s);
        }, Qt::QueuedConnection);
    });
}

void Backend::refresh() { run({}, {}); }

void Backend::apply(const Snapshot &s) {
    const QString error = !s.today.error.isEmpty() ? s.today.error : !s.people.error.isEmpty() ? s.people.error : s.changes.error;
    m_loaded = true;
    if (!error.isEmpty()) {
        // Nothing stale: an old list could be acted on as if it were true.
        m_online = !cantReach(error);
        m_problem = m_online ? error : QString();
        m_owed.clear(), m_quiet.clear(), m_review.clear(), m_people.clear(), m_kinds.clear(), m_changes.clear(), m_found.clear();
        m_person.clear(), m_counts.clear(), m_outreach.clear(), m_drafts.clear();
        m_signature = {};
        m_changeCount = 0;
        m_clearDeck = false;
        emit changed();
        return;
    }
    m_online = true;
    m_problem.clear();

    m_names.clear();
    m_people = s.people.json["people"].toArray().toVariantList();
    for (const QJsonValue &p : s.people.json["people"].toArray())
        m_names.insert(p["id"].toString(), p["name"].toString());
    m_kinds = s.people.json["kinds"].toArray().toVariantList();
    // Someone added from the window opens once the list has them; after
    // this update, so the window's openPerson starts from a settled state.
    if (!m_openName.isEmpty()) {
        if (const QString id = m_names.key(m_openName); !id.isEmpty())
            QMetaObject::invokeMethod(this, [this, id] { emit added(id); }, Qt::QueuedConnection);
        m_openName.clear();
    }

    m_outreach = s.outreach.json["outreach"].toArray().toVariantList();
    m_drafts = s.outbox.json["drafts"].toArray().toVariantList();
    // The same version comes without its pictures, which are here already.
    QJsonObject signature = s.signature.error.isEmpty() ? s.signature.json : QJsonObject{{"problem", s.signature.error}};
    const QJsonArray pictures = signature["images"].toArray();
    const bool asked = m_askedAgain;
    m_askedAgain = false;
    if (!pictures.isEmpty() && !pictures[0].toObject().contains("data")) {
        if (signature["version"] == m_signature["version"]) {
            signature["images"] = m_signature["images"];
        } else {
            // They aren't here after all: an answer in between failed. Ask for
            // all of it, at once the first time and then with the next look.
            signature["version"] = "";
            m_askedAgain = true;
            if (!asked)
                QMetaObject::invokeMethod(this, &Backend::refresh, Qt::QueuedConnection);
        }
    }
    m_signature = signature;

    const QJsonObject t = s.today.json;
    m_owed = t["owed"].toArray().toVariantList();
    m_quiet = t["quiet"].toArray().toVariantList();
    m_counts = t["counts"].toObject().toVariantMap();
    m_clearDeck = t["clear_deck"].toBool();
    m_seenAt = t["seen_at"].toString();
    m_waiting = t["waiting"].toArray();

    // To review: what's waiting for a choice, then the agent's jobs, then
    // what agents wrote since you looked. Your own actions here aren't news.
    m_candidates.clear();
    for (const QJsonValue &w : std::as_const(m_waiting))
        m_candidates.insert(w["id"].toString(), w["candidates"].toArray());
    QJsonArray agents;
    for (const QJsonValue &c : t["review"].toArray()) {
        if (!c["actor"].toString().startsWith("window"))
            agents << c;
    }
    m_agentGroups.clear();
    QJsonArray imported;
    for (const QJsonValue &w : std::as_const(m_waiting)) {
        if (w["source"]["kind"].toString() == "import")
            imported << w;
        else
            m_agentGroups << group(QJsonArray{w}, m_names, m_candidates);
    }
    m_agentGroups << group(imported, m_names, m_candidates);
    m_agentGroups << group(agents, m_names, m_candidates);

    const QJsonArray all = s.changes.json["changes"].toArray();
    m_newest = all.isEmpty() ? QString() : all.last()["id"].toString();
    m_changeCount = int(all.size());
    m_changes = group(all, m_names, m_candidates);

    if (!m_openId.isEmpty()) {
        m_personJson = s.show.error.isEmpty() ? s.show.json.toVariantMap() : QVariantMap();
        if (!s.show.error.isEmpty())
            m_openId.clear();
        loadPrivate();
    }
    readJobs();
    emit changed();
}

QVariantList Backend::group(const QJsonArray &changes, const QHash<QString, QString> &names,
                            const QHash<QString, QJsonArray> &candidates) {
    QVariantList groups;
    QString last;
    for (const QJsonValue &v : changes) {
        const QJsonObject c = v.toObject();
        const QString op = c["op"].toString(), status = c["status"].toString();
        // The mark Kin sets before it sends; what came of it has a line of its own.
        if (op == "seen" || (op == "mail_started" && status == "applied"))
            continue;
        const QJsonObject call = c["call"].toObject();
        const QString who = call["who"].toString();
        // An import is one group, whatever its size: a card per pending item.
        if (status == "pending" && c["source"]["kind"].toString() == "import") {
            const QString key = "import " + c["source"]["ref"].toString() + " " + c["source"]["at"].toString();
            const QVariantMap card{{"pending", c["id"].toString()}, {"name", call["name"].toString()},
                                   {"emails", call["emails"].toArray().toVariantList()},
                                   {"phones", call["phones"].toArray().toVariantList()}, {"org", call["org"].toString()},
                                   {"waiting", candidates.contains(c["id"].toString())},
                                   {"candidates", (c.contains("candidates") ? c["candidates"].toArray() : candidates.value(c["id"].toString())).toVariantList()}};
            if (key == last && !groups.isEmpty()) {
                QVariantMap g = groups.takeLast().toMap();
                g["cards"] = g["cards"].toList() << card;
                g["changes"] = g["changes"].toStringList() << c["id"].toString();
                groups << g;
                continue;
            }
            last = key;
            groups << QVariantMap{{"kind", "import"}, {"actor", c["actor"].toString()}, {"at", c["at"].toString()},
                                  {"source", c["source"].toObject().toVariantMap()}, {"file", c["source"]["ref"].toString()},
                                  {"changes", QStringList{c["id"].toString()}}, {"items", QVariantList{}},
                                  {"cards", QVariantList{card}}};
            continue;
        }
        if (status == "pending") {
            groups << QVariantMap{{"kind", "waiting"}, {"pending", c["id"].toString()}, {"who", who}, {"actor", c["actor"].toString()},
                                  {"at", c["at"].toString()}, {"source", c["source"].toObject().toVariantMap()},
                                  {"sentence", c["source"]["quote"].toString()}, {"changes", QStringList{c["id"].toString()}},
                                  {"items", QVariantList{}},
                                  {"candidates", (c.contains("candidates") ? c["candidates"].toArray() : candidates.value(c["id"].toString())).toVariantList()}};
            last.clear();
            continue;
        }
        QVariantList items;
        if (status == "refused") {
            items << QVariantMap{{"change", c["id"].toString()}, {"edit", -1}, {"label", "refused"}, {"kind", "refused"},
                                 {"name", who}, {"text", c["reason"].toString()}, {"undone", false}};
        } else {
            const bool kept = op == "mail_not_sent" || op == "mail_unsure";   // the draft is still there; its echo says why
            const QJsonArray edits = kept ? QJsonArray() : c["edits"].toArray();
            for (int i = 0; i < edits.size(); ++i) {
                if (op != "mail_sent" || edits[i]["kind"].toString() != "draft")
                    items << item(c, i, edits[i].toObject(), names);
            }
            if (edits.isEmpty())
                items << QVariantMap{{"change", c["id"].toString()}, {"edit", -1}, {"label", op}, {"kind", op},
                                     {"name", names.value(who, who)}, {"text", c["echo"].toString()}, {"undone", c["undone"].toBool()}};
        }
        // The side pane on Changes shows the part of the call that made each line.
        for (QVariant &it : items) {
            QVariantMap m = it.toMap();
            m["op"] = op;
            m["call"] = call.toVariantMap();
            it = m;
        }
        const QString key = cause(c);
        if (key == last && !groups.isEmpty()) {
            QVariantMap g = groups.takeLast().toMap();
            g["items"] = g["items"].toList() + items;
            g["changes"] = g["changes"].toStringList() << c["id"].toString();
            groups << g;
            continue;
        }
        last = key;
        groups << QVariantMap{{"kind", "changes"}, {"actor", c["actor"].toString()}, {"at", c["at"].toString()},
                              {"source", c["source"].toObject().toVariantMap()}, {"sentence", c["source"]["quote"].toString()},
                              {"changes", QStringList{c["id"].toString()}}, {"items", items}};
    }
    std::reverse(groups.begin(), groups.end());
    return groups;
}

void Backend::readJobs() {
    // ponytail: every job file read on each change; prune old ones if the folder ever grows to thousands.
    const QDateTime seen = QDateTime::fromString(m_seenAt, Qt::ISODate);
    QVariantList jobs;
    for (const Job &j : AgentJobs(m_stateDir).jobs()) {
        if (j.status == "done" && (j.outcome == "applied" || (seen.isValid() && j.finished <= seen)))
            continue;
        jobs << QVariantMap{{"kind", "job"},
                            {"at", j.queued.toString(Qt::ISODate)},
                            {"sentence", j.sentence},
                            {"items", QVariantList{}},
                            {"changes", QStringList{}},
                            {"job", QVariantMap{{"id", j.id}, {"status", j.status}, {"outcome", j.outcome}, {"reply", j.reply},
                                                {"started", j.started.isValid() ? j.started.toMSecsSinceEpoch() : 0}}}};
    }
    // Waiting first, then jobs, then the changes, newest first.
    QVariantList review;
    const auto waits = [](const QVariant &g) { return g.toMap()["kind"] == "waiting" || g.toMap()["kind"] == "import"; };
    for (const QVariant &g : std::as_const(m_agentGroups)) {
        if (waits(g))
            review << g;
    }
    review << jobs;
    for (const QVariant &g : std::as_const(m_agentGroups)) {
        if (!waits(g))
            review << g;
    }
    m_review = review;
}

void Backend::loadPrivate() {
    if (m_openId.isEmpty() || m_personJson.isEmpty()) {
        m_person.clear();
        return;
    }
    QVariantMap p = m_personJson;
    QVariantList facts;
    for (const auto &[key, value] : PrivateStore(m_privateDir).facts(m_openId))
        facts << QVariantMap{{"key", key}, {"value", value}, {"locked", true}};
    p["private"] = facts;
    m_person = p;
}

void Backend::openPerson(const QString &id) {
    m_openId = id;
    m_personJson.clear();
    m_person.clear();
    emit changed();
    refresh();
}

void Backend::closePerson() {
    m_openId.clear();
    m_personJson.clear();
    m_person.clear();
    emit changed();
}

QVariantMap Backend::preview(const QString &text) const {
    const ShortForm form = parseShortForm(text.trimmed(), m_today, m_person.value("name").toString());
    return {{"shortForm", form.ok}, {"why", form.why}};
}

void Backend::mine(const CommandResult &r) {
    if (r.json["status"].toString() == "applied" && !r.json["change"].toString().isEmpty()) {
        m_undo << r.json["change"].toString();
        m_redo.clear();
    }
}

void Backend::submit(const QString &text) {
    const QString sentence = text.trimmed();
    if (sentence.isEmpty() || sentence.size() > 2000)
        return;
    const QString about = m_person.value("name").toString();
    if (const ShortForm form = parseShortForm(sentence, m_today, about); form.ok) {
        run("record", form.payload, [this](const CommandResult &r) { mine(r); });
        return;
    }
    if (AgentJobs(m_stateDir).enqueue(sentence, about).isEmpty()) {
        m_notice = tr("Can't write the job in %1.").arg(m_stateDir);
        emit changed();
        return;
    }
    // The runner is a separate kin process, so the job finishes even if the
    // window is closed; it returns at once when another runner has the queue.
    QProcess::startDetached(m_runner.isEmpty() ? m_kin : m_runner, {"jobs", "run"});
    readJobs();
    emit changed();
}

void Backend::retryJob(const QString &id) {
    const std::optional<Job> job = AgentJobs(m_stateDir).job(id);
    if (!job)
        return;
    QFile::remove(m_stateDir + "/jobs/" + id + ".json");
    AgentJobs(m_stateDir).enqueue(job->sentence, job->about);
    QProcess::startDetached(m_runner.isEmpty() ? m_kin : m_runner, {"jobs", "run"});
    readJobs();
    emit changed();
}

void Backend::done(const QString &person, const QString &line) {
    run("done", {{"person", person}, {"line", line}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::snooze(const QString &person, const QString &line) {
    run("snooze", {{"person", person}, {"line", line}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::notNow(const QString &person) {
    run("not-now", {{"person", person}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::dropRhythm(const QString &person) {
    run("drop-rhythm", {{"person", person}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::clearTheDeck(bool drop) {
    run("clear-deck", {{"drop", drop}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::choose(const QString &pending, int index) {
    const QJsonArray candidates = m_candidates.value(pending);
    const QString choice = index >= 0 && index < candidates.size() ? candidates[index]["id"].toString() : QStringLiteral("new");
    run("choose", {{"pending", pending}, {"choice", choice}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::importContacts() { m_picker->openContacts(); }

// The file is read here, as the command line does: only the cards go to Kin.
void Backend::importFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        m_notice = tr("Couldn't read %1.").arg(QFileInfo(path).fileName());
        emit changed();
        return;
    }
    QStringList problems;
    const QVector<Card> cards = readVcards(file.readAll(), &problems);
    if (cards.isEmpty()) {
        m_notice = tr("%1 has no contact cards Kin can read.").arg(QFileInfo(path).fileName());
        emit changed();
        return;
    }
    if (!problems.isEmpty())
        m_notice = tr("%Ln cards without a name were left out.", "", int(problems.size()));
    QJsonArray list;
    for (const Card &c : cards)
        list << c.toJson();
    run("import", {{"cards", list}, {"file", QFileInfo(path).fileName()}});
}

void Backend::addAllNew() { run("add-new", {}); }

void Backend::setPicker(FilePicker *picker) {
    delete m_picker;
    m_picker = picker;
    m_picker->setParent(this);
    connect(m_picker, &FilePicker::openSelected, this, [this](const QUrl &url) { importFile(url.toLocalFile()); });
    connect(m_picker, &FilePicker::failed, this, [this](const QString &message) {
        m_notice = message;
        emit changed();
    });
}

void Backend::dropPending(const QString &pending) {
    run("choose", {{"pending", pending}, {"choice", "drop"}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::undo(const QString &change, int edit) {
    QJsonObject args{{"change", change}};
    if (edit >= 0)
        args["edit"] = edit;
    m_conflictUndo = args;
    run("undo", args, [this](const CommandResult &r) { mine(r); });
}

void Backend::undoAll(const QStringList &changes) {
    // Newest first, so a later change to the same line is undone before the
    // one it built on.
    for (auto it = changes.crbegin(); it != changes.crend(); ++it)
        undo(*it);
}

void Backend::undoLast() {
    if (m_undo.isEmpty())
        return;
    const QString change = m_undo.takeLast();
    m_conflictUndo = {{"change", change}};
    run("undo", {{"change", change}}, [this](const CommandResult &r) {
        if (r.json["status"].toString() == "applied")
            m_redo << r.json["change"].toString();
    });
    emit changed();
}

void Backend::redo() {
    if (m_redo.isEmpty())
        return;
    // Undoing an undo puts the lines back as they were.
    const QString change = m_redo.takeLast();
    run("undo", {{"change", change}}, [this](const CommandResult &r) {
        if (r.json["status"].toString() == "applied")
            m_undo << r.json["change"].toString();
    });
    emit changed();
}

void Backend::resolveConflict(bool restore) {
    if (!restore || m_conflictUndo.isEmpty())
        return;
    QJsonObject args = m_conflictUndo;
    args["restore_anyway"] = true;
    run("undo", args, [this](const CommandResult &r) { mine(r); });
}

void Backend::markAllSeen() { run("seen", {}); }

void Backend::open(const QString &program, const QStringList &args) {
    if (!QProcess::startDetached(program, args)) {
        m_notice = tr("Couldn't start %1.").arg(program);
        emit changed();
    }
}

void Backend::copy(const QString &text, const QString &notice) {
    if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        app->clipboard()->setText(text);
    m_notice = notice;
    emit changed();
}

void Backend::openSource(const QVariantMap &source) {
    const QString ref = source.value("ref").toString().trimmed();
    if (ref.startsWith("http://") || ref.startsWith("https://")) {
        open("xdg-open", {ref});
    } else if (ref.startsWith('<') && ref.endsWith('>')) {
        open("xdg-open", {"mid:" + QString::fromUtf8(QUrl::toPercentEncoding(ref.mid(1, ref.size() - 2), "@"))});
    } else if (!ref.isEmpty()) {
        copy(ref, tr("Copied %1.").arg(ref));
    }
}

void Backend::editFile(const QString &file) {
    if (file.isEmpty())
        return;
    // The file opens where it lives. On a server, only a configured
    // [server] edit command can reach it; else the path is copied.
    if (!m_dispatch->remote()) {
        open(m_opener, {QDir(m_dispatch->where()).filePath(file)});
        return;
    }
    if (const QString edit = m_dispatch->settings().edit; !edit.isEmpty()) {
        // The name comes from the server, and the command may hand it to a
        // shell (ssh does), so only letters, digits, '.', '_' and '-' go
        // through, each part starting with a letter or digit (no "..", no
        // leading '-'), and the command starts without a shell of its own.
        static const QRegularExpression plain("^[\\p{L}\\p{N}][\\p{L}\\p{N}._-]*(/[\\p{L}\\p{N}][\\p{L}\\p{N}._-]*)*\\.md$");
        QStringList args = QProcess::splitCommand(edit);
        if (!plain.match(file).hasMatch() || args.isEmpty()) {
            m_notice = tr("Kin won't pass this file name to a command: %1").arg(file);
            emit changed();
            return;
        }
        for (QString &arg : args)
            arg.replace("{file}", file);
        open(args.takeFirst(), args);
        return;
    }
    copy(file, tr("Copied %1. Set edit under [server] in kin.toml to open it from here.").arg(file));
}

void Backend::editPrivate(const QString &person) {
    const QString path = PrivateStore(m_privateDir).ensure(person, name(person));
    if (!path.isEmpty())
        open(m_opener, {path});
}

void Backend::merge(const QString &keep, const QString &gone) {
    run("merge", {{"keep", keep}, {"gone", gone}}, [this, keep, gone](const CommandResult &r) {
        if (r.json["status"].toString() != "applied")
            return;
        mine(r);
        PrivateStore(m_privateDir).move(gone, keep);
        if (m_openId == gone)
            m_openId = keep;
    });
}

void Backend::forget(const QString &person) {
    run("forget", {{"person", person}, {"yes", true}}, [this, person](const CommandResult &r) {
        if (r.json["status"].toString() != "applied")
            return;
        PrivateStore(m_privateDir).remove(person);
        const QString who = name(person);
        m_notice = tr("Forgot %1.").arg(who);
        // The server's nightly backups still hold them for a while; say until when.
        if (const QDate until = QDate::fromString(r.json["backups_until"].toString(), Qt::ISODate); until.isValid())
            m_notice += " " + tr("%1 stays in the nightly backups until %2.").arg(who, QLocale().toString(until, "ddd d MMM yyyy"));
        if (m_openId == person)
            closePerson();
        emit forgotten(m_notice);
    });
}

QString Backend::cantSend() const { return isOwner(m_openedBy) ? mailOff(m_dispatch->settings()) : onlyTheOwner(m_openedBy); }

void Backend::setOutreach(const QString &person, const QString &status) {
    run("set-outreach", {{"person", person}, {"status", status}}, [this](const CommandResult &r) { mine(r); });
}

void Backend::saveDraft(const QString &person, const QString &draft, const QString &to, const QString &subject, const QString &text) {
    QJsonObject args{{"to", to}, {"subject", subject}, {"text", text}, {"source", QJsonObject{{"kind", "typed"}}}};
    args[draft.isEmpty() ? "person" : "draft"] = draft.isEmpty() ? person : draft;
    act([this, args, draft] { return m_dispatch->call(draft.isEmpty() ? "draft" : "change-draft", args); }, [this](const CommandResult &r) {
        mine(r);
        emit drafted(!r.error.isEmpty() ? r.error : r.json["reason"].toString());
    });
}

void Backend::dropDraft(const QString &draft) {
    run("drop-draft", {{"draft", draft}}, [this](const CommandResult &r) { mine(r); });
}

QVariantMap Backend::mailLooks(const QString &text, const QVariantMap &signature) const {
    QString problem;
    const Signature s = Signature::fromJson(QJsonObject::fromVariantMap(signature), &problem);
    const QString html = mailHtml(text, s, [&](const SignatureImage &image, QSize shown, int radius) {
        const QString source = onScreen(image, shown, radius);
        if (source.isEmpty())
            problem = "the picture \"" + image.id + "\" in your signature can't be read; replace it with kin signature image " + image.id + " <file>";
        return source;
    });
    QVariantList links;
    for (const QJsonValue &l : mailLinks(text, s)) {
        if (!l["named"].toBool())
            links << l.toVariant();
    }
    return {{"html", problem.isEmpty() ? html : mailHtml(text, {}, embedded)}, {"text", mailText(text, s)}, {"links", links}, {"alts", signatureAlts(s).toVariantList()}, {"problem", problem}, {"signed", !s.isEmpty()}};
}

void Backend::openMail(const QString &text, const QVariantMap &signature) {
    QString problem;
    const Signature s = Signature::fromJson(QJsonObject::fromVariantMap(signature), &problem);
    const QString path = problem.isEmpty() ? writePreview("mail", mailHtml(text, s, embedded), &problem) : QString();
    if (!path.isEmpty())
        return open(m_browser, {path});
    m_notice = problem;
    emit changed();
}

void Backend::sendDraft(const QVariantMap &draft, const QVariantMap &signature) {
    if (const QString why = cantSend(); !why.isEmpty()) {
        m_notice = why;
        emit changed();
        return;
    }
    m_notice = draft["quoted"].toMap()["subject"].toString() + ": " + tr("being sent");
    act([this, draft, signature] { return sendMail(*m_dispatch, QJsonObject::fromVariantMap(draft), QJsonObject::fromVariantMap(signature)); }, [this](const CommandResult &r) {
        m_notice = r.error.isEmpty() ? r.json["reason"].toString() : r.error;
        // Ctrl+Z after it says that a mail can't be unsent.
        if (r.code == 0 && !r.json["change"].toString().isEmpty())
            m_undo << r.json["change"].toString();
        // Once the lists are fresh, so the dialog shows the draft as it is now.
        if (r.json["changed"].toBool())
            QMetaObject::invokeMethod(this, [this, id = r.json["draft"].toString()] { emit draftChanged(id); }, Qt::QueuedConnection);
    });
    emit changed();
}

void Backend::settleDraft(const QVariantMap &draft, bool sent) {
    if (!isOwner(m_openedBy)) {
        m_notice = onlyTheOwner(m_openedBy);
        emit changed();
        return;
    }
    act([this, draft, sent] { return settleMail(*m_dispatch, QJsonObject::fromVariantMap(draft), sent); }, {});
}

void Backend::addPerson(const QString &name) {
    if (name.trimmed().isEmpty())
        return;
    // new answers with an echo, not the id; their page opens once the
    // fresh list has them.
    m_openName = name.trimmed();
    run("new", {{"name", name.trimmed()}, {"yes", true}, {"source", "typed"}}, [this](const CommandResult &r) { mine(r); });
}
