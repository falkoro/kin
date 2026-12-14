#pragma once

#include <QDate>
#include <QString>
#include <optional>

// Today's date: KIN_TODAY (YYYY-MM-DD) when set, which the tests use, else the
// local date, which follows TZ, so a server's "today" is its configured zone's.
QDate today();

// A date said about the future: today, tomorrow, a weekday (the next one after
// today), next week (next Monday), in N days|weeks|months, "10 jan", "jan 10",
// "10 january 2027", YYYY-MM-DD. A day and month without a year is the next
// occurrence, never the past. Anything else is nullopt.
std::optional<QDate> parseWhen(const QString &text, QDate today);

// A date said about the past: yesterday, today, a weekday (the latest before
// today), N days ago, "10 dec", YYYY-MM-DD.
std::optional<QDate> parsePast(const QString &text, QDate today);

// When someone with this rhythm is due again after contact on `last`: 3w, 10d,
// 1m (calendar months), 1y, weekly, fortnightly, monthly, quarterly, yearly,
// "every 3 weeks". Invalid when the rhythm can't be read.
QDate rhythmDue(const QString &rhythm, QDate last);
bool rhythmValid(const QString &rhythm);
QString rhythmWords(const QString &rhythm);   // "every 3 weeks", "monthly"

// "Sun 10 Jan 2027", in English whatever the locale: what results echo.
QString inWords(QDate date);
