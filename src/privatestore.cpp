#include "privatestore.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {

const QRegularExpression &idShape() {
    static const QRegularExpression re("^[a-z]-[A-Za-z0-9-]+$");
    return re;
}

QString header(const QString &name) {
    return "<!-- Private facts about " + name + ", one per line as \"- Key: value\".\n"
           "     They stay on this computer: Kin never sends them anywhere. -->\n\n";
}

} // namespace

PrivateStore::PrivateStore(const QString &directory) : m_directory(directory) {
    QDir().mkpath(directory);
    QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

QString PrivateStore::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/kin/private";
}

QString PrivateStore::path(const QString &id) const {
    return idShape().match(id).hasMatch() ? m_directory + '/' + id + ".md" : QString();
}

QVector<QPair<QString, QString>> PrivateStore::facts(const QString &id) const {
    QVector<QPair<QString, QString>> out;
    QFile file(path(id));
    if (path(id).isEmpty() || !file.open(QIODevice::ReadOnly))
        return out;
    static const QRegularExpression fact("^- ([^:]+):\\s*(.*)$");
    for (const QString &line : QString::fromUtf8(file.readAll()).split('\n')) {
        if (const auto m = fact.match(line.trimmed()); m.hasMatch())
            out << qMakePair(m.captured(1).trimmed(), m.captured(2).trimmed());
    }
    return out;
}

QString PrivateStore::ensure(const QString &id, const QString &name) {
    const QString p = path(id);
    if (p.isEmpty() || QFile::exists(p))
        return p;
    QFile file(p);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFile::ReadOwner | QFile::WriteOwner))
        return {};
    file.write(header(name).toUtf8());
    return p;
}

bool PrivateStore::move(const QString &fromId, const QString &toId) {
    const QString from = path(fromId), to = path(toId);
    if (from.isEmpty() || to.isEmpty())
        return false;
    QFile in(from);
    if (!in.exists())
        return true;
    if (!in.open(QIODevice::ReadOnly))
        return false;
    QString text = QString::fromUtf8(in.readAll());
    in.close();
    text.remove(QRegularExpression("^<!--.*?-->\\s*", QRegularExpression::DotMatchesEverythingOption));
    if (!QFile::exists(to)) {
        ensure(toId, toId);
    }
    QFile out(to);
    if (!out.open(QIODevice::Append))
        return false;
    out.write(("\n" + text.trimmed() + "\n").toUtf8());
    out.close();
    return QFile::remove(from);
}

bool PrivateStore::remove(const QString &id) {
    const QString p = path(id);
    return !p.isEmpty() && (!QFile::exists(p) || QFile::remove(p));
}

QStringList PrivateStore::ids() const {
    QStringList out;
    for (const QString &name : QDir(m_directory).entryList({"*.md"}, QDir::Files, QDir::Name))
        out << name.chopped(3);
    return out;
}
