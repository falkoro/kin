#include "lint.h"

#include "outbound.h"
#include "signature.h"

#include <QFile>

#include <algorithm>
#include <QRegularExpression>

namespace {

struct Finding {
    Problem problem;
    enum Fix { None, Id, LineId, DuplicateId, Heading } fix = None;
};

const QRegularExpression &idAtEnd() {
    static const QRegularExpression re("(?:^|\\s)\\^([A-Za-z0-9-]+)\\s*$");
    return re;
}

QString readText(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

QVector<Finding> findings(Vault &vault) {
    QVector<Finding> out;
    for (const Problem &p : vault.problems())
        out << Finding{p, p.message.startsWith("no id") ? Finding::Id : Finding::None};

    for (const Record &r : vault.records()) {
        const PersonText p(readText(vault.folder() + '/' + r.path));
        QSet<int> dated;
        for (const Task &t : p.next()) {
            if (t.due.isValid())
                dated << t.line;
        }
        for (const Entry &e : p.timeline())
            dated << e.line;
        QSet<QString> seen;
        for (int i = 0; i < p.lines().size(); ++i) {
            const QString &line = p.lines()[i];
            const Section section = p.sectionAt(i);
            if (section != Section::Next && section != Section::Facts && section != Section::Timeline)
                continue;
            const QString id = idAtEnd().match(line).captured(1);
            if (line.contains("[via::") && id.isEmpty())
                out << Finding{{r.path, i + 1, "a line Kin wrote has lost its id"}, Finding::LineId};
            if (!id.isEmpty() && seen.contains(id))
                out << Finding{{r.path, i + 1, "the id ^" + id + " is used twice"}, Finding::DuplicateId};
            seen << id;
            if (section == Section::Next && line.startsWith("- [") && !dated.contains(i))
                out << Finding{{r.path, i + 1, "a follow-up without a date Kin can read (YYYY-MM-DD)"}, Finding::None};
            if (section == Section::Timeline && line.startsWith("- ") && !dated.contains(i))
                out << Finding{{r.path, i + 1, "an entry Kin can't read (\"- YYYY-MM-DD type: text\")"}, Finding::None};
        }
        PersonText copy = p;
        for (const QString &heading : copy.addMissingHeadings())
            out << Finding{{r.path, 0, "no \"## " + heading + "\" heading"}, Finding::Heading};
        if (!r.org.isEmpty() && !vault.orgOf(r))
            out << Finding{{r.path, 0, "the org \"" + r.org + "\" isn't in Kin"}, Finding::None};
    }

    QVector<Problem> unreadable;
    const QVector<Draft> drafts = readDrafts(vault.folder(), &unreadable);
    for (const Problem &p : unreadable)
        out << Finding{p, Finding::None};
    for (const Draft &d : drafts) {
        if (!vault.byId(d.person))
            out << Finding{{d.path, 0, "a draft to \"" + d.person + "\", who isn't in Kin"}, Finding::None};
    }

    // Likely duplicates: the same folded name or a shared email, unless either
    // says they are different people.
    QHash<QString, QVector<const Record *>> byKey;
    for (const Record &r : vault.records()) {
        if (r.isOrg)
            continue;
        QSet<QString> keys{"name:" + Vault::fold(r.name)};
        for (const QString &e : r.emails)
            keys << "email:" + e.toLower();
        for (const QString &k : keys)
            byKey[k] << &r;
    }
    QSet<QString> reported;
    QStringList keys = byKey.keys();
    keys.sort();
    for (const QString &k : keys) {
        const auto &list = byKey[k];
        for (int i = 0; i < list.size(); ++i) {
            for (int j = i + 1; j < list.size(); ++j) {
                const Record *a = list[i], *b = list[j];
                const QString pair = a->id < b->id ? a->id + ' ' + b->id : b->id + ' ' + a->id;
                if (a->distinctFrom.contains(b->id) || b->distinctFrom.contains(a->id) || reported.contains(pair))
                    continue;
                reported << pair;
                out << Finding{{b->path, 0, "looks like " + a->name + " (" + a->path + "); if it's one person: kin merge " + a->id + ' ' + b->id},
                               Finding::None};
            }
        }
    }
    return out;
}

} // namespace

LintReport lint(Writer &writer, bool fix, const Actor &actor) {
    Vault &vault = writer.vault();
    vault.refresh();
    QVector<Finding> found = findings(vault);
    LintReport report;
    const bool fixable = std::any_of(found.begin(), found.end(), [](const Finding &f) { return f.fix != Finding::None; });
    if (fix && fixable) {
        QStringList fixed;
        const Result r = writer.commit(writer.start("lint_fix", actor), [&](Change &c, Writer::Files &files, QString *reason) {
            const QVector<Finding> now = findings(writer.vault());
            QStringList paths;
            for (const Finding &f : now) {
                if (f.fix != Finding::None && !paths.contains(f.problem.file))
                    paths << f.problem.file;
            }
            QSet<QString> taken;
            for (const Record &rec : writer.vault().records())
                taken << rec.id;
            for (const QString &path : paths) {
                PersonText *p = files.open(path, reason);
                if (!p)
                    return false;
                const QString before = p->text();
                // Line fixes first: they keep every line where it is.
                for (const Finding &f : now) {
                    if (f.problem.file != path)
                        continue;
                    const int i = f.problem.line - 1;
                    if (f.fix == Finding::LineId) {
                        p->ensureId(i);
                        fixed << path + ':' + QString::number(f.problem.line) + ": gave the line an id";
                    } else if (f.fix == Finding::DuplicateId) {
                        QString line = p->lines()[i];
                        const auto m = idAtEnd().match(line);
                        QSet<QString> inFile = p->ids();
                        line = line.left(m.capturedStart(1)) + newId("k-", inFile);
                        QStringList lines = p->text().split('\n');
                        const bool cr = lines[i].endsWith('\r');
                        lines[i] = line + (cr ? "\r" : "");
                        *p = PersonText(lines.join('\n'));
                        fixed << path + ':' + QString::number(f.problem.line) + ": gave the second ^" + m.captured(1) + " a new id";
                    }
                }
                for (const Finding &f : now) {
                    if (f.problem.file == path && f.fix == Finding::Id) {
                        const QString id = newId(path.startsWith("orgs/") ? "o-" : "p-", taken);
                        taken << id;
                        p->setKey("id", id);   // creates the front matter when there is none
                        fixed << path + ": gave it the id " + id;
                    }
                }
                const QStringList headings = p->addMissingHeadings();
                for (const QString &h : headings)
                    fixed << path + ": added \"## " + h + "\"";
                if (p->text() != before) {
                    const Record *owner = writer.vault().byPath(path);
                    c.edits << Edit{path, owner ? owner->id : p->frontMatter().scalar("id"), "file", "lint", before, p->text()};
                }
            }
            c.echo = QString("Fixed %1 problem%2").arg(fixed.size()).arg(fixed.size() == 1 ? "" : "s");
            return true;
        });
        report.change = r.change;
        if (r.status == "applied") {
            report.fixed = fixed;
            vault.refresh();
            found = findings(vault);
        } else {
            report.problems << Problem{{}, 0, "the fixes weren't saved: " + r.reason};
        }
    }
    for (const Finding &f : found)
        report.problems << f.problem;
    QString signature;
    Signature::read(writer.folder(), &signature);
    if (!signature.isEmpty())
        report.problems << Problem{signaturePath(), 0, signature};
    return report;
}
