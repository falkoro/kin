#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>

#include "dispatch.h"

// One plain-text e-mail to one address, as the owner saw it.
struct Mail {
    QString fromName, from, to, subject, text, messageId;
    QDateTime date;
};

// "Name <me@example.com>" or a bare address; false when it isn't one, or when
// the name has a line break or another control character.
bool parseFrom(const QString &from, QString *name, QString *address);
QString newMessageId(const QString &from, const QDateTime &at);   // <kin.20261214091203.…@example.com>

// The message as RFC 5322 has it, with LF line ends, which is what a
// sendmail-compatible program reads on stdin. Headers are ASCII (RFC 2047 where
// they weren't), the body is quoted-printable UTF-8.
QByteArray message(const Mail &mail);

// Why this computer can't send, in words, or "" when [mail] is set.
QString mailOff(const ClientSettings &settings);

// Hands the draft, as it was shown to the owner, to the mail program on this
// computer: marks it as being sent, runs the program once, and records what
// came of it. Only the window and `kin send` call this, after the owner
// confirmed what `draft` (an item of `outbox`) shows. The answer has status
// sent, not_sent, unsure or refused, and a reason; changed is true when the
// draft was changed after it was shown.
CommandResult sendMail(Dispatch &dispatch, const QJsonObject &draft);

// The owner looked in their Sent folder: it went, or it didn't.
CommandResult settleMail(Dispatch &dispatch, const QJsonObject &draft, bool sent);
