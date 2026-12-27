#pragma once

#include <QDateTime>
#include <QStringList>
#include <QVector>

#include "vault.h"

// An e-mail waiting in the outbox: one file, drafts/<id>.md, with who it goes
// to in the front matter and the plain text below it.
//
//   ---
//   id: d-7f3k
//   person: p-7f3k
//   to: sanne@acme.example
//   subject: Your quote
//   by: claude-code on laptop
//   written: 2026-12-14T09:12:03+01:00
//   ---
//
//   Hi Sanne, …
//
// While it is being sent it also has `state`, `started` and `message_id`; a
// draft with a state can't be changed, dropped or sent again.
struct Draft {
    QString path, id, person, to, subject, text, by, changedBy, state, messageId;
    QDateTime written, started;
    QString version() const;   // of exactly what would be sent: address, subject and text
    // draft, sending or unsure. A send that has said nothing for longer than a
    // mail program may run was cut off, so nobody knows whether it went.
    QString stateAt(const QDateTime &now) const;
};

const int mailTimeoutSeconds = 120;        // how long the mail program may take
const int sendingUnsureAfterSeconds = 300;

QString draftVersion(const QString &to, const QString &subject, const QString &text);
Draft draftFrom(const QString &path, const PersonText &file);
// The drafts in the folder, oldest first. A file that isn't one goes to `problems`.
QVector<Draft> readDrafts(const QString &folder, QVector<Problem> *problems = nullptr);

QString plainBody(const QString &text);        // LF line ends, no blank lines around it
bool isMailAddress(const QString &address);    // one plain ASCII address, nothing around it
// Whether it holds something you wouldn't see on screen. `lines`: line breaks and tabs are fine.
bool hiddenCharacters(const QString &text, bool lines = false);
// Why it can't be mailed, in words, or "": first the mail itself, then who it goes to.
QString contentProblem(const QString &to, const QString &subject, const QString &text);
QString recipientProblem(const Vault &vault, const QString &person, const QString &to);

// Sending, and taking back a "not interested", is for the person at the
// keyboard: "cli" and "window". An agent goes by a name of its own
// (claude-code, an MCP client, api).
bool isOwner(const QString &client);
// The name a client gives itself, as it reads on screen, or `otherwise` when
// that reads as the owner's: "cli", "Window", "cli on laptop".
QString agentName(const QString &name, const QString &otherwise);
QString onlyTheOwner(const QString &client);   // what `client` is told when it tries to send
