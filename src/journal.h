#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <optional>

#include "personfile.h"

// One call that changed, or tried to change, the folder.
struct Change {
    QString id;                    // "c-20261214-091203-a1b2"
    QDateTime at;
    QString host, actor, op;       // op: record, add_followup, complete_followup, set_fact, create_person, snooze,
                                   // not_now, drop_rhythm, clear_deck, resolve, undo, merge, forget, lint_fix, import, import_records, seen,
                                   // set_outreach, draft, change_draft, drop_draft, mail_started, mail_sent, mail_not_sent, mail_unsure,
                                   // set_signature, add_signature_image, remove_signature_image, reset_signature
    QString status;                // applied | pending | refused | failed
    Source source;
    QJsonObject call;
    QVector<Edit> edits;
    QString echo, reason, undoes, resolves, sentence;
    QVector<int> undoEdits;
    QJsonArray candidates;

    QJsonObject toJson() const;
    static Change fromJson(const QJsonObject &json);
    QString subject() const;       // the first edit's subject, else the call's
};

QJsonObject sourceJson(const Source &source);
Source sourceFrom(const QJsonObject &json);
QString hostName();                // KIN_HOST, else the machine name, as [a-z0-9-]

// The changes, as .kin/changes-<host>.jsonl in the folder: one file per
// machine that writes, so a synced folder never has two writers on one file.
// Reading keeps each file's offset and reads only what was appended since.
class Journal {
public:
    Journal(const QString &folder, const QString &host);
    QString host() const { return m_host; }
    bool append(const Change &change, QString *error = nullptr);
    QVector<Change> all() const;   // by time
    int badLines() const;
    QDateTime seenAt() const;
    QVector<Change> waiting() const;   // pending and not yet resolved
    bool undone(const QString &change, int edit = -1) const;
    std::optional<Change> find(const QString &id) const;
    std::optional<Change> sameSource(const Source &source, const QString &subject) const;
    // Replaces every text of the changes about `subject` with "[forgotten]",
    // rewriting each journal file atomically. The caller holds the write lock.
    bool scrub(const QString &subject, const QStringList &names, QString *error);   // names: what a call's who may have said

private:
    struct FileState { QDateTime born; qint64 offset = 0; QVector<Change> changes; int bad = 0; };
    void load() const;

    QString m_folder, m_host;
    mutable QHash<QString, FileState> m_files;   // by file name
    mutable QVector<Change> m_all;
    mutable QHash<QString, int> m_byId;
};
