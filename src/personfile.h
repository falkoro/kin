#pragma once

#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QStringList>
#include <QVector>

#include "frontmatter.h"

// Where a write came from. kind: said | email | calendar | github | import | typed.
struct Source { QString kind = "said", quote, ref, title, at; };
// The "[via:: …]" marker at the end of every line Kin writes: "said 2026-12-14 09:12".
struct Via { QString kind, detail; QString text() const; };

struct Task  { QString id; int line = -1; QChar state = ' '; QDate due; QString text; Via via; };   // state ' ', 'x', '-'
struct Fact  { QString id; int line = -1; QString key, value; QStringList earlier; QDate changed; Via via; };
struct Entry { QString id; int line = -1; QDate date; QString type, text; Via via; };

// One line a change touched. line: a block id, "fm:<key>" or "file". before ""
// means the line was added, after "" that it was removed.
struct Edit { QString file, subject, line, kind, before, after; };

enum class Section { None, Next, Facts, Timeline, Notes, Other };

// The timeline's types, and the two-way ones that reset the going-quiet clock.
const QStringList &entryTypes();
bool isTwoWay(const QString &type);

// Where someone stands in outreach, the `outreach` key: to contact, contacted,
// replied, not interested. In that order, which is also how they progress.
const QStringList &outreachStatuses();
QString outreachStatus(const QString &text);   // "Not-interested" → "not interested"; "" when it isn't one
bool maybeNo(const QString &outreach);         // not interested, or a status Kin can't read, which may be a no

// A person's (or an org's) file as lines. Every patch changes or adds exactly
// the lines it means to and returns them as an Edit; everything else, front
// matter included, stays byte for byte. Nothing is ever written at or below
// "## Notes".
class PersonText {
public:
    explicit PersonText(const QString &text = {});   // keeps the line ending (LF or CRLF) and the final newline
    QString text() const;
    const QStringList &lines() const { return m_lines; }

    FrontMatter frontMatter() const;
    QVector<Task> next() const;
    QVector<Fact> facts() const;
    QVector<Entry> timeline() const;
    QString notes() const;
    QSet<QString> ids() const;
    int lineOf(const QString &id) const;   // -1 when gone
    Section sectionAt(int line) const;

    Edit addTask(QDate due, const QString &text, const QString &via);
    Edit addEntry(QDate date, const QString &type, const QString &text, const QString &via, int limit = 500);
    Edit setFact(const QString &key, const QString &value, const QString &via, QDate today);   // before == after when unchanged
    Edit setState(int line, QChar state);   // a hand line gets its ^id first
    Edit setDue(int line, QDate due);
    Edit setKey(const QString &key, const QString &value);   // "" removes the key
    Edit setListKey(const QString &key, const QStringList &items);
    Edit ensureId(int line);                // gives a hand-written item line its ^id

    // For undo and merge.
    bool replaceLine(const QString &id, const QString &now);   // "" removes
    bool insertLine(Section section, const QString &line);     // by the placement rules
    bool restoreKey(const QString &key, const QString &lines); // "" removes the key
    QString keyText(const QString &key) const;                 // the key's lines, joined with "\n"
    void appendToNotes(const QStringList &lines);              // only a merge moves your own text here
    QStringList sectionLines(Section section) const;           // its non-blank lines
    QStringList addMissingHeadings();                          // the headings it added

private:
    QPair<int, int> range(Section section) const;   // heading line, end (exclusive); heading -1 when absent
    int ensureSection(Section section);              // returns the heading's line
    int insertAt(Section section, int at, const QString &line);
    QString freshId() const;

    QStringList m_lines;
    QString m_eol = "\n";
    bool m_finalNewline = true;
};

QString viaText(const Source &, const QDateTime &at);   // "said 2026-12-14 09:12", "email <id>", "typed 2026-12-14 08:58"
Via parseVia(const QString &text);
QString cleanText(const QString &text, int limit = 500); // one line; Kin's markers removed; trimmed; at most `limit` characters
QString newId(const QString &prefix, const QSet<QString> &taken);   // prefix + 4 of [a-z0-9], e.g. "k-7f3q"
QString sectionName(Section section);
