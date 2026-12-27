#include "mail.h"

#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QThread>

#include "outbound.h"

namespace {

bool isAscii(const QString &s) {
    return std::all_of(s.begin(), s.end(), [](const QChar c) { return c.unicode() >= 0x20 && c.unicode() < 0x7f; });
}

// RFC 2047 encoded words of at most 64 characters, split between characters
// and folded, so a line with "Subject: " before it stays under 76.
QByteArray encodedWords(const QString &text) {
    QList<QByteArray> words;
    QByteArray chunk;
    for (const uint c : text.toUcs4()) {
        const QByteArray bytes = QString::fromUcs4(reinterpret_cast<const char32_t *>(&c), 1).toUtf8();
        if (chunk.size() + bytes.size() > 39) {
            words << chunk;
            chunk.clear();
        }
        chunk += bytes;
    }
    words << chunk;
    for (QByteArray &w : words)
        w = "=?UTF-8?B?" + w.toBase64() + "?=";
    return words.join("\n ");
}

QByteArray headerText(const QString &text) {
    // "=?" in plain text would be read as an encoded word.
    return isAscii(text) && !text.contains("=?") ? text.toLatin1() : encodedWords(text);
}

QByteArray nameAndAddress(const QString &name, const QString &address) {
    if (name.isEmpty())
        return address.toLatin1();
    if (!isAscii(name) || name.contains("=?"))
        return encodedWords(name) + "\n <" + address.toLatin1() + '>';
    QString quoted = name;
    quoted.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + quoted.toLatin1() + "\" <" + address.toLatin1() + '>';
}

// Quoted-printable, RFC 2045: lines of at most 76, nothing a mail program on
// the way could change ("From " at the start, a lone dot, spaces at the end).
QByteArray quotedPrintable(const QByteArray &text) {
    static const char hex[] = "0123456789ABCDEF";
    QByteArray out;
    for (const QByteArray &line : text.split('\n')) {
        QByteArray row;
        for (qsizetype i = 0; i < line.size(); ++i) {
            const uchar c = uchar(line[i]);
            const bool last = i + 1 == line.size();
            if (row.size() > 72) {   // room for one more =XX and the soft break
                out += row + "=\n";
                row.clear();
            }
            const bool plain = ((c > 0x20 && c < 0x7f) || ((c == ' ' || c == '\t') && !last)) && c != '='
                               && !(row.isEmpty() && (c == '.' || line.mid(i, 5) == "From "));
            if (plain)
                row += char(c);
            else
                (((row += '=') += hex[c >> 4]) += hex[c & 15]);
        }
        out += row + '\n';
    }
    return out;
}

struct Outcome { QString status, why; };   // sent, not_sent, unsure

// Whether an exit code (sysexits.h) says for certain that the mail wasn't
// accepted. An input/output (74) or protocol (76) error can come after the
// server had it. msmtp's other codes all come before that. sendmail's 75 means
// "queued", and ssmtp or a script may exit 1 for anything, so of any other
// program only the codes that can't mean that count.
bool surelyNotSent(const QString &program, int code) {
    if (code == 74 || code == 76)
        return false;
    return QFileInfo(program).fileName() == "msmtp" || (code >= 64 && code <= 69) || code == 77 || code == 78 || code == 126 || code == 127;
}

// Runs the mail program once, with the recipient as its one argument after
// -i, and the message on stdin. No shell is involved.
Outcome hand(const QString &command, const QString &to, const QByteArray &message) {
    QStringList args = QProcess::splitCommand(command);
    const QString program = args.takeFirst();
    args << "-i" << to;
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(program, args);
    if (!p.waitForStarted(10000)) {
        if (p.error() == QProcess::FailedToStart)
            return {"not_sent", program + " couldn't be started: " + p.errorString()};
        p.kill();
        p.waitForFinished(5000);
        return {"unsure", program + " didn't start in time"};
    }
    p.write(message);
    p.closeWriteChannel();
    if (!p.waitForFinished(mailTimeoutSeconds * 1000)) {
        p.kill();
        p.waitForFinished(5000);
        return {"unsure", QString("%1 didn't finish in %2 seconds").arg(program).arg(mailTimeoutSeconds)};
    }
    const QString said = QString::fromUtf8(p.readAll()).simplified().right(300);
    if (p.exitStatus() != QProcess::NormalExit)
        return {"unsure", program + " was cut off" + (said.isEmpty() ? QString() : ": " + said)};
    if (p.exitCode() == 0)
        return {"sent", {}};
    const QString why = QString("%1 stopped with exit code %2").arg(program).arg(p.exitCode()) + (said.isEmpty() ? QString() : ": " + said);
    return {surelyNotSent(program, p.exitCode()) ? "not_sent" : "unsure", why};
}

CommandResult answer(const QString &status, const QString &reason, const QJsonObject &draft) {
    return {status == "sent" ? 0 : 1, {{"status", status}, {"reason", reason}, {"draft", draft["id"]}}, {}};
}

} // namespace

bool parseFrom(const QString &from, QString *name, QString *address) {
    static const QRegularExpression shape(QRegularExpression::anchoredPattern("([^<>]*)<([^<>]*)>"));
    const QString text = from.trimmed();
    const auto m = shape.match(text);
    *name = m.hasMatch() ? m.captured(1).trimmed() : QString();
    *address = m.hasMatch() ? m.captured(2).trimmed() : text;
    if (name->size() >= 2 && name->startsWith('"') && name->endsWith('"'))
        *name = name->mid(1, name->size() - 2).replace("\\\"", "\"").replace("\\\\", "\\");
    return name->size() <= 200 && !hiddenCharacters(*name) && isMailAddress(*address);
}

QString newMessageId(const QString &from, const QDateTime &at) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    QString id = "<kin." + at.toUTC().toString("yyyyMMddHHmmss") + '.';
    for (int i = 0; i < 16; ++i)
        id += QChar(alphabet[QRandomGenerator::system()->bounded(36)]);
    return id + '@' + from.section('@', 1) + '>';
}

QByteArray message(const Mail &mail) {
    QByteArray m;
    m += "From: " + nameAndAddress(mail.fromName, mail.from) + '\n';
    m += "To: " + mail.to.toLatin1() + '\n';
    m += "Subject: " + headerText(mail.subject) + '\n';
    m += "Date: " + mail.date.toString(Qt::RFC2822Date).toLatin1() + '\n';
    m += "Message-ID: " + mail.messageId.toLatin1() + '\n';
    m += "MIME-Version: 1.0\n"
         "Content-Type: text/plain; charset=UTF-8\n"
         "Content-Transfer-Encoding: quoted-printable\n"
         "\n";
    return m + quotedPrintable(mail.text.toUtf8());
}

QString mailOff(const ClientSettings &settings) {
    QString name, address;
    const QString how = "in " + ClientSettings::defaultPath() + " on this computer, set from = \"Name <me@example.com>\" and command = \"msmtp\" under [mail]";
    if (settings.mailFrom.trimmed().isEmpty() || QProcess::splitCommand(settings.mailCommand).isEmpty())
        return "sending is off. To turn it on, " + how;
    if (!parseFrom(settings.mailFrom, &name, &address))
        return "sending is off: from under [mail] isn't a name and an address Kin can use. To turn it on, " + how;
    return {};
}

CommandResult sendMail(Dispatch &dispatch, const QJsonObject &draft) {
    if (!isOwner(dispatch.actor().client))
        return CommandResult::fail(onlyTheOwner(dispatch.actor().client));
    if (const QString off = mailOff(dispatch.settings()); !off.isEmpty())
        return CommandResult::fail(off);
    const QJsonObject quoted = draft["quoted"].toObject();
    Mail mail;
    parseFrom(dispatch.settings().mailFrom, &mail.fromName, &mail.from);
    mail.to = draft["to"].toString();
    mail.subject = quoted["subject"].toString();
    mail.text = quoted["text"].toString();
    mail.date = QDateTime::currentDateTime();
    mail.messageId = newMessageId(mail.from, mail.date);
    // Whatever the outbox answered, only this shape becomes a message.
    if (const QString problem = contentProblem(mail.to, mail.subject, mail.text); !problem.isEmpty())
        return answer("refused", "Not sent: " + problem + ".", draft);

    const QJsonValue id = draft["id"];
    const CommandResult started = dispatch.call("mail-started", {{"draft", id}, {"message_id", mail.messageId},
                                                                 {"version", draftVersion(mail.to, mail.subject, mail.text)}});
    if (!started.error.isEmpty()) {
        // The answer may be all that got lost. Nothing was sent, so say that,
        // in case the draft is marked now.
        dispatch.call("mail-ended", {{"draft", id}, {"message_id", mail.messageId}, {"outcome", "not_sent"}});
        return CommandResult::fail("not sent: " + started.error);
    }
    if (started.json["status"].toString() != "applied") {
        CommandResult r = answer("refused", started.json["reason"].toString(), draft);
        r.json["changed"] = started.json["changed"].toBool();
        return r;
    }

    const Outcome out = hand(dispatch.settings().mailCommand, mail.to, message(mail));

    CommandResult ended;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt)
            QThread::sleep(attempt);
        ended = dispatch.call("mail-ended", {{"draft", id}, {"message_id", mail.messageId}, {"outcome", out.status}, {"reason", out.why}});
        if (ended.error.isEmpty())
            break;
    }
    if (const bool recorded = ended.error.isEmpty() && ended.json["status"].toString() == "applied"; !recorded) {
        const QString why = ended.error.isEmpty() ? ended.json["reason"].toString() : ended.error;
        return answer(out.status, (out.status == "sent" ? "The mail was sent" : out.status == "not_sent" ? "The mail was not sent (" + out.why + ")"
                                                                                                          : "Kin isn't sure the mail was sent (" + out.why + ")")
                                      + ", but Kin couldn't record that: " + why, draft);
    }
    CommandResult r = answer(out.status, out.status == "sent" ? ended.json["echo"].toString()
                                         : out.status == "not_sent" ? "Not sent: " + out.why + ". The draft is still in the outbox."
                                                                    : "Kin isn't sure this was sent: " + out.why + ". Look in your Sent folder before you do anything else.", draft);
    r.json["change"] = ended.json["change"];
    return r;
}

CommandResult settleMail(Dispatch &dispatch, const QJsonObject &draft, bool sent) {
    return dispatch.call("mail-ended", {{"draft", draft["id"]}, {"message_id", draft["message_id"]}, {"settle", true},
                                        {"outcome", sent ? "sent" : "not_sent"}, {"reason", "you looked in your Sent folder"}});
}
