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
    bool web = false, cards = false;   // over HTTP, where a client may show cards; cards: it needn't say so
};

// One MCP conversation: a stdio process, or one Mcp-Session-Id over HTTP.
class McpSession {
public:
    explicit McpSession(const McpContext &context);
    std::optional<QJsonValue> handle(const QJsonValue &message);   // a response, or nothing for a notification
    QString clientName() const { return m_client; }
    static QJsonArray tools(bool upkeep, bool cards = false);

private:
    std::optional<QJsonValue> cardMethod(const QString &method, const QJsonObject &params, const QJsonValue &id) const;
    QJsonObject callTool(const QString &name, QJsonObject args);

    McpContext m_context;
    QString m_client = "mcp";
    bool m_cards = false;   // the client shows MCP Apps cards
};

// kin mcp [--scope upkeep] [--sentence <job>]: newline-delimited JSON-RPC on
// stdin and stdout, logs on stderr.
int runMcp(const QStringList &args);
