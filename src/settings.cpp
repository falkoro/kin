#include "settings.h"

#include <QFile>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {

QString readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

// The value after "=", with a trailing comment removed outside quotes.
QVariant value(const QString &raw) {
    const QString t = raw.trimmed();
    if (t.startsWith('"')) {
        QString out;
        for (int i = 1; i < t.size(); ++i) {
            if (t[i] == '"')
                return out;
            if (t[i] == '\\' && i + 1 < t.size()) {
                const QChar c = t[++i];
                out += c == 'n' ? QChar('\n') : c == 't' ? QChar('\t') : c;
            } else {
                out += t[i];
            }
        }
        return out;
    }
    if (t.startsWith('\'')) {
        const int end = t.indexOf('\'', 1);
        return end < 0 ? t.mid(1) : t.mid(1, end - 1);
    }
    const QString bare = t.section('#', 0, 0).trimmed();
    if (bare == "true" || bare == "false")
        return bare == "true";
    bool ok = false;
    const double number = bare.toDouble(&ok);
    return ok ? QVariant(number) : QVariant(bare);
}

QString unquoted(QString key) {
    key = key.trimmed();
    if (key.size() >= 2 && (key.startsWith('"') || key.startsWith('\'')))
        key = key.mid(1, key.size() - 2);
    return key;
}

} // namespace

QHash<QString, QHash<QString, QVariant>> readToml(const QString &text) {
    QHash<QString, QHash<QString, QVariant>> out;
    QString table;
    static const QRegularExpression header("^\\[\\s*([^\\[\\]]+?)\\s*\\]\\s*(#.*)?$");
    for (const QString &raw : text.split('\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        if (const auto m = header.match(line); m.hasMatch()) {
            QStringList parts = m.captured(1).split('.');
            for (QString &p : parts)
                p = unquoted(p);
            table = parts.join('.');
            out[table];
            continue;
        }
        const int eq = line.indexOf('=');
        if (eq <= 0)
            continue;
        out[table].insert(unquoted(line.left(eq)), value(line.mid(eq + 1)));
    }
    return out;
}

QString ClientSettings::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/kin/kin.toml";
}

ClientSettings ClientSettings::read(const QString &path) {
    const auto toml = readToml(readFile(path));
    ClientSettings s;
    s.server = toml["server"].value("url").toString().trimmed();
    s.edit = toml["server"].value("edit").toString();
    s.agent = toml["agent"].value("command", s.agent).toString();
    s.model = toml["agent"].value("model", s.model).toString();
    s.maxBudgetUsd = toml["agent"].value("max_budget_usd", s.maxBudgetUsd).toDouble();
    s.ownSettings = toml["agent"].value("own_settings", s.ownSettings).toBool();
    s.mailFrom = toml["mail"].value("from").toString();
    s.mailCommand = toml["mail"].value("command").toString();
    if (qEnvironmentVariableIsSet("KIN_SERVER"))
        s.server = qEnvironmentVariable("KIN_SERVER").trimmed();
    while (s.server.endsWith('/'))
        s.server.chop(1);
    return s;
}

QString FolderSettings::defaults() {
    return "# Kin's settings for this folder, shared by every computer that uses it.\n"
           "#\n"
           "# The kinds of people. Each window names them in its own language; give one\n"
           "# a label and plural to name it yourself, or add a kind of your own:\n"
           "#\n"
           "#   [kinds.client]\n"
           "#   label = \"Client\"\n"
           "#   plural = \"Clients\"\n"
           "\n"
           "[kinds.client]\n"
           "[kinds.lead]\n"
           "[kinds.collaborator]\n"
           "[kinds.maintainer]\n"
           "[kinds.friend]\n";
}

FolderSettings FolderSettings::read(const QString &path) {
    QString text = readFile(path);
    if (!QFile::exists(path))
        text = defaults();
    const auto toml = readToml(text);
    FolderSettings s;
    // In the order the file lists them, which a hash forgets.
    static const QRegularExpression kindHeader("^\\s*\\[\\s*kinds\\.([^\\]\\s]+)\\s*\\]", QRegularExpression::MultilineOption);
    for (auto it = kindHeader.globalMatch(text); it.hasNext();) {
        const QString key = unquoted(it.next().captured(1));
        if (std::any_of(s.kinds.begin(), s.kinds.end(), [&](const Kind &k) { return k.key == key; }))
            continue;
        const auto &t = toml["kinds." + key];
        s.kinds << Kind{key, t.value("label").toString(), t.value("plural").toString()};
    }
    return s;
}
