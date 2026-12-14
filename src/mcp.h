#pragma once

#include <QDateTime>
#include <QJsonValue>
#include <optional>

#include "commands.h"

struct McpContext {
    Writer &writer;
    QString device;              // the computer, or on the server the token's device
    bool upkeep = false;         // undo, merge and forget too
    QString sentence, sentenceQuote;   // a sentence typed into Kin: every write is stamped with it
    QDateTime sentenceAt;
    bool backups = false;
};

// One MCP conversation: a stdio process, or one Mcp-Session-Id over HTTP.
class McpSession {
public:
    explicit McpSession(const McpContext &context);
    std::optional<QJsonValue> handle(const QJsonValue &message);   // a response, or nothing for a notification
    QString clientName() const { return m_client; }
    static QJsonArray tools(bool upkeep);

private:
    QJsonObject callTool(const QString &name, QJsonObject args);

    McpContext m_context;
    QString m_client = "mcp";
};

// kin mcp [--scope upkeep] [--sentence <job>]: newline-delimited JSON-RPC on
// stdin and stdout, logs on stderr.
int runMcp(const QStringList &args);
