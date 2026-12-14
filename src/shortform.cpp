#include "shortform.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <functional>
#include <optional>

#include "dates.h"

namespace {

const QStringList types{"mail in", "mail out", "meeting", "message", "coffee", "call", "note"};

// The type at the start of `text`, as a whole word or two.
QString leadingType(const QString &text) {
    for (const QString &t : types) {
        if (text.startsWith(t, Qt::CaseInsensitive) && (text.size() == t.size() || !text[t.size()].isLetterOrNumber()))
            return t;
    }
    return {};
}

// The longest run of one to three words at the start of `text` that `parse`
// reads as a date, and what comes after it.
std::optional<std::pair<QDate, QString>> leadingDate(const QString &text, const std::function<std::optional<QDate>(const QString &)> &parse) {
    static const QRegularExpression space("\\s+");
    const QStringList words = text.trimmed().split(space, Qt::SkipEmptyParts);
    for (qsizetype n = std::min<qsizetype>(3, words.size()); n >= 1; --n) {
        QString candidate = words.mid(0, n).join(' ');
        while (!candidate.isEmpty() && QStringLiteral(",.:-").contains(candidate.back()))
            candidate.chop(1);   // "yesterday, venue is booked"
        if (const auto date = parse(candidate))
            return std::make_pair(*date, words.mid(n).join(' '));
    }
    return std::nullopt;
}

QString unquote(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && (s.startsWith('"') || s.startsWith(u'“')) && (s.endsWith('"') || s.endsWith(u'”')))
        s = s.mid(1, s.size() - 2).trimmed();
    return s;
}

ShortForm no(const QString &why = {}) { return {false, {}, why}; }

} // namespace

ShortForm parseShortForm(const QString &sentence, QDate today, const QString &aboutName) {
    const QStringList parts = sentence.split(';');
    QString head = parts.first().trimmed(), who;
    if (!aboutName.isEmpty() && !leadingType(head).isEmpty()) {
        who = aboutName;
    } else {
        const qsizetype colon = head.indexOf(':');
        if (colon <= 0)
            return no();
        who = head.left(colon).trimmed();
        head = head.mid(colon + 1).trimmed();
    }
    const QString type = leadingType(head);
    if (who.isEmpty() || type.isEmpty())
        return no();
    QString rest = head.mid(type.size()).trimmed();
    QDate date = today;
    if (const auto past = leadingDate(rest, [&](const QString &w) { return parsePast(w, today); })) {
        date = past->first;
        rest = past->second;
    }
    static const QRegularExpression separator("^[,.:-]\\s*");
    rest.remove(separator);

    QJsonArray followups, facts;
    for (qsizetype i = 1; i < parts.size(); ++i) {
        const QString clause = parts[i].trimmed();
        static const QRegularExpression followUp("^follow[ -]?up\\s+(.*)$", QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression fact("^fact\\s+([^:]+):(.+)$", QRegularExpression::CaseInsensitiveOption);
        if (const auto m = followUp.match(clause); m.hasMatch()) {
            const auto when = leadingDate(m.captured(1), [&](const QString &w) { return parseWhen(w, today); });
            if (!when)
                return no("\"" + m.captured(1).section(' ', 0, 0) + "\" isn't a date Kin knows");
            const QString text = unquote(when->second);
            if (text.isEmpty())
                return no("a follow-up needs something to do");
            followups << QJsonObject{{"due", when->first.toString(Qt::ISODate)}, {"text", text}};
        } else if (const auto f = fact.match(clause); f.hasMatch()) {
            facts << QJsonObject{{"key", f.captured(1).trimmed()}, {"value", unquote(f.captured(2))}};
        } else {
            return no();
        }
    }
    QJsonObject payload{{"who", who},
                        {"entry", QJsonObject{{"type", type.toLower()}, {"date", date.toString(Qt::ISODate)}, {"text", rest}}},
                        {"source", QJsonObject{{"kind", "typed"}, {"quote", sentence.trimmed()}}}};
    if (!followups.isEmpty())
        payload["followups"] = followups;
    if (!facts.isEmpty())
        payload["facts"] = facts;
    return {true, payload, {}};
}
