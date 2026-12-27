#pragma once

#include <QJsonObject>
#include <QLockFile>
#include <functional>
#include <memory>

#include "journal.h"
#include "vault.h"
#include "vcard.h"

struct SignatureError;
struct StoredSignature;

struct Actor {
    QString client = "cli", device;   // "claude-code", "laptop"; device "" in local mode
    bool interactive = true;          // false on the window path: nobody there can be asked
    QString sentence;                 // the window path's sentence id, if any
    QString name() const { return device.isEmpty() ? client : client + " on " + device; }
};

// What a write answers. status: applied, pending, refused, failed, conflict,
// already_recorded, or error (a plain error: nothing was journaled).
struct Result {
    QString status, change, echo, reason, pending;
    QJsonArray candidates;
    QJsonObject extra;   // keep and gone after a merge, backups_until after a forget
    QJsonObject toJson() const;
    bool ok() const { return status == "applied" || status == "already_recorded"; }
};

// One write at a time in a folder. Two programs may have another cache folder,
// or another path to the same folder, and then they don't share a lock file; so
// the folder itself is locked as well, which is the same one for every program
// on this computer. The file stays for a Kin that knows only that.
class FolderLock {
public:
    FolderLock(const QString &folder, const QString &lockDirectory);
    ~FolderLock();
    bool take(int ms);   // false when another write held the folder all that time
    static QString path(const QString &folder, const QString &lockDirectory);   // the lock file

private:
    QString m_folder;
    QLockFile m_file;
    int m_open = -1;   // the folder, while it is locked
};

// Every write goes through here, under one lock, so the window, the CLI, MCP
// and the server never write over each other.
class Writer {
public:
    Writer(const QString &folder, const QString &host, const QString &lockDirectory);

    // The lock, for as long as this lives; one inside another is the same one.
    // A write holds it from before it reads anything (runCommand does that):
    // without it, a file that is just being replaced can be missing from the
    // folder, and a note about someone would go to a second person of that name.
    class Turn {
    public:
        explicit Turn(Writer &writer);
        ~Turn();
        Q_DISABLE_COPY(Turn)
        explicit operator bool() const { return bool(m_writer.m_lock); }

    private:
        Writer &m_writer;
    };
    static Result noTurn();   // what a write answers when it got no turn

    Vault &vault() { return m_vault; }
    Journal &journal() { return m_journal; }
    QString folder() const { return m_folder; }

    Result createPerson(const QJsonObject &fields, bool confirmNew, const Source &, const Actor &, const QString &resolves = {});
    Result addFollowup(const QString &who, QDate due, const QString &text, const Source &, bool allowPast, const Actor &, QDate today);
    Result completeFollowup(const QString &who, const QString &line, const Actor &);
    Result setFact(const QString &who, const QString &key, const QString &value, const Source &, const Actor &, QDate today);
    Result snooze(const QString &who, const QString &line, const Actor &, QDate today);   // due ≤ today → tomorrow, else today + 7
    Result notNow(const QString &who, const Actor &, QDate today);                        // rhythm_paused_until: today + 1 month
    Result dropRhythm(const QString &who, const Actor &);
    Result clearDeck(bool drop, const Actor &, QDate today);   // late only: due → next Monday, or dropped
    Result markSeen(const Actor &);
    Result refuse(const QString &op, const QJsonObject &call, const QString &reason, const Source &, const Actor &);

    Result record(const QJsonObject &payload, const Actor &, QDate today);
    Result resolvePending(const QString &pending, const QString &choice, const Actor &, QDate today);   // choice: id, "new" or "drop"

    // An import writes nothing: each card waits as a choice (someone it
    // matched, or a new person) under one source, "contacts.vcf, 212 people".
    Result stageImport(const QVector<Card> &cards, const QString &file, const Actor &);
    Result addAllNew(const Actor &);   // every waiting card that matched no one becomes a new person

    // The operator's import from another system, as items (see importRecords
    // in writer.cpp): written at once as one change, so one undo takes it back.
    // Each item keeps its ref, so running it again adds only what is new.
    Result importRecords(const QVector<QJsonObject> &items, const QString &title, const QString &file, const Actor &, QDate today);

    // Outreach and the outbox (outbound.cpp). A draft waits in drafts/ until the
    // owner sends it from their own computer; the writer only keeps the books:
    // startMail before the mail program runs, endMail when it is known, or
    // settled by the owner, what came of it: sent, not_sent or unsure.
    Result setOutreach(const QString &who, const QString &status, const Actor &);   // "none" takes them off the list
    Result writeDraft(const QString &who, const QString &to, const QString &subject, const QString &text, const Source &, const Actor &);
    Result changeDraft(const QString &draft, const QJsonObject &changes, const Source &, const Actor &);   // to, subject, text
    Result dropDraft(const QString &draft, const Actor &);
    Result startMail(const QString &draft, const QString &version, const QString &signature, const QString &messageId, const Actor &);   // signature: its version
    Result endMail(const QString &draft, const QString &messageId, const QString &outcome, const QString &why, bool settle,
                   const Actor &, QDate today);

    // The signature under every mail (signature.cpp). Agents may change it, so
    // like every write it names its author and can be undone.
    Result setSignature(const QJsonObject &layout, const Source &, const Actor &);
    Result addSignatureImage(const QString &id, const QByteArray &bytes, const Source &, const Actor &);   // replaces one with that id
    Result removeSignatureImage(const QString &id, const Source &, const Actor &);
    Result resetSignature(const Source &, const Actor &);

    // edit -1 = the whole change; change "" = the latest applied change that isn't undone.
    Result undo(const QString &change, int edit, const Actor &, bool restoreAnyway = false);

    Result merge(const QString &keep, const QString &gone, const Actor &);
    Result forget(const QString &who, const Actor &, bool backups, QDate today);

    // The files a change touches, loaded and patched in memory and saved together.
    struct Files {
        QString folder;
        QMap<QString, PersonText> texts;    // by path relative to the folder; a QMap so pointers survive inserts
        QHash<QString, QString> original;   // what each held when loaded
        QSet<QString> created, removed, refused;   // refused: any path Kin doesn't write
        static bool allowed(const QString &path);
        PersonText *open(const QString &path, QString *error);   // nullptr when it can't be read
        PersonText &create(const QString &path, const QString &text);
        void remove(const QString &path);
        bool exists(const QString &path) const;
    };
    using Build = std::function<bool(Change &, Files &, QString *reason)>;
    Result commit(Change change, const Build &build, bool refuseOnFalse = true);
    Change start(const QString &op, const Actor &, const Source & = {}, const QJsonObject &call = {}) const;
    QString newPersonText(const QJsonObject &fields, const QString &id, QString orgId) const;   // front matter and the four headings

private:
    Result changeSignature(const QString &op, const QJsonObject &call, const Source &, const Actor &,
                           const std::function<QString(StoredSignature &, QVector<SignatureError> &)> &change);   // answers the echo
    Result recordImpl(QJsonObject payload, Actor actor, QDate today, const QString &resolves);
    bool mailSent(const QString &draft) const;   // the journal says this draft went out
    Result found(const QString &who, const Record **record);   // a plain error unless `who` is one record

    QString m_folder, m_lockDirectory;
    std::unique_ptr<FolderLock> m_lock;   // while a write has its turn
    int m_turns = 0;
    Vault m_vault;
    Journal m_journal;
};

QJsonArray candidatesJson(const QVector<Candidate> &candidates, const Vault &vault);
