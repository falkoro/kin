#pragma once

#include <QStringList>

// True when these arguments open the window: none, or "open", and a display to
// open it on. Anything else is a command, which needs no display.
bool wantsWindow(const QStringList &args);

// True when the first argument names a command.
bool isCommand(const QStringList &args);

// Runs one command and returns the exit code: 0 for success, 1 for failure,
// with plain errors on stderr as "kin: …".
int runCli(const QStringList &args);

// kin skill prints the agent skill; kin skill install installs it for Claude
// Code with the private folder's deny rules, and registers Kin's MCP server.
int runSkill(const QStringList &args);
