#pragma once

#include <QHash>
#include <QString>
#include <QVariant>
#include <QVector>

// The little of TOML that kin.toml uses: [table] and [a.b] headers, and
// key = "string" | 'string' | number | true | false, with # comments. Keys
// outside a table are under "". Anything else is skipped, never an error.
QHash<QString, QHash<QString, QVariant>> readToml(const QString &text);

// ~/.config/kin/kin.toml on a computer that uses Kin.
struct ClientSettings {
    QString server, edit;                 // [server] url, edit
    QString agent = "claude", model = "haiku";   // [agent] command, model
    double maxBudgetUsd = 0.05;           // [agent] max_budget_usd
    bool ownSettings = false;             // [agent] own_settings: load the user's Claude Code settings and hooks
    QString mailFrom, mailCommand;        // [mail] from, command: "Name <me@example.com>", "msmtp"; sending is off without them
    static QString defaultPath();         // $XDG_CONFIG_HOME/kin/kin.toml
    static ClientSettings read(const QString &path);   // KIN_SERVER overrides the url; a missing file gives the defaults
};

struct Kind { QString key, label, plural; };   // label and plural "" → the window's own words

// kin.toml in the folder, shared by every computer.
struct FolderSettings {
    QVector<Kind> kinds;
    static FolderSettings read(const QString &path);   // a missing file gives the defaults
    static QString defaults();                          // the file Kin writes when there is none
};
