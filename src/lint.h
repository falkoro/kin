#pragma once

#include "writer.h"

struct LintReport {
    QVector<Problem> problems;   // what is still wrong
    QStringList fixed;           // what --fix changed, one line each
    QString change;              // the fix's change id, when it wrote anything
};

// Checks the folder: files that can't be loaded, conflict copies, missing ids
// and headings, Kin lines without an id or with one used twice, unreadable
// dates, unknown orgs and likely duplicates. With `fix`, the fixable ones are
// fixed in one change, which undoes as one.
LintReport lint(Writer &writer, bool fix, const Actor &actor);
