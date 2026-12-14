#pragma once

#include <QPair>
#include <QStringList>
#include <QVector>

// Private facts, one file per person on this computer:
// ~/.local/share/kin/private/<id>.md. Nothing in it is ever sent anywhere: no
// command reads it except `kin private`, which prints only its path, and the
// window, which shows it on this computer alone.
class PrivateStore {
public:
    explicit PrivateStore(const QString &directory);   // created 0700
    static QString defaultDirectory();                   // $XDG_DATA_HOME/kin/private
    QString path(const QString &id) const;               // "" for an id that isn't one
    QVector<QPair<QString, QString>> facts(const QString &id) const;   // its "- Key: value" lines
    QString ensure(const QString &id, const QString &name);            // the path; creates the file 0600
    bool move(const QString &fromId, const QString &toId);             // after a merge: appends, then deletes
    bool remove(const QString &id);                                     // after a forget
    QStringList ids() const;

private:
    QString m_directory;
};
