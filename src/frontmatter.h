#pragma once

#include <QHash>
#include <QPair>
#include <QStringList>

// The YAML block at the top of a Markdown file, read tolerantly. Kin reads flat
// keys with scalar or list values, the way Obsidian writes them, and patches the
// lines of one key at a time; it never re-serialises the block, so unknown keys,
// comments and hand formatting survive every write.
struct FrontMatter {
    bool present = false;
    int open = -1, close = -1;                    // line indexes of the two '---'
    QHash<QString, QStringList> values;           // a scalar is a one-item list; quotes removed
    QHash<QString, QPair<int, int>> spans;        // key → its first and last line
    QStringList problems;                         // "line 4: …"; reading never fails
    QString scalar(const QString &key) const;     // "" when absent
    QStringList list(const QString &key) const;   // a scalar reads as a one-item list
};

FrontMatter readFrontMatter(const QStringList &lines);

// Each changes only that key's lines. A new key goes just before the closing
// '---', and a block is created when there is none. Values are bare unless they
// need quotes; lists are written as block lists ("  - x").
QStringList setScalar(QStringList lines, const QString &key, const QString &value);
QStringList setList(QStringList lines, const QString &key, const QStringList &items);
QStringList removeKey(QStringList lines, const QString &key);

// The value as it is written after "key: ".
QString yamlValue(const QString &value);
