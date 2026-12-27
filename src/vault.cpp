#include "vault.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QStringDecoder>
#include <algorithm>
#include <atomic>
#include <thread>
#include <dirent.h>
#include <sys/stat.h>

#include "dates.h"

namespace {

int editDistance(const QString &a, const QString &b) {
    QVector<int> row(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j)
        row[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        int diagonal = row[0];
        row[0] = i;
        for (int j = 1; j <= b.size(); ++j) {
            const int above = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = above;
        }
    }
    return row[b.size()];
}

// Close enough to be a typo: within 1 for words of 4+ letters, within 2 for 8+.
bool near(const QString &a, const QString &b) {
    const qsizetype shorter = std::min(a.size(), b.size());
    if (shorter < 4)
        return false;
    return editDistance(a, b) <= (shorter >= 8 ? 2 : 1);
}

// Folds a stretch of non-ASCII text: lower case, accents dropped, and a few
// letters that have no decomposition spelled out.
void foldRun(QStringView run, QString &out) {
    const QString decomposed = run.toString().toLower().normalized(QString::NormalizationForm_KD);
    for (const QChar c : decomposed) {
        if (c.category() == QChar::Mark_NonSpacing)
            continue;
        switch (c.unicode()) {
        case 0x0131: out += 'i'; break;    // ı
        case 0x00F8: out += 'o'; break;    // ø
        case 0x00E6: out += "ae"; break;   // æ
        case 0x00DF: out += "ss"; break;   // ß
        case 0x0142: out += 'l'; break;    // ł
        case 0x0111: out += 'd'; break;    // đ
        case 0x0153: out += "oe"; break;   // œ
        case 0x00FE: out += "th"; break;   // þ
        default: out += c;
        }
    }
}

// ASCII is only lowered; the rest goes through foldRun a stretch at a time,
// because normalising whole lines made search slow on a large folder.
QString plainFold(const QString &text) {
    QString out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size();) {
        const bool ascii = text[i].unicode() < 128;
        qsizetype j = i;
        while (j < text.size() && (text[j].unicode() < 128) == ascii)
            ++j;
        if (ascii) {
            const qsizetype at = out.size();
            out.append(QStringView(text).sliced(i, j - i));
            for (QChar *c = out.data() + at, *end = out.data() + out.size(); c != end; ++c) {
                if (c->unicode() >= 'A' && c->unicode() <= 'Z')
                    *c = QChar(c->unicode() + 32);
            }
        } else {
            foldRun(QStringView(text).sliced(i, j - i), out);
        }
        i = j;
    }
    return out;
}

bool isPhone(const QString &text) {
    static const QRegularExpression re("^[+0-9 ()./-]{6,}$");
    return re.match(text.trimmed()).hasMatch() && Vault::phoneDigits(text).size() >= 6;
}

bool samePhone(const QString &a, const QString &b) {
    const QString x = Vault::phoneDigits(a), y = Vault::phoneDigits(b);
    if (x.isEmpty() || y.isEmpty())
        return false;
    if (x == y)
        return true;
    const QString &shorter = x.size() < y.size() ? x : y;
    const QString &longer = x.size() < y.size() ? y : x;
    return shorter.size() >= 9 && longer.endsWith(shorter);
}

QStringList names(const Record &r) {
    return QStringList({r.name}) + r.aliases;
}

} // namespace

QStringList Vault::foldWords(const QString &text) {
    static const QRegularExpression separators("[^\\p{L}\\p{N}]+");
    return plainFold(text).split(separators, Qt::SkipEmptyParts);
}

QString Vault::fold(const QString &text) {
    QStringList words = foldWords(text);
    words.sort();
    return words.join(' ');
}

QString Vault::slug(const QString &name) {
    QStringList words;
    for (const QString &word : foldWords(name)) {
        QString ascii;
        for (const QChar c : word) {
            if (c.unicode() < 128)
                ascii += c;
        }
        if (!ascii.isEmpty())
            words << ascii;
    }
    return words.isEmpty() ? QString("someone") : words.join('-');
}

QString Vault::phoneDigits(const QString &phone) {
    QString digits;
    for (const QChar c : phone) {
        if (c.isDigit())
            digits += c;
    }
    while (digits.startsWith('0'))
        digits.remove(0, 1);
    return digits;
}

namespace {

struct FileBytes { QByteArray bytes; QString error; };

// On a cold disk, 20,000 files read one at a time took half a minute; read
// by several threads at once the disk can queue them, and it takes seconds.
QVector<FileBytes> readFiles(const QVector<QString> &paths) {
    QVector<FileBytes> out(paths.size());
    FileBytes *filled = out.data();   // each thread fills its own entries
    std::atomic<qsizetype> next = 0;
    const auto work = [&] {
        for (qsizetype i = next++; i < paths.size(); i = next++) {
            QFile file(paths[i]);
            if (file.open(QIODevice::ReadOnly))
                filled[i].bytes = file.readAll();
            if (file.error() != QFileDevice::NoError)
                filled[i].error = file.errorString();
        }
    };
    std::vector<std::thread> threads(std::clamp<qsizetype>(paths.size() / 256, 0, 15));
    for (std::thread &t : threads)
        t = std::thread(work);
    work();
    for (std::thread &t : threads)
        t.join();
    return out;
}

} // namespace

Vault::Vault(const QString &folder) : m_folder(folder) {}

void Vault::refresh() {
    // Plain stat calls rather than QFileInfo: at 20,000 files the
    // QDateTime work alone cost more than reading the directories.
    // Changed files are listed first, then read together, then parsed in order.
    struct Pending { QString path, name; qint64 modified, size; quint64 inode; bool isOrg; };
    QVector<Pending> pending;
    int seen = 0;
    qsizetype known = 0;   // how many of the files it had are still there
    const quint32 pass = ++m_pass;
    const auto nanoseconds = [](const timespec &t) { return qint64(t.tv_sec) * 1000000000 + t.tv_nsec; };
    const auto look = [&](const QString &path, const struct stat &st) {
        ++seen;
        auto cached = m_cache.find(path);
        if (cached != m_cache.end()) {
            ++known;
            cached->pass = pass;
            if (cached->record.modified == nanoseconds(st.st_mtim) && cached->record.size == st.st_size && cached->record.inode == st.st_ino)
                return;
        }
        pending << Pending{path, path.section('/', 1), nanoseconds(st.st_mtim), st.st_size, st.st_ino, path.startsWith("orgs/")};
    };
    // On btrfs a file that another program is just replacing can be missing
    // from the listing. Then the folder itself changed a moment ago or
    // meanwhile, so it is listed again, for the names that weren't there.
    for (const QString &sub : {QString("people"), QString("orgs")}) {
        const qsizetype first = pending.size();
        QSet<QString> already;   // of the files that weren't known; filled for a second listing only
        for (int again = 0; again < 4; ++again) {
            DIR *dir = opendir(QFile::encodeName(m_folder + '/' + sub).constData());
            if (!dir)
                break;
            struct stat st;
            timespec now;
            const qint64 before = fstat(dirfd(dir), &st) == 0 ? nanoseconds(st.st_mtim) : 0;
            clock_gettime(CLOCK_REALTIME, &now);
            const bool lately = nanoseconds(now) - before < 100000000;
            while (const dirent *d = readdir(dir)) {
                const QString name = QFile::decodeName(d->d_name);
                if (name.startsWith('.') || !name.endsWith(".md", Qt::CaseInsensitive))
                    continue;
                const QString path = sub + '/' + name;
                if (again) {
                    const auto cached = m_cache.constFind(path);
                    if (already.contains(path) || (cached != m_cache.cend() && cached->pass == pass))
                        continue;
                }
                if (fstatat(dirfd(dir), d->d_name, &st, 0) == 0 && S_ISREG(st.st_mode))
                    look(path, st);
            }
            const bool meanwhile = fstat(dirfd(dir), &st) == 0 && nanoseconds(st.st_mtim) != before;
            closedir(dir);
            if (!meanwhile && (!lately || again))
                break;
            for (qsizetype i = already.isEmpty() ? first : pending.size() - 1; i < pending.size(); ++i)
                already << pending[i].path;
        }
    }
    // One it had is gone only when it isn't there, whatever the listing says.
    if (known < m_cache.size()) {
        for (const QString &path : m_cache.keys()) {
            struct stat st;
            if (m_cache[path].pass != pass && stat(QFile::encodeName(m_folder + '/' + path).constData(), &st) == 0 && S_ISREG(st.st_mode))
                look(path, st);
        }
    }
    bool changed = !pending.isEmpty();
    QVector<QString> paths;
    for (const Pending &p : std::as_const(pending))
        paths << m_folder + '/' + p.path;
    const QVector<FileBytes> read = readFiles(paths);
    for (qsizetype i = 0; i < pending.size(); ++i) {
        const QString &path = pending[i].path, &name = pending[i].name;
        Cached entry;
        entry.pass = pass;
        entry.record.path = path;
        entry.record.modified = pending[i].modified;
        entry.record.size = pending[i].size;
        entry.record.inode = pending[i].inode;
        entry.record.isOrg = pending[i].isOrg;
        auto problem = [&](const QString &message, int line = 0) { entry.problems << Problem{path, line, message}; };
        if (name.contains(".sync-conflict-") || name.contains("conflicted copy") || name.contains("(conflict")) {
            problem("a sync conflict copy, not loaded; merge it by hand and delete it");
            m_cache.insert(path, entry);
            continue;
        }
        if (!read[i].error.isEmpty()) {
            problem("can't be read: " + read[i].error);
            m_cache.insert(path, entry);
            continue;
        }
        const QByteArray &bytes = read[i].bytes;
        QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString text = decoder(bytes);
        if (bytes.trimmed().isEmpty())
            problem("an empty file");
        else if (bytes.contains('\0'))
            problem("not a text file");
        else if (decoder.hasError())
            problem("not valid UTF-8");
        if (!entry.problems.isEmpty()) {
            m_cache.insert(path, entry);
            continue;
        }
        const PersonText person(text);
        const FrontMatter fm = person.frontMatter();
        for (const QString &message : fm.problems) {
            static const QRegularExpression lineNumber("^line (\\d+): (.*)$");
            const auto m = lineNumber.match(message);
            m.hasMatch() ? problem(m.captured(2), m.captured(1).toInt()) : problem(message);
        }
        Record &r = entry.record;
        r.id = fm.scalar("id").trimmed();
        if (!fm.present || r.id.isEmpty()) {
            if (fm.present || fm.problems.isEmpty())
                problem("no id; kin lint --fix gives it one");
            m_cache.insert(path, entry);
            continue;
        }
        r.name = fm.scalar("name").trimmed();
        if (r.name.isEmpty())
            r.name = name.chopped(3);
        r.kind = fm.scalar("kind");
        r.org = fm.scalar("org");
        static const QRegularExpression link("^\\[\\[([^\\]|]+)(\\|[^\\]]*)?\\]\\]$");
        if (const auto m = link.match(r.org); m.hasMatch())
            r.org = m.captured(1);
        r.howWeMet = fm.scalar("how_we_met");
        r.rhythm = fm.scalar("rhythm");
        r.aliases = fm.list("aliases");
        r.emails = fm.list("emails") + fm.list("email");
        r.phones = fm.list("phones") + fm.list("phone");
        r.distinctFrom = fm.list("distinct_from");
        r.importRef = fm.scalar("import_ref").trimmed();
        r.pausedUntil = QDate::fromString(fm.scalar("rhythm_paused_until"), Qt::ISODate);
        const QString outreach = fm.scalar("outreach").trimmed();
        r.outreach = outreachStatus(outreach).isEmpty() ? outreach : outreachStatus(outreach);
        r.next = person.next();
        r.facts = person.facts();
        r.timeline = person.timeline();
        r.notes = person.notes();
        for (const QString &n : names(r)) {
            r.nameWords << foldWords(n);
            QStringList sorted = r.nameWords.last();
            sorted.sort();
            r.foldedNames << sorted.join(' ');
        }
        if (!r.rhythm.isEmpty() && !rhythmValid(r.rhythm))
            problem("rhythm \"" + r.rhythm + "\" can't be read (try 3w, 1m or monthly)", fm.spans.value("rhythm").first + 1);
        if (!r.outreach.isEmpty() && !outreachStatuses().contains(r.outreach))
            problem("outreach \"" + r.outreach + "\" can't be read (" + outreachStatuses().join(", ") + ")", fm.spans.value("outreach").first + 1);
        entry.ok = true;
        m_cache.insert(path, entry);
    }
    if (m_cache.size() != seen) {
        changed = true;
        m_cache.removeIf([pass](QHash<QString, Cached>::iterator it) { return it->pass != pass; });
    }
    if (changed || m_dirty || m_records.isEmpty())
        rebuild();
    m_dirty = false;
}

void Vault::rebuild() {
    QStringList paths = m_cache.keys();
    paths.sort();
    m_records.clear();
    m_byId.clear();
    m_duplicates.clear();
    for (const QString &path : paths) {
        const Cached &c = m_cache[path];
        if (!c.ok)
            continue;
        if (m_byId.contains(c.record.id)) {
            m_duplicates << Problem{path, 0, "the same id as " + m_records[m_byId[c.record.id]].path + " (" + c.record.id + "); not loaded"};
            continue;
        }
        m_byId.insert(c.record.id, int(m_records.size()));
        m_records << c.record;
    }
}

const Record *Vault::byId(const QString &id) const {
    const auto it = m_byId.find(id);
    return it == m_byId.end() ? nullptr : &m_records[*it];
}

const Record *Vault::byPath(const QString &path) const {
    for (const Record &r : m_records) {
        if (r.path == path)
            return &r;
    }
    return nullptr;
}

const Record *Vault::orgOf(const Record &record) const {
    if (record.org.isEmpty())
        return nullptr;
    if (const Record *org = byId(record.org))
        return org;
    const QString folded = fold(record.org);
    for (const Record &r : m_records) {
        if (r.isOrg && (r.foldedNames.value(0) == folded || r.path == "orgs/" + record.org + ".md" || r.path == "orgs/" + slug(record.org) + ".md"))
            return &r;
    }
    return nullptr;
}

QVector<Problem> Vault::problems() const {
    QVector<Problem> all;
    QStringList paths = m_cache.keys();
    paths.sort();
    for (const QString &path : paths)
        all << m_cache[path].problems;
    return all + m_duplicates;
}

QVector<Candidate> Vault::matchNames(const QString &who, const QVector<const Record *> &pool, bool fuzzy) const {
    QVector<Candidate> exact, whole, prefix, near_;
    const QString folded = fold(who);
    const QStringList words = foldWords(who);
    if (words.isEmpty())
        return {};
    for (const Record *r : pool) {
        bool done = false;
        for (qsizetype i = 0; i < r->foldedNames.size(); ++i) {
            if (r->foldedNames[i] == folded) {
                exact << Candidate{r, i == 0 ? "name" : "alias"};
                done = true;
                break;
            }
        }
        if (done)
            continue;
        // Every typed word is a whole word of the name ("Jan" in Jan Smit, not
        // in Jansen); failing that, the start of one, for a name half typed.
        for (const QStringList &theirs : r->nameWords) {
            const auto each = [&](auto match) {
                return std::all_of(words.begin(), words.end(), [&](const QString &w) {
                    return std::any_of(theirs.begin(), theirs.end(), [&](const QString &t) { return match(t, w); });
                });
            };
            if (each([](const QString &t, const QString &w) { return t == w; })) {
                whole << Candidate{r, "first name"};
                done = true;
                break;
            }
            if (each([](const QString &t, const QString &w) { return t.startsWith(w); })) {
                prefix << Candidate{r, "start of a name"};
                done = true;
                break;
            }
        }
        if (done || !fuzzy)
            continue;
        for (const QStringList &theirs : r->nameWords) {
            int fuzzyWords = 0;
            const bool all = std::all_of(words.begin(), words.end(), [&](const QString &w) {
                for (const QString &t : theirs) {
                    if (t == w || t.startsWith(w))
                        return true;
                    if (near(t, w)) {
                        ++fuzzyWords;
                        return true;
                    }
                }
                return false;
            });
            if (all && fuzzyWords > 0) {
                near_ << Candidate{r, "similar"};
                break;
            }
        }
    }
    if (!exact.isEmpty())
        return exact;
    if (!whole.isEmpty())
        return whole;
    if (!prefix.isEmpty())
        return prefix;
    return near_;
}

Resolution Vault::resolve(const QString &whoText, const QString &aboutId) const {
    const QString who = whoText.trimmed();
    Resolution res;
    if (who.isEmpty())
        return res;
    if (const Record *r = byId(who)) {
        res.kind = Resolution::Found, res.record = r, res.why = "id";
        return res;
    }
    QVector<const Record *> all;
    for (const Record &r : m_records)
        all << &r;
    auto finish = [&](const QVector<Candidate> &found, bool fuzzy) {
        if (found.isEmpty())
            return res;
        if (found.size() == 1 && found[0].why != "similar" && !fuzzy) {
            res.kind = Resolution::Found, res.record = found[0].record, res.why = found[0].why;
            return res;
        }
        for (const Candidate &c : found) {
            if (!aboutId.isEmpty() && c.record->id == aboutId && c.why != "similar") {
                res.kind = Resolution::Found, res.record = c.record, res.why = c.why;
                return res;
            }
        }
        res.kind = Resolution::Unsure;
        res.candidates = found;
        return res;
    };
    if (who.contains('@')) {
        QVector<Candidate> found;
        for (const Record *r : all) {
            for (const QString &e : r->emails) {
                if (e.compare(who, Qt::CaseInsensitive) == 0) {
                    found << Candidate{r, "email"};
                    break;
                }
            }
        }
        return finish(found, false);
    }
    if (isPhone(who)) {
        QVector<Candidate> found;
        for (const Record *r : all) {
            if (std::any_of(r->phones.begin(), r->phones.end(), [&](const QString &p) { return samePhone(p, who); }))
                found << Candidate{r, "phone"};
        }
        return finish(found, false);
    }
    static const QRegularExpression fromOrg("^(.+?)\\s+(?:from|at|of|@)\\s+(.+)$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression inParens("^(.+?)\\s*\\((.+)\\)$");
    auto narrowed = fromOrg.match(who);
    if (!narrowed.hasMatch())
        narrowed = inParens.match(who);
    if (narrowed.hasMatch()) {
        QVector<const Record *> orgs;
        for (const Record *r : all) {
            if (r->isOrg)
                orgs << r;
        }
        const QVector<Candidate> orgMatch = matchNames(narrowed.captured(2), orgs, false);
        if (!orgMatch.isEmpty()) {
            QVector<const Record *> pool;
            for (const Record *r : all) {
                const Record *org = r->isOrg ? nullptr : orgOf(*r);
                if (org && std::any_of(orgMatch.begin(), orgMatch.end(), [&](const Candidate &c) { return c.record == org; }))
                    pool << r;
            }
            const QVector<Candidate> found = matchNames(narrowed.captured(1), pool, true);
            if (!found.isEmpty())
                return finish(found, false);
        }
    }
    const QVector<Candidate> found = matchNames(who, all, true);
    if (!found.isEmpty() && found[0].why == "similar")
        return finish(found, true);
    return finish(found, false);
}

QVector<Candidate> Vault::similar(const QString &name, const QStringList &emails, const QStringList &phones) const {
    QVector<Candidate> out;
    for (const Record &r : m_records) {
        if (std::any_of(emails.begin(), emails.end(), [&](const QString &e) {
                return std::any_of(r.emails.begin(), r.emails.end(), [&](const QString &x) { return x.compare(e, Qt::CaseInsensitive) == 0; });
            })) {
            out << Candidate{&r, "email"};
        }
    }
    for (const Record &r : m_records) {
        if (!std::any_of(out.begin(), out.end(), [&](const Candidate &c) { return c.record == &r; })
            && std::any_of(phones.begin(), phones.end(), [&](const QString &p) {
                   return std::any_of(r.phones.begin(), r.phones.end(), [&](const QString &x) { return samePhone(x, p); });
               })) {
            out << Candidate{&r, "phone"};
        }
    }
    QVector<const Record *> pool;
    for (const Record &r : m_records) {
        if (!std::any_of(out.begin(), out.end(), [&](const Candidate &c) { return c.record == &r; }))
            pool << &r;
    }
    const QStringList words = foldWords(name);
    for (const Candidate &c : matchNames(name, pool, true)) {
        // A first name alone ("Jan") is only similar to a new "Jan Smit" when the
        // full name matches too, so check the other direction for prefix matches.
        if ((c.why == "first name" || c.why == "start of a name") && foldWords(c.record->name).size() > words.size())
            continue;
        out << c;
    }
    return out;
}

QVector<Owed> Vault::owed(QDate today) const {
    QVector<Owed> out;
    for (const Record &r : m_records) {
        for (const Task &t : r.next) {
            if (t.state == ' ' && t.due.isValid() && t.due <= today)
                out << Owed{&r, t, int(t.due.daysTo(today))};
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Owed &a, const Owed &b) {
        if (a.task.due != b.task.due)
            return a.task.due < b.task.due;
        return a.person->name.localeAwareCompare(b.person->name) < 0;
    });
    return out;
}

QVector<Quiet> Vault::quiet(QDate today, int limit) const {
    QVector<Quiet> out;
    for (const Record &r : m_records) {
        if (r.isOrg || r.rhythm.isEmpty() || !rhythmValid(r.rhythm) || (r.pausedUntil.isValid() && r.pausedUntil > today) || r.timeline.isEmpty())
            continue;
        std::optional<Entry> last;
        for (const Entry &e : r.timeline) {
            if (isTwoWay(e.type) && e.date <= today && (!last || e.date > last->date))
                last = e;
        }
        if (!last) {
            for (const Entry &e : r.timeline) {
                if (!last || e.date < last->date)
                    last = e;
            }
        }
        const QDate due = rhythmDue(r.rhythm, last->date);
        const int past = int(due.daysTo(today));
        if (past <= 0)
            continue;
        Quiet q{&r, *last, std::nullopt, int(last->date.daysTo(today)), past};
        for (const Entry &e : r.timeline) {
            if (e.type == "mail in" && e.date > last->date && (!q.newerMail || e.date > q.newerMail->date))
                q.newerMail = e;
        }
        out << q;
    }
    std::sort(out.begin(), out.end(), [](const Quiet &a, const Quiet &b) {
        if (a.daysPast != b.daysPast)
            return a.daysPast > b.daysPast;
        return a.person->name.localeAwareCompare(b.person->name) < 0;
    });
    if (limit >= 0 && out.size() > limit)
        out.resize(limit);
    return out;
}

QVector<Hit> Vault::search(const QString &text, int limit) const {
    QVector<Hit> out;
    const QString needle = plainFold(text.trimmed());
    if (needle.isEmpty())
        return out;
    for (const Record &r : m_records) {
        QStringList lines = names(r) + r.emails;
        for (const Task &t : r.next) lines << t.text;
        for (const Fact &f : r.facts) lines << f.key + ": " + f.value;
        for (const Entry &e : r.timeline) lines << e.text;
        lines << r.notes.split('\n');
        for (const QString &line : lines) {
            if (plainFold(line).contains(needle)) {
                out << Hit{&r, line};
                if (out.size() >= limit)
                    return out;
                break;
            }
        }
    }
    return out;
}
