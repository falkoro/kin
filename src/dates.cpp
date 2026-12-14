#include "dates.h"

#include <QLocale>
#include <QRegularExpression>

namespace {

int weekday(const QString &word) {
    static const QStringList names = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    static const QStringList longer = {"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
    for (int i = 0; i < 7; ++i) {
        if (word == names[i] || word == longer[i] || (word.size() >= 3 && longer[i].startsWith(word)))
            return i + 1;
    }
    return 0;
}

int month(const QString &word) {
    static const QStringList names = {"january", "february", "march", "april", "may", "june", "july",
                                      "august", "september", "october", "november", "december"};
    if (word.size() < 3)
        return 0;
    for (int i = 0; i < 12; ++i) {
        if (names[i].startsWith(word) || (word == "sept" && i == 8))
            return i + 1;
    }
    return 0;
}

QString normal(const QString &text) {
    QString t = text.trimmed().toLower();
    t.replace(',', ' ');
    t.replace(QRegularExpression("\\s+"), " ");
    return t;
}

// "10 jan", "jan 10", "10 january 2027", "jan 10 2027": day, month, year (0 if absent).
bool dayMonth(const QString &t, int *day, int *mon, int *year) {
    static const QRegularExpression a("^(\\d{1,2})(?:st|nd|rd|th)? ([a-z]+)\\.?(?: (\\d{4}))?$");
    static const QRegularExpression b("^([a-z]+)\\.? (\\d{1,2})(?:st|nd|rd|th)?(?: (\\d{4}))?$");
    if (auto m = a.match(t); m.hasMatch() && month(m.captured(2))) {
        *day = m.captured(1).toInt(), *mon = month(m.captured(2)), *year = m.captured(3).toInt();
        return true;
    }
    if (auto m = b.match(t); m.hasMatch() && month(m.captured(1))) {
        *day = m.captured(2).toInt(), *mon = month(m.captured(1)), *year = m.captured(3).toInt();
        return true;
    }
    return false;
}

struct Period { int days = 0, months = 0; };

std::optional<Period> period(const QString &text) {
    static const QRegularExpression short_("^(\\d+)\\s*([dwmy])$");
    static const QRegularExpression words("^(?:every )?(\\d+|a|an|one|two|three|four|six) ?(day|week|month|year)s?$");
    const QString t = normal(text);
    if (t == "daily") return Period{1, 0};
    if (t == "weekly" || t == "every week") return Period{7, 0};
    if (t == "fortnightly" || t == "biweekly" || t == "every other week") return Period{14, 0};
    if (t == "monthly" || t == "every month") return Period{0, 1};
    if (t == "quarterly" || t == "every quarter") return Period{0, 3};
    if (t == "yearly" || t == "annually" || t == "every year") return Period{0, 12};
    int n = 0;
    QChar unit;
    if (auto m = short_.match(t); m.hasMatch()) {
        n = m.captured(1).toInt();
        unit = m.captured(2)[0];
    } else if (auto m = words.match(t); m.hasMatch()) {
        static const QHash<QString, int> numbers = {{"a", 1}, {"an", 1}, {"one", 1}, {"two", 2}, {"three", 3}, {"four", 4}, {"six", 6}};
        n = numbers.value(m.captured(1), m.captured(1).toInt());
        unit = m.captured(2)[0];
    } else {
        return std::nullopt;
    }
    if (n <= 0 || n > 1000)
        return std::nullopt;
    if (unit == 'd') return Period{n, 0};
    if (unit == 'w') return Period{7 * n, 0};
    if (unit == 'm') return Period{0, n};
    return Period{0, 12 * n};
}

} // namespace

QDate today() {
    if (const QDate fixed = QDate::fromString(qEnvironmentVariable("KIN_TODAY"), Qt::ISODate); fixed.isValid())
        return fixed;
    return QDate::currentDate();
}

std::optional<QDate> parseWhen(const QString &text, QDate today) {
    const QString t = normal(text);
    if (t == "today") return today;
    if (t == "tomorrow") return today.addDays(1);
    if (t == "next week") return today.addDays(8 - today.dayOfWeek());
    if (const QDate iso = QDate::fromString(t, Qt::ISODate); iso.isValid()) return iso;
    QString day = t;
    if (day.startsWith("next ") || day.startsWith("this ") || day.startsWith("on "))
        day = day.section(' ', 1);
    if (const int wd = weekday(day)) {
        int ahead = (wd - today.dayOfWeek() + 7) % 7;
        return today.addDays(ahead == 0 ? 7 : ahead);
    }
    static const QRegularExpression in("^in (\\d+|a|an|one|two|three|four) (day|week|month)s?$");
    if (auto m = in.match(t); m.hasMatch()) {
        static const QHash<QString, int> numbers = {{"a", 1}, {"an", 1}, {"one", 1}, {"two", 2}, {"three", 3}, {"four", 4}};
        const int n = numbers.value(m.captured(1), m.captured(1).toInt());
        const QString unit = m.captured(2);
        return unit == "day" ? today.addDays(n) : unit == "week" ? today.addDays(7 * n) : today.addMonths(n);
    }
    int d = 0, mo = 0, y = 0;
    if (dayMonth(t, &d, &mo, &y)) {
        if (y) {
            const QDate date(y, mo, d);
            return date.isValid() ? std::optional(date) : std::nullopt;
        }
        for (int year = today.year(); year <= today.year() + 8; ++year) {
            const QDate date(year, mo, d);
            if (date.isValid() && date >= today)
                return date;
        }
    }
    return std::nullopt;
}

std::optional<QDate> parsePast(const QString &text, QDate today) {
    const QString t = normal(text);
    if (t == "today") return today;
    if (t == "yesterday") return today.addDays(-1);
    if (const QDate iso = QDate::fromString(t, Qt::ISODate); iso.isValid()) return iso;
    QString day = t;
    if (day.startsWith("last ") || day.startsWith("on "))
        day = day.section(' ', 1);
    if (const int wd = weekday(day)) {
        int back = (today.dayOfWeek() - wd + 7) % 7;
        return today.addDays(-(back == 0 ? 7 : back));
    }
    static const QRegularExpression ago("^(\\d+) days? ago$");
    if (auto m = ago.match(t); m.hasMatch())
        return today.addDays(-m.captured(1).toInt());
    int d = 0, mo = 0, y = 0;
    if (dayMonth(t, &d, &mo, &y)) {
        for (int year = y ? y : today.year(); year >= (y ? y : today.year() - 8); --year) {
            const QDate date(year, mo, d);
            if (date.isValid() && date <= today)
                return date;
        }
    }
    return std::nullopt;
}

QDate rhythmDue(const QString &rhythm, QDate last) {
    const auto p = period(rhythm);
    if (!p || !last.isValid())
        return {};
    return last.addMonths(p->months).addDays(p->days);
}

bool rhythmValid(const QString &rhythm) {
    return period(rhythm).has_value();
}

QString rhythmWords(const QString &rhythm) {
    const auto p = period(rhythm);
    if (!p)
        return rhythm;
    const QString t = normal(rhythm);
    if (!t.at(0).isDigit())
        return t;
    if (p->months == 12) return "every year";
    if (p->months % 12 == 0 && p->months) return QString("every %1 years").arg(p->months / 12);
    if (p->months == 1) return "every month";
    if (p->months) return QString("every %1 months").arg(p->months);
    if (p->days == 7) return "every week";
    if (p->days % 7 == 0) return QString("every %1 weeks").arg(p->days / 7);
    if (p->days == 1) return "every day";
    return QString("every %1 days").arg(p->days);
}

QString inWords(QDate date) {
    return date.isValid() ? QLocale(QLocale::English).toString(date, "ddd d MMM yyyy") : QString();
}
