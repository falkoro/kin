#pragma once

#include <QDateTime>
#include <QHash>
#include <QVector>
#include <optional>

#include "personfile.h"

struct Record {   // a person or an org
    QString path, id, name, kind, org, howWeMet, rhythm;   // path relative to the folder: "people/sanne-bakker.md"
    QString outreach;    // one of outreachStatuses(), "" for none; as written when it can't be read
    QString importRef;   // the id it had in the system it was imported from: "crm:person:42"
    QStringList aliases, emails, phones, distinctFrom;
    QDate pausedUntil;
    bool isOrg = false;
    QVector<Task> next;
    QVector<Fact> facts;
    QVector<Entry> timeline;
    QString notes;
    QStringList foldedNames;            // name then aliases, folded once at load for matching
    QVector<QStringList> nameWords;     // the words of each, folded
    qint64 modified = 0, size = 0;      // the file's time in nanoseconds, and its size, as last read
    quint64 inode = 0;                  // and its number: a file replaced within one tick of the clock can have both the same
};

struct Problem { QString file; int line = 0; QString message; };
struct Candidate { const Record *record = nullptr; QString why; };   // id, email, phone, name, alias, first name, similar
struct Resolution {
    enum Kind { Found, Unsure, None } kind = None;
    const Record *record = nullptr;
    QString why;
    QVector<Candidate> candidates;
};
struct Owed  { const Record *person = nullptr; Task task; int lateDays = 0; };   // 0 = due today
struct Quiet { const Record *person = nullptr; Entry last; std::optional<Entry> newerMail; int daysSince = 0, daysPast = 0; };
struct Hit   { const Record *record = nullptr; QString line; };

// The folder in memory. There is no index file: the folder is read at start,
// and each refresh() re-reads only the files whose time, size or inode changed,
// which costs about a stat per file, so callers refresh before every request.
class Vault {
public:
    explicit Vault(const QString &folder);
    QString folder() const { return m_folder; }
    void refresh();   // people/*.md and orgs/*.md; skips dotfiles and backups; reports conflict copies
    // Forgets what it read of a file, so the next refresh() reads it again even if
    // its time and size look unchanged (a same-size write in the same millisecond).
    void invalidate(const QString &path) { m_cache.remove(path); m_dirty = true; }
    const QVector<Record> &records() const { return m_records; }   // pointers stay valid until the next refresh()
    const Record *byId(const QString &id) const;
    const Record *byPath(const QString &path) const;
    const Record *orgOf(const Record &record) const;
    QVector<Problem> problems() const;

    Resolution resolve(const QString &who, const QString &aboutId = {}) const;
    QVector<Candidate> similar(const QString &name, const QStringList &emails = {}, const QStringList &phones = {}) const;   // by email, phone, then name
    QVector<Owed> owed(QDate today) const;   // open, due on or before today, oldest first
    QVector<Quiet> quiet(QDate today, int limit = 5) const;
    QVector<Hit> search(const QString &text, int limit = 20) const;

    // Lower case, accents off, ı→i ø→o æ→ae ß→ss ł→l đ→d, punctuation gone, words
    // sorted: "Ferreira Tomás" and "Tomás Ferreira" fold the same.
    static QString fold(const QString &text);
    static QStringList foldWords(const QString &text);   // the same, unsorted
    static QString slug(const QString &name);           // "sanne-bakker"
    static QString phoneDigits(const QString &phone);

private:
    struct Cached { Record record; QVector<Problem> problems; bool ok = false; quint32 pass = 0; };
    void rebuild();
    QVector<Candidate> matchNames(const QString &who, const QVector<const Record *> &pool, bool fuzzy) const;

    QString m_folder;
    QHash<QString, Cached> m_cache;   // by path
    quint32 m_pass = 0;   // which refresh() saw a file last
    QVector<Record> m_records;
    QHash<QString, int> m_byId;
    QVector<Problem> m_duplicates;
    bool m_dirty = false;
};
