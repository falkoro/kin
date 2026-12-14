#pragma once

#include <QJsonObject>
#include <QStringList>

#include "writer.h"

// What a command answers: code 0 with its JSON, or code 1 with either JSON (it
// ran but didn't succeed: refused, conflict, failed) or a plain error line.
// `kin <command> --json` prints the JSON, and POST /api/<command> returns it
// (200, 422, or 400 with {"error": …}).
struct CommandResult {
    int code = 0;
    QJsonObject json;
    QString error;
    static CommandResult fail(const QString &error) { return {1, {}, error}; }
};

struct Context {
    Writer &writer;
    Actor actor;
    QDate today;
    bool backups = false;   // the server keeps nightly backups, so forget says until when
};

// The one table of commands, shared by the CLI, the server's /api and MCP.
CommandResult runCommand(const QString &name, const QJsonObject &args, Context &context);
QStringList commandNames();
bool isWrite(const QString &name);

// A person as every caller sees them; quoted text is marked as data.
QJsonObject personJson(const Vault &vault, const Record &record, QDate today);
