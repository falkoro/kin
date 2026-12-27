#include "outbound.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QStringDecoder>
#include <algorithm>
#include <fcntl.h>
#include <unistd.h>

#include "signature.h"
#include "writer.h"

namespace {

bool isSelector(uint c) { return (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0x180B && c <= 0x180F); }   // picks how the one before it looks

// Unseen, but part of writing Persian, Arabic, Hebrew or an emoji: joiners and direction marks.
bool isJoiner(uint c) { return (c >= 0x200C && c <= 0x200F) || c == 0x061C || c == 0x034F; }

// Never seen, and with no use in a mail: control and format characters (Arabic
// number signs are format characters you do see), fillers and tags.
bool isHidden(uint c) {
    const QChar::Category category = QChar::category(c);
    return category == QChar::Other_Control || category == QChar::Separator_Line || category == QChar::Separator_Paragraph
           || (category == QChar::Other_Format && !(c >= 0x0600 && c <= 0x0605) && c != 0x06DD) || c == 0x115F || c == 0x1160
           || c == 0x17B4 || c == 0x17B5 || c == 0x2065 || c == 0x3164 || c == 0xFFA0 || (c >= 0xFFF0 && c <= 0xFFF8)
           || (c >= 0xE0000 && c <= 0xE0FFF);
}

bool has(const QStringList &addresses, const QString &address) {
    return addresses.contains(address, Qt::CaseInsensitive);
}

QString withBody(const PersonText &file, const QString &text) {
    const FrontMatter fm = file.frontMatter();
    return file.lines().mid(0, fm.close + 1).join('\n') + "\n\n" + text + '\n';
}

} // namespace

bool hiddenCharacters(const QString &text, bool lines) {
    if (!text.isValidUtf16())
        return true;
    // Scotland's flag is a black one with its region (gbsct) in tags behind it.
    static const QRegularExpression flag("\\x{1F3F4}[\\x{E0030}-\\x{E0039}\\x{E0061}-\\x{E007A}]{3,6}\\x{E007F}");
    int unseen = 0;   // joiners and selectors in a row; no writing needs three, and a row can spell a message
    bool selected = false;
    for (const uint c : QString(text).replace(flag, "x").toUcs4()) {
        const bool selector = isSelector(c);
        unseen = selector || isJoiner(c) ? unseen + 1 : 0;
        if (unseen > 2 || (selector && selected))
            return true;
        selected = selector;
        if (!unseen && isHidden(c) && !(lines && (c == '\n' || c == '\t')))
            return true;
    }
    return false;
}

QString draftVersion(const QString &to, const QString &subject, const QString &text) {
    const QByteArray all = QStringList{to, subject, text}.join(QChar(0)).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(all, QCryptographicHash::Sha256).toHex().left(32));
}

QString Draft::version() const { return draftVersion(to, subject, text); }

QString Draft::stateAt(const QDateTime &now) const {
    if (state.isEmpty())
        return "draft";
    return state == "sending" && started.isValid() && started.secsTo(now) < sendingUnsureAfterSeconds ? "sending" : "unsure";
}

Draft draftFrom(const QString &path, const PersonText &file) {
    const FrontMatter fm = file.frontMatter();
    Draft d;
    d.path = path;
    d.id = fm.scalar("id").trimmed();
    d.person = fm.scalar("person").trimmed();
    d.to = fm.scalar("to");
    d.subject = fm.scalar("subject");
    d.by = fm.scalar("by");
    d.changedBy = fm.scalar("changed_by");
    d.written = QDateTime::fromString(fm.scalar("written"), Qt::ISODate);
    d.state = fm.scalar("state").trimmed();
    d.started = QDateTime::fromString(fm.scalar("started"), Qt::ISODate);
    d.messageId = fm.scalar("message_id").trimmed();
    d.text = plainBody(file.lines().mid(fm.close + 1).join('\n'));
    return d;
}

QVector<Draft> readDrafts(const QString &folder, QVector<Problem> *problems) {
    QVector<Draft> out;
    QSet<QString> ids;
    const QDir dir(folder + "/drafts");
    for (const QString &name : dir.entryList({"*.md"}, QDir::Files, QDir::Name)) {
        const QString path = "drafts/" + name;
        const auto problem = [&](const QString &message) {
            if (problems)
                *problems << Problem{path, 0, message};
        };
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) {
            problem("can't be read: " + file.errorString());
            continue;
        }
        QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString text = decoder(file.readAll());
        if (decoder.hasError()) {
            problem("not valid UTF-8");
            continue;
        }
        const Draft d = draftFrom(path, PersonText(text));
        if (d.id.isEmpty() || d.person.isEmpty()) {
            problem("not a draft Kin can read: it needs an id and a person");
        } else if (ids.contains(d.id)) {
            problem("the same id as another draft (" + d.id + "); not loaded");
        } else {
            ids << d.id;
            out << d;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Draft &a, const Draft &b) { return a.written < b.written; });
    return out;
}

QString plainBody(const QString &text) {
    QString t = text;
    t.replace("\r\n", "\n").replace('\r', '\n');
    static const QRegularExpression before("\\A(?:[ \\t]*\\n)+"), after("\\s+\\z");
    return t.remove(before).remove(after);
}

bool isMailAddress(const QString &address) {
    // Stricter than RFC 5321, on purpose. It goes to the mail program as an
    // argument and into a header, so nothing that starts an option, a pipe, a
    // path, a comment or a second address gets through.
    static const QRegularExpression shape(QRegularExpression::anchoredPattern(
        "(?!-)[A-Za-z0-9!#$%&'*+=?^_{}~-]+(?:\\.[A-Za-z0-9!#$%&'*+=?^_{}~-]+)*"
        "@(?:[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?\\.)+[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"));
    return address.size() <= 254 && address.indexOf('@') <= 64 && shape.match(address).hasMatch();
}

QString contentProblem(const QString &to, const QString &subject, const QString &text) {
    if (to.isEmpty())
        return "it has no address";
    if (!isMailAddress(to))
        return "\"" + cleanText(to, 80) + "\" isn't one plain e-mail address";
    if (subject.trimmed().isEmpty())
        return "it has no subject";
    if (hiddenCharacters(subject))
        return "the subject has a line break or another hidden character";
    if (subject.size() > 200)
        return "the subject is longer than 200 characters";
    if (text.isEmpty())
        return "it has no text";
    if (hiddenCharacters(text, true))
        return "the text has a hidden character";
    if (text.size() > 50000)
        return "the text is longer than 50,000 characters";
    return {};
}

QString recipientProblem(const Vault &vault, const QString &person, const QString &to) {
    const Record *r = vault.byId(person);
    if (!r)
        return "the person it goes to is no longer in Kin";
    if (r->isOrg)
        return r->name + " is an org; a mail goes to one person";
    if (r->outreach == "not interested")
        return r->name + " is marked not interested";
    if (!r->outreach.isEmpty() && !outreachStatuses().contains(r->outreach))
        return r->name + "'s outreach status \"" + r->outreach + "\" can't be read";
    if (!has(r->emails, to))
        return r->name + " doesn't have the address " + to + " in Kin";
    // Two files can hold one person; a no on either counts.
    for (const Record &other : vault.records()) {
        if (other.outreach == "not interested" && has(other.emails, to))
            return to + " is also " + other.name + "'s address, and they are marked not interested";
    }
    return {};
}

bool isOwner(const QString &client) { return client == "cli" || client == "window"; }

QString agentName(const QString &name, const QString &otherwise) {
    QString seen;
    for (const uint c : name.simplified().toUcs4()) {
        if (!isHidden(c) && !isJoiner(c) && !isSelector(c))
            seen += QChar::fromUcs4(c);
    }
    seen = seen.simplified().left(60).trimmed();
    // The part before " on <machine>", letters and digits only.
    static const QRegularExpression rest("[^\\p{L}\\p{N}]+");
    QString who = (seen + " on ").normalized(QString::NormalizationForm_KC).toCaseFolded().section(" on ", 0, 0);
    who.remove(rest);
    return who.isEmpty() || who == "cli" || who.startsWith("window") ? otherwise : seen;
}

QString onlyTheOwner(const QString &client) {
    return "only you can send a mail, not " + client + "; open Kin yourself, or run kin send in a terminal of your own";
}

// --- The writes ---------------------------------------------------------------

namespace {

Edit on(Edit e, const Draft &d) {
    e.file = d.path;
    e.subject = d.person;
    e.kind = "draft";
    return e;
}

QString sentence(QString s) {
    if (!s.isEmpty())
        s[0] = s[0].toUpper();
    return s.endsWith('.') ? s : s + '.';
}

QString isoTime(const QDateTime &at) { return at.toOffsetFromUtc(at.offsetFromUtc()).toString(Qt::ISODate); }

// The draft and its file, read again under the write lock.
PersonText *openDraft(const QString &folder, Writer::Files &files, const QString &id, Draft *draft, Change &c, QString *reason) {
    for (const Draft &d : readDrafts(folder)) {
        if (d.id != id)
            continue;
        PersonText *p = files.open(d.path, reason);
        if (p)
            *draft = draftFrom(d.path, *p);
        return p;
    }
    c.status = "error";
    *reason = "there is no draft \"" + id + "\" in the outbox";
    return nullptr;
}

QString busy(const Draft &d) {
    const QString state = d.stateAt(QDateTime::currentDateTime());
    return state == "sending" ? "that mail is being sent"
           : state == "unsure" ? "Kin isn't sure whether that mail was sent; look in your Sent folder and say so first (kin send " + d.id + ")"
                               : QString();
}

// A send that started must still be known after a power cut.
void syncFolder(const QString &path) {
    if (const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY); fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}

} // namespace

bool Writer::mailSent(const QString &draft) const {
    const QVector<Change> all = m_journal.all();
    return std::any_of(all.begin(), all.end(), [&](const Change &c) {
        return c.op == "mail_sent" && c.status == "applied" && c.call["draft"].toString() == draft;
    });
}

Result Writer::setOutreach(const QString &who, const QString &text, const Actor &actor) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name;
    const QJsonObject call{{"who", id}, {"status", text}};
    const bool none = text.trimmed().compare("none", Qt::CaseInsensitive) == 0;
    const QString status = none ? QString() : outreachStatus(text);
    if (r->isOrg)
        return refuse("set_outreach", call, "Outreach not saved: " + name + " is an org; outreach is per person.", {}, actor);
    if (!none && status.isEmpty())
        return refuse("set_outreach", call, "Outreach not saved: \"" + cleanText(text, 60) + "\" isn't a status; use "
                                                + outreachStatuses().join(", ") + " or none.", {}, actor);
    if (r->outreach == status)
        return {"applied", {}, none ? name + " isn't in outreach" : name + " is already " + status, {}, {}, {}, {}};
    return commit(start("set_outreach", actor, {}, call), [&](Change &c, Files &files, QString *reason) {
        const Record *now = m_vault.byId(id);
        if (!now) {
            *reason = name + " is no longer in Kin";
            return false;
        }
        if (!isOwner(actor.client) && maybeNo(now->outreach) && status != "not interested") {
            *reason = "Outreach not saved: " + name + " is marked \"" + now->outreach + "\", and only you can change that, not " + actor.client
                      + "; press g on their page in Kin, or run kin set-outreach in a terminal of your own.";
            return false;
        }
        PersonText *p = files.open(now->path, reason);
        if (!p)
            return false;
        Edit e = p->setKey("outreach", status);
        e.file = now->path, e.subject = id, e.kind = "outreach";
        c.edits << e;
        c.echo = none ? name + " is out of outreach" : name + ": " + status;
        if (!now->outreach.isEmpty())
            c.echo += " (was " + now->outreach + ")";
        return true;
    });
}

Result Writer::writeDraft(const QString &who, const QString &address, const QString &subject, const QString &text,
                          const Source &source, const Actor &actor) {
    const Record *r;
    if (Result e = found(who, &r); !r)
        return e;
    const QString id = r->id, name = r->name, body = plainBody(text), title = subject.trimmed();
    QString to = address.trimmed();
    if (to.isEmpty() && r->emails.size() == 1)
        to = r->emails[0];
    const QJsonObject call{{"who", id}, {"to", to}, {"subject", title}};
    if (to.isEmpty())
        return refuse("draft", call, "Draft not saved: " + (r->emails.isEmpty() ? name + " has no e-mail address in Kin."
                                                                               : "say which address; " + name + " has " + r->emails.join(", ") + "."), source, actor);
    QString made;
    Result result = commit(start("draft", actor, source, call), [&](Change &c, Files &files, QString *reason) {
        QString problem = contentProblem(to, title, body);
        if (problem.isEmpty())
            problem = recipientProblem(m_vault, id, to);
        if (!problem.isEmpty()) {
            *reason = "Draft not saved: " + sentence(problem);
            return false;
        }
        // An id is never used twice, so a mail that went stays known by its own.
        QSet<QString> taken;
        for (const Draft &d : readDrafts(m_folder))
            taken << d.id;
        for (const Change &old : m_journal.all())
            taken << old.call["draft"].toString();
        Draft d;
        d.id = newId("d-", taken);
        d.path = "drafts/" + d.id + ".md";
        d.person = id;
        const PersonText file("---\nid: " + d.id + "\nperson: " + id + "\nto: " + yamlValue(to) + "\nsubject: " + yamlValue(title)
                              + "\nby: " + yamlValue(actor.name()) + "\nwritten: " + isoTime(c.at) + "\n---\n\n" + body + '\n');
        // What was asked for is what must be read back, whatever is in it.
        const Draft back = draftFrom(d.path, file);
        if (back.to != to || back.subject != title || back.text != body) {
            *reason = "Draft not saved: Kin can't write that subject or text to a file and read it back.";
            return false;
        }
        files.create(d.path, file.text());
        made = d.id;
        c.call["draft"] = d.id;
        c.edits << on(Edit{{}, {}, "file", {}, {}, file.text()}, d);
        c.echo = "Draft to " + name + ": " + title;
        return true;
    });
    if (result.status == "applied")
        result.extra["draft"] = made;
    return result;
}

Result Writer::changeDraft(const QString &id, const QJsonObject &changes, const Source &source, const Actor &actor) {
    return commit(start("change_draft", actor, source, {{"draft", id}}), [&](Change &c, Files &files, QString *reason) {
        Draft d;
        PersonText *p = openDraft(m_folder, files, id, &d, c, reason);
        if (!p)
            return false;
        c.call["who"] = d.person;
        const QString before = p->text();
        const QString to = changes.contains("to") ? changes["to"].toString().trimmed() : d.to;
        const QString subject = changes.contains("subject") ? changes["subject"].toString().trimmed() : d.subject;
        const QString text = changes.contains("text") ? plainBody(changes["text"].toString()) : d.text;
        QString problem = busy(d);
        if (problem.isEmpty())
            problem = contentProblem(to, subject, text);
        if (problem.isEmpty())
            problem = recipientProblem(m_vault, d.person, to);
        if (problem.isEmpty() && to == d.to && subject == d.subject && text == d.text)
            problem = "nothing in it is different";
        if (!problem.isEmpty()) {
            *reason = "Draft not changed: " + sentence(problem);
            return false;
        }
        if (to != d.to)
            p->setKey("to", to);
        if (subject != d.subject)
            p->setKey("subject", subject);
        if (actor.name() != d.by || !d.changedBy.isEmpty())
            p->setKey("changed_by", actor.name());
        if (text != d.text)
            *p = PersonText(withBody(*p, text));
        const Draft back = draftFrom(d.path, *p);
        if (back.to != to || back.subject != subject || back.text != text) {
            *reason = "Draft not changed: Kin can't write that subject or text to a file and read it back.";
            return false;
        }
        c.edits << on(Edit{{}, {}, "file", {}, before, p->text()}, d);
        c.echo = "Changed the draft to " + m_vault.byId(d.person)->name + ": " + subject;
        return true;
    });
}

Result Writer::dropDraft(const QString &id, const Actor &actor) {
    return commit(start("drop_draft", actor, {}, {{"draft", id}}), [&](Change &c, Files &files, QString *reason) {
        Draft d;
        PersonText *p = openDraft(m_folder, files, id, &d, c, reason);
        if (!p)
            return false;
        c.call["who"] = d.person;
        if (const QString problem = busy(d); !problem.isEmpty()) {
            *reason = "Draft not dropped: " + sentence(problem);
            return false;
        }
        const Record *r = m_vault.byId(d.person);
        c.edits << on(Edit{{}, {}, "file", {}, p->text(), {}}, d);
        files.remove(d.path);
        c.echo = "Dropped the draft to " + (r ? r->name : d.to) + ": " + d.subject;
        return true;
    });
}

// Before the mail program runs, the draft is marked as being sent, under the
// lock every write takes. Whoever comes second finds the mark, and a crash
// leaves it there, so no mail is handed over twice.
Result Writer::startMail(const QString &id, const QString &version, const QString &signature, const QString &messageId, const Actor &actor) {
    bool changed = false;
    Result result = commit(start("mail_started", actor, {}, {{"draft", id}, {"message_id", messageId}}), [&](Change &c, Files &files, QString *reason) {
        Draft d;
        PersonText *p = openDraft(m_folder, files, id, &d, c, reason);
        if (!p)
            return false;
        c.call["who"] = d.person;
        static const QRegularExpression idShape(QRegularExpression::anchoredPattern("<[A-Za-z0-9.-]{8,100}@[A-Za-z0-9.-]{1,253}>"));
        QString problem;
        if (!isOwner(actor.client))
            problem = onlyTheOwner(actor.client);
        else if (mailSent(id))
            problem = "that mail was already sent";
        else if (problem = busy(d); problem.isEmpty())
            problem = contentProblem(d.to, d.subject, d.text);
        if (problem.isEmpty())
            problem = recipientProblem(m_vault, d.person, d.to);
        if (problem.isEmpty() && !idShape.match(messageId).hasMatch())
            problem = "it has no Message-ID";
        if (problem.isEmpty() && d.version() != version) {
            changed = true;
            problem = "the draft changed since you looked at it";
        }
        QString unusable;
        const QString signedNow = Signature::read(m_folder, &unusable).version();
        if (problem.isEmpty())
            problem = unusable;
        if (problem.isEmpty() && signedNow != signature) {
            changed = true;
            problem = "your signature changed since you looked at it";
        }
        if (!problem.isEmpty()) {
            *reason = "Not sent: " + sentence(problem);
            return false;
        }
        for (const auto &[key, value] : {std::pair{"state", QString("sending")}, {"started", isoTime(c.at)}, {"message_id", messageId}})
            c.edits << on(p->setKey(key, value), d);
        c.echo = "Sending to " + m_vault.byId(d.person)->name + ": " + d.subject;
        return true;
    });
    if (result.status == "applied")
        syncFolder(m_folder + "/drafts");
    if (changed)
        result.extra["changed"] = true;
    return result;
}

Result Writer::endMail(const QString &id, const QString &messageId, const QString &outcome, const QString &why, bool settle,
                       const Actor &actor, QDate today) {
    std::optional<Change> known;   // this very outcome, already in the journal
    if (outcome != "sent" && outcome != "not_sent" && outcome != "unsure")
        return {"error", {}, {}, "the outcome is sent, not_sent or unsure", {}, {}, {}};
    const QString because = why.isEmpty() ? QString() : " (" + cleanText(why, 300) + ")";
    const Result result = commit(start("mail_" + outcome, actor, {}, {{"draft", id}, {"message_id", messageId}}), [&](Change &c, Files &files, QString *reason) {
        Draft d;
        PersonText *p = openDraft(m_folder, files, id, &d, c, reason);
        // Asked again because the answer got lost: it is recorded, so say so.
        if (isOwner(actor.client) && (!p || d.messageId != messageId || d.state == "unsure")) {
            for (const Change &old : m_journal.all()) {
                if (old.op == c.op && old.status == "applied" && old.call["draft"].toString() == id && old.call["message_id"].toString() == messageId)
                    known = old;
            }
            if (known) {
                c.status = "error";   // so that nothing is written
                return false;
            }
        }
        if (!p)
            return false;
        c.call["who"] = d.person;
        const QString state = d.stateAt(QDateTime::currentDateTime());
        const Record *r = m_vault.byId(d.person);
        QString problem;
        if (!isOwner(actor.client))
            problem = "only you can say whether a mail was sent; " + actor.client + " can't";
        else if (state == "draft" || messageId != d.messageId)
            problem = "Kin isn't waiting to hear about that mail";
        else if (settle && state != "unsure")
            problem = "that mail is still being sent";
        else if (outcome == "sent" && !r)
            problem = "the person it went to is no longer in Kin";
        if (!problem.isEmpty()) {
            *reason = "Not recorded: " + sentence(problem);
            return false;
        }
        const QString name = r ? r->name : d.to;
        if (outcome == "not_sent") {
            for (const char *key : {"state", "started", "message_id"})
                c.edits << on(p->setKey(key, {}), d);
            c.echo = "Not sent to " + name + ": " + d.subject + because;
            return true;
        }
        if (outcome == "unsure") {
            c.edits << on(p->setKey("state", "unsure"), d);
            c.echo = "Not sure whether it was sent to " + name + ": " + d.subject + because;
            return true;
        }
        PersonText *person = files.open(r->path, reason);
        if (!person)
            return false;
        const auto theirs = [&](Edit e) {
            e.file = r->path, e.subject = r->id;
            return e;
        };
        c.source = Source{"email", {}, d.messageId, d.subject, {}};
        c.echo = "Sent to " + name + ": " + d.subject;
        c.edits << theirs(person->addEntry(today, "mail out", d.subject, viaText(c.source, c.at)));
        if (r->outreach == "to contact") {
            Edit e = theirs(person->setKey("outreach", "contacted"));
            e.kind = "outreach";
            c.edits << e;
            c.echo += ", outreach: contacted";
        }
        c.edits << on(Edit{{}, {}, "file", {}, p->text(), {}}, d);
        files.remove(d.path);
        return true;
    });
    return known ? Result{"applied", known->id, known->echo, {}, {}, {}, {}} : result;
}
