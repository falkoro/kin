#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>

#include "dispatch.h"
#include "signature.h"

// One e-mail to one address, as the owner saw it. `text` is the draft's plain
// text; Kin makes both versions that go out from it.
struct Mail {
    QString fromName, from, to, subject, text, messageId;
    QDateTime date;
    Signature signature;
};

// "Name <me@example.com>" or a bare address; false when it isn't one, or when
// the name has a line break or another hidden character.
bool parseFrom(const QString &from, QString *name, QString *address);
QString newMessageId(const QString &from, const QDateTime &at);   // <kin.20261214091203.…@example.com>

// The two versions of a mail, with the signature under the text. message()
// sends what these return and every preview shows it, so there is no second
// look-alike: only where a picture is loaded from differs (see ImageSource).
QString mailText(const QString &text, const Signature &signature);
QString mailHtml(const QString &text, const Signature &signature, const ImageSource &source);
// Its links as `links` in an answer has them: the signature's, and before them
// each address in the text with a letter that may only look like another.
QJsonArray mailLinks(const QString &text, const Signature &signature);

// The message as RFC 5322 has it, with LF line ends, which is what a
// sendmail-compatible program reads on stdin. Headers are ASCII (RFC 2047 where
// they weren't); both versions are quoted-printable UTF-8 in one
// multipart/alternative, and the signature's pictures travel with the HTML.
QByteArray message(const Mail &mail);

// Why this computer can't send, in words, or "" when [mail] is set.
QString mailOff(const ClientSettings &settings);

// Hands the draft, as it was shown to the owner, to the mail program on this
// computer: marks it as being sent, runs the program once, and records what
// came of it. Only the window and `kin send` call this, after the owner
// confirmed what `draft` (an item of `outbox`) and `signature` (what the
// command of that name answers, with its pictures) show. The answer has status
// sent, not_sent, unsure or refused, and a reason; changed is true when either
// was changed after it was shown.
CommandResult sendMail(Dispatch &dispatch, const QJsonObject &draft, const QJsonObject &signature);

// Writes the mail's HTML to a file only you can read, for a browser to open;
// its path, or "" with a reason. Each draft has one file, in the folder that
// goes when you log out.
QString writePreview(const QString &name, const QString &html, QString *problem);

// The owner looked in their Sent folder: it went, or it didn't.
CommandResult settleMail(Dispatch &dispatch, const QJsonObject &draft, bool sent);
