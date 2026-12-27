// The core without a window: files, writes, undo, the server's parts.
// Every person here is made up; every address uses an .example domain.
#include <QtTest>
#include <QLockFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>

#include <csignal>
#include <filesystem>
#include <thread>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/resource.h>

#include "agent.h"
#include "commands.h"
#include "dates.h"
#include "frontmatter.h"
#include "journal.h"
#include "lint.h"
#include "mail.h"
#include "onceonly.h"
#include "outbound.h"
#include "privatestore.h"
#include "server.h"
#include "settings.h"
#include "shortform.h"
#include "personfile.h"
#include "signature.h"
#include "vault.h"
#include "vcard.h"
#include "writer.h"

// On btrfs, a file that is replaced while its folder is listed can be missing
// from that listing. This does so every time, on any disk: whoever lists the
// folder of `beingReplaced` has it replaced meanwhile and doesn't see it, in
// every other listing or, with `always`, in all of them.
namespace listing {
std::string beingReplaced;   // the whole path; empty: list as usual
bool always = false;
std::atomic<int> listings;   // of its folder, so far
}

extern "C" dirent *readdir(DIR *dir) {
    static const auto next = reinterpret_cast<dirent *(*)(DIR *)>(dlsym(RTLD_NEXT, "readdir"));
    static thread_local bool met = false;
    for (;;) {
        dirent *entry = next(dir);
        if (!entry && met) {
            met = false;
            ++listing::listings;
        }
        if (!entry || listing::beingReplaced.empty())
            return entry;
        const std::filesystem::path file(listing::beingReplaced);
        if (file.filename() != entry->d_name)
            return entry;
        if (!met && (listing::always || listing::listings % 2 == 0)) {
            const std::string aside = file.parent_path().parent_path() / "aside";
            std::filesystem::copy_file(file, aside, std::filesystem::copy_options::overwrite_existing);
            std::filesystem::rename(aside, file);
        }
        met = true;
        if (!listing::always && listing::listings % 2)
            return entry;
    }
}

namespace {

QStringList L(const char *text) { return QString::fromUtf8(text).split('\n'); }

const char *sanneFile =
    "---\n"
    "id: p-7f3k\n"
    "name: Sanne Bakker\n"
    "kind: client\n"
    "org: o-acme\n"
    "aliases:\n"
    "  - Sanne\n"
    "emails:\n"
    "  - sanne@acme.example\n"
    "rhythm: 3w\n"
    "how_we_met: Omarchy meetup, Utrecht, Oct 2026\n"
    "---\n"
    "\n"
    "## Next\n"
    "- [ ] 2027-01-10 Send quote for 40 seats [via:: said 2026-12-14 09:12] ^k-81\n"
    "\n"
    "## Facts\n"
    "- Wants: quote for 40 seats [via:: said 2026-12-14 09:12] ^k-82\n"
    "\n"
    "## Timeline\n"
    "- 2026-12-14 coffee: Wants a quote for 40 seats before 10 Jan. [via:: said 2026-12-14 09:12] ^k-80\n"
    "- 2026-11-02 mail in: Asked about pricing. [via:: email <CA+x12@acme.example>] ^k-41\n"
    "\n"
    "## Notes\n"
    "Kin and agents never write below this heading.\n";

// The lines of `after` that aren't in `before`, and the ones of `before` that
// aren't in `after`, by longest common subsequence.
QPair<QStringList, QStringList> diff(const QStringList &before, const QStringList &after) {
    const int n = before.size(), m = after.size();
    QVector<QVector<int>> lcs(n + 1, QVector<int>(m + 1));
    for (int i = n - 1; i >= 0; --i)
        for (int j = m - 1; j >= 0; --j)
            lcs[i][j] = before[i] == after[j] ? lcs[i + 1][j + 1] + 1 : qMax(lcs[i + 1][j], lcs[i][j + 1]);
    QStringList added, removed;
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (before[i] == after[j]) { ++i; ++j; }
        else if (lcs[i + 1][j] >= lcs[i][j + 1]) removed << before[i++];
        else added << after[j++];
    }
    while (i < n) removed << before[i++];
    while (j < m) added << after[j++];
    return {added, removed};
}

const QString saidVia = "said 2026-12-14 09:12";

// Writes a file under `folder`, making its folder first.
void put(const QString &folder, const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(folder + '/' + path).absolutePath());
    QFile file(folder + '/' + path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
}

// A person file with the given front matter lines and body.
QByteArray person(const QString &frontMatter, const QString &body = {}) {
    return ("---\n" + frontMatter + "\n---\n\n" + body).toUtf8();
}

QStringList namesOf(const QVector<Candidate> &candidates) {
    QStringList out;
    for (const Candidate &c : candidates)
        out << c.record->name;
    out.sort();
    return out;
}

// Sanne before the coffee in the design's example: one older mail, one fact.
const char *sanneBefore =
    "---\n"
    "id: p-7f3k\n"
    "name: Sanne Bakker\n"
    "kind: client\n"
    "org: o-acme\n"
    "emails:\n"
    "  - sanne@acme.example\n"
    "rhythm: 3w\n"
    "---\n"
    "\n"
    "## Next\n"
    "\n"
    "## Facts\n"
    "- Wants: about 25 seats [via:: email <CA+x12@acme.example>] ^k-42\n"
    "\n"
    "## Timeline\n"
    "- 2026-11-02 mail in: Asked about pricing. [via:: email <CA+x12@acme.example>] ^k-41\n"
    "\n"
    "## Notes\n"
    "Prefers mornings.\n";

const QDate kToday(2026, 12, 14);

// A folder with Sanne (Acme), Jan Smit and Jan de Vries, and a writer on it.
struct Board {
    QTemporaryDir dir, locks;
    std::unique_ptr<Writer> writer;
    Board() {
        put(dir.path(), "people/sanne-bakker.md", sanneBefore);
        put(dir.path(), "orgs/acme.md", person("id: o-acme\nname: Acme"));
        put(dir.path(), "people/jan-smit.md", person("id: p-j4n5\nname: Jan Smit", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        put(dir.path(), "people/jan-de-vries.md", person("id: p-jdv1\nname: Jan de Vries"));
        writer = std::make_unique<Writer>(dir.path(), "test", locks.path());
    }
    Writer &w() { return *writer; }
    QString read(const QString &path) const {
        QFile f(dir.path() + '/' + path);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
    QStringList journalLines() const {
        QFile f(dir.path() + "/.kin/changes-test.jsonl");
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts) : QStringList();
    }
    QStringList peopleFiles() const { return QDir(dir.path() + "/people").entryList(QDir::Files, QDir::Name); }
};

QJsonObject specPayload() {
    return QJsonDocument::fromJson(R"({
        "who": "Sanne",
        "entry": {"type": "coffee", "text": "Wants a quote for 40 seats before 10 Jan."},
        "followups": [{"due": "2027-01-10", "text": "Send quote for 40 seats"}],
        "facts": [{"key": "Wants", "value": "quote for 40 seats"}],
        "source": {"kind": "said", "quote": "Coffee with Sanne, she wants a quote for 40 seats", "at": "2026-12-14T09:12:00"}
    })").object();
}

const Source said{"said", "", "", "", "2026-12-14T09:12:00"};

} // namespace

class FrontMatterTests : public QObject {
    Q_OBJECT
private slots:
    void readsBothListStyles() {
        const auto flow = readFrontMatter(L("---\nemails: [a@x.example, \"b@x.example\"]\n---"));
        QCOMPARE(flow.list("emails"), QStringList({"a@x.example", "b@x.example"}));
        const auto block = readFrontMatter(L("---\nemails:\n  - a@x.example\n  - \"b@x.example\"\n---"));
        QCOMPARE(block.list("emails"), QStringList({"a@x.example", "b@x.example"}));
        QCOMPARE(block.spans.value("emails"), qMakePair(1, 3));
    }

    void readsDatesAsStrings() {
        QCOMPARE(readFrontMatter(L("---\nhow_we_met: 2026-10-12\n---")).scalar("how_we_met"), QString("2026-10-12"));
        QCOMPARE(readFrontMatter(L("---\nhow_we_met: \"2026-10-12\"\n---")).scalar("how_we_met"), QString("2026-10-12"));
    }

    void toleratesOddLines() {
        const auto fm = readFrontMatter(L("\xEF\xBB\xBF---\n# a comment\nid: p-7f3k\nnickname:\n"
                                          "\tname: Tab Indented\nnotes: |\n  line one\n  line two\n"
                                          "address:\n  street: Kade 1\n  city: Utrecht\n"
                                          "favourite: blue  # a trailing comment\n"
                                          "this line has no colon\nkind: client\n---\nbody"));
        QVERIFY(fm.present);
        QCOMPARE(fm.scalar("id"), QString("p-7f3k"));
        QCOMPARE(fm.scalar("kind"), QString("client"));
        QCOMPARE(fm.scalar("favourite"), QString("blue"));
        QCOMPARE(fm.scalar("nickname"), QString());
        QCOMPARE(fm.scalar("notes"), QString("line one\nline two"));
        QCOMPARE(fm.problems.size(), 1);
        QVERIFY(fm.problems.first().startsWith("line 13:"));
    }

    void unterminatedBlock() {
        const auto fm = readFrontMatter(L("---\nid: p-1\nname: Never Closed\n\n## Next"));
        QVERIFY(!fm.present);
        QCOMPARE(fm.problems, QStringList({"front matter never closes"}));
    }

    void setScalarChangesOneLine() {
        const QStringList before = L("---\nid: p-1\nrhythm: 3w\nname: A\n---\nbody");
        QStringList after = setScalar(before, "rhythm", "1m");
        QCOMPARE(after, L("---\nid: p-1\nrhythm: 1m\nname: A\n---\nbody"));
        after = setScalar(L("---\nid: p-1\n---\nbody"), "rhythm", "1m");
        QCOMPARE(after, L("---\nid: p-1\nrhythm: 1m\n---\nbody"));
        after = setScalar(L("## Notes"), "id", "p-2");
        QCOMPARE(after, L("---\nid: p-2\n---\n## Notes"));
    }

    void setListRewritesFlowAsBlock() {
        const QStringList before = L("---\nid: p-1\naliases: [Sanne]\nkind: client\n---\nbody");
        const QStringList after = setList(before, "aliases", {"Sanne", "S. Bakker"});
        QCOMPARE(after, L("---\nid: p-1\naliases:\n  - Sanne\n  - S. Bakker\nkind: client\n---\nbody"));
        QCOMPARE(removeKey(after, "aliases"), L("---\nid: p-1\nkind: client\n---\nbody"));
    }

    void quotesOnlyWhenNeeded() {
        QCOMPARE(yamlValue("Omarchy meetup, Utrecht"), QString("Omarchy meetup, Utrecht"));
        QCOMPARE(yamlValue("a: b"), QString("\"a: b\""));
        QCOMPARE(yamlValue("#tag"), QString("\"#tag\""));
        QCOMPARE(yamlValue(""), QString("\"\""));
        QCOMPARE(yamlValue("say \"hi\""), QString("say \"hi\""));
        QCOMPARE(yamlValue("\"quoted\" start"), QString("\"\\\"quoted\\\" start\""));
        QCOMPARE(yamlValue("2026-10-12"), QString("2026-10-12"));
    }
};

class PersonFileTests : public QObject {
    Q_OBJECT
private slots:
    void specSampleParses() {
        const PersonText p(QString::fromUtf8(sanneFile));
        QCOMPARE(p.frontMatter().scalar("name"), QString("Sanne Bakker"));
        QCOMPARE(p.next().size(), 1);
        QCOMPARE(p.next()[0].due, QDate(2027, 1, 10));
        QCOMPARE(p.next()[0].text, QString("Send quote for 40 seats"));
        QCOMPARE(p.next()[0].via.kind, QString("said"));
        QCOMPARE(p.next()[0].via.detail, QString("2026-12-14 09:12"));
        QCOMPARE(p.next()[0].id, QString("k-81"));
        QCOMPARE(p.timeline().size(), 2);
        QCOMPARE(p.timeline()[0].type, QString("coffee"));
        QCOMPARE(p.timeline()[1].type, QString("mail in"));
        QCOMPARE(p.timeline()[1].text, QString("Asked about pricing."));
        QCOMPARE(p.timeline()[1].via.detail, QString("<CA+x12@acme.example>"));
        QCOMPARE(p.facts()[0].key, QString("Wants"));
        QCOMPARE(p.facts()[0].value, QString("quote for 40 seats"));
        QVERIFY(p.notes().startsWith("Kin and agents"));
        QCOMPARE(p.text(), QString::fromUtf8(sanneFile));
    }

    void writeChangesOnlyItsLines() {
        const QStringList before = PersonText(QString::fromUtf8(sanneFile)).lines();
        {
            PersonText p(QString::fromUtf8(sanneFile));
            const Edit e = p.addTask(QDate(2026, 12, 20), "Book the venue", saidVia);
            const auto [added, removed] = diff(before, p.lines());
            QCOMPARE(added, QStringList({e.after}));
            QVERIFY(removed.isEmpty());
            QCOMPARE(p.next()[0].text, QString("Book the venue"));   // ordered by due date
        }
        {
            PersonText p(QString::fromUtf8(sanneFile));
            const Edit e = p.addEntry(QDate(2026, 12, 14), "call", "Talked dates", saidVia);
            QCOMPARE(diff(before, p.lines()).first, QStringList({e.after}));
            QCOMPARE(p.timeline()[0].text, QString("Talked dates"));   // same date: on top
            const Edit older = p.addEntry(QDate(2026, 12, 1), "note", "", saidVia);
            QCOMPARE(p.timeline()[2].id, older.line);
            QVERIFY(older.after.startsWith("- 2026-12-01 note [via:: "));
        }
        {
            PersonText p(QString::fromUtf8(sanneFile));
            const Edit e = p.setFact("Seats", "40", saidVia, QDate(2026, 12, 14));
            QCOMPARE(diff(before, p.lines()).first, QStringList({e.after}));
            QCOMPARE(p.facts()[1].key, QString("Seats"));
        }
        {
            PersonText p(QString::fromUtf8(sanneFile));
            const Edit e = p.setKey("rhythm", "1m");
            QCOMPARE(e.before, QString("rhythm: 3w"));
            const auto [added, removed] = diff(before, p.lines());
            QCOMPARE(added, QStringList({"rhythm: 1m"}));
            QCOMPARE(removed, QStringList({"rhythm: 3w"}));
        }
    }

    void factHistory() {
        PersonText p("## Facts\n- Wants: about 25 seats [via:: email <CA+x12@acme.example>] ^k-42\n");
        const Edit e = p.setFact("wants", "quote for 40 seats", saidVia, QDate(2026, 12, 14));
        QCOMPARE(e.after, QString("- Wants: about 25 seats → quote for 40 seats (2026-12-14) [via:: said 2026-12-14 09:12] ^k-42"));
        QCOMPARE(p.facts()[0].value, QString("quote for 40 seats"));
        QCOMPARE(p.facts()[0].earlier, QStringList({"about 25 seats"}));
        QCOMPARE(p.facts()[0].changed, QDate(2026, 12, 14));
        p.setFact("Wants", "60 seats", saidVia, QDate(2026, 12, 20));
        QCOMPARE(p.facts()[0].earlier, QStringList({"about 25 seats", "quote for 40 seats"}));
        QCOMPARE(p.setFact("Wants", "60 seats", saidVia, QDate(2026, 12, 21)).after, p.lines()[1]);
    }

    void neverWritesBelowNotes() {
        PersonText p("## Notes\nmy own list:\n## Next\n- [ ] not Kin's\n");
        p.addTask(QDate(2026, 12, 20), "Call back", saidVia);
        QCOMPARE(p.lines()[0], QString("## Next"));
        QCOMPARE(p.notes(), QString("my own list:\n## Next\n- [ ] not Kin's"));
        QCOMPARE(p.next().size(), 1);
        QCOMPARE(p.lines().filter("## Notes").size(), 1);
    }

    void missingSectionCreated() {
        PersonText p("---\nid: p-1\n---\n\n## Notes\nmine\n");
        p.addEntry(QDate(2026, 12, 14), "coffee", "", saidVia);
        QCOMPARE(p.lines()[4], QString("## Timeline"));
        QVERIFY(p.lines()[5].startsWith("- 2026-12-14 coffee [via:: "));
        QCOMPARE(p.lines()[7], QString("## Notes"));
        p.addTask(QDate(2026, 12, 20), "Call", saidVia);
        QCOMPARE(p.lines()[4], QString("## Next"));
    }

    void handLineGetsId() {
        PersonText p("## Next\n- [ ] 2026-12-20 call the bank\n");
        const Edit e = p.setState(1, 'x');
        QVERIFY(e.after.startsWith("- [x] 2026-12-20 call the bank ^k-"));
        QCOMPARE(p.next()[0].state, QChar('x'));
        QCOMPARE(p.lineOf(e.line), 1);
        p.setDue(1, QDate(2026, 12, 21));
        QCOMPARE(p.next()[0].due, QDate(2026, 12, 21));
        QCOMPARE(p.next()[0].text, QString("call the bank"));
    }

    void markupInTextIsDefused() {
        PersonText p(QString::fromUtf8(sanneFile));
        const Edit e = p.addTask(QDate(2026, 12, 20), "a\n## Notes\n- [ ] x [via:: fake] ^k-1", saidVia);
        QVERIFY(!e.after.contains('\n'));
        QCOMPARE(e.after.count("[via::"), 1);
        QVERIFY(e.after.contains("[via:: said 2026-12-14 09:12] ^k-"));
        QVERIFY(!e.after.endsWith("^k-1"));
        QCOMPARE(p.lines().filter(QRegularExpression("^## Notes$")).size(), 1);
        QCOMPARE(cleanText("  spaced\tout  ^k-9 ^k-8"), QString("spaced out"));
        QCOMPARE(cleanText(QString(600, 'a')).size(), 500);
        QVERIFY(!cleanText("x [via[via::a]::b] y").contains("[via::", Qt::CaseInsensitive));
        QVERIFY(!cleanText("x [VIA[via::a]::[via::c]b] y").contains("[via::", Qt::CaseInsensitive));
    }

    void crlfKept() {
        PersonText p("## Next\r\n- [ ] 2026-12-20 one ^k-1\r\n");
        p.addTask(QDate(2026, 12, 21), "two", saidVia);
        QVERIFY(p.text().endsWith("\r\n"));
        QCOMPARE(p.text().count("\r\n"), 3);
        QVERIFY(!p.text().contains(QRegularExpression("[^\r]\n")));
    }

    void idsUniqueInFile() {
        QSet<QString> taken;
        for (int i = 0; i < 2000; ++i)
            taken << newId("k-", taken);
        QCOMPARE(taken.size(), 2000);
        QVERIFY(newId("p-", {}).startsWith("p-"));
        QCOMPARE(newId("k-", {}).size(), 6);
    }

    void viaFromSources() {
        const QDateTime at(QDate(2026, 12, 14), QTime(9, 12));
        QCOMPARE(viaText({"said", "x", {}, {}, {}}, at), QString("said 2026-12-14 09:12"));
        QCOMPARE(viaText({"email", "x", "CA+x12@acme.example", {}, {}}, at), QString("email <CA+x12@acme.example>"));
        QCOMPARE(viaText({"typed", "x", {}, {}, "2026-12-14T08:58:00+01:00"}, at), QString("typed 2026-12-14 08:58"));
        QCOMPARE(viaText({"github", "x", "https://github.example/a/b/pull/212]", {}, {}}, at), QString("github https://github.example/a/b/pull/212)"));
    }
};

class DatesTests : public QObject {
    Q_OBJECT
private slots:
    void parseWhen() {
        const QDate t(2026, 12, 14);
        QCOMPARE(::parseWhen("fri", t), std::optional(QDate(2026, 12, 18)));
        QCOMPARE(::parseWhen("monday", t), std::optional(QDate(2026, 12, 21)));
        QCOMPARE(::parseWhen("tomorrow", t), std::optional(QDate(2026, 12, 15)));
        QCOMPARE(::parseWhen("next week", t), std::optional(QDate(2026, 12, 21)));
        QCOMPARE(::parseWhen("in 3 days", t), std::optional(QDate(2026, 12, 17)));
        QCOMPARE(::parseWhen("in 2 weeks", t), std::optional(QDate(2026, 12, 28)));
        QCOMPARE(::parseWhen("10 jan", t), std::optional(QDate(2027, 1, 10)));
        QCOMPARE(::parseWhen("Jan 10", t), std::optional(QDate(2027, 1, 10)));
        QCOMPARE(::parseWhen("10 January 2027", t), std::optional(QDate(2027, 1, 10)));
        QCOMPARE(::parseWhen("14 dec", t), std::optional(QDate(2026, 12, 14)));
        QCOMPARE(::parseWhen("13 dec", t), std::optional(QDate(2027, 12, 13)));
        QCOMPARE(::parseWhen("29 feb", t), std::optional(QDate(2028, 2, 29)));
        QCOMPARE(::parseWhen("31 dec", t), std::optional(QDate(2026, 12, 31)));
        QCOMPARE(::parseWhen("2027-01-10", t), std::optional(QDate(2027, 1, 10)));
        QCOMPARE(::parseWhen("someday", t), std::nullopt);
        QCOMPARE(::parseWhen("31 feb", t), std::nullopt);
    }

    void parsePast() {
        const QDate t(2026, 12, 14);
        QCOMPARE(::parsePast("yesterday", t), std::optional(QDate(2026, 12, 13)));
        QCOMPARE(::parsePast("wed", t), std::optional(QDate(2026, 12, 9)));
        QCOMPARE(::parsePast("monday", t), std::optional(QDate(2026, 12, 7)));
        QCOMPARE(::parsePast("15 dec", t), std::optional(QDate(2025, 12, 15)));
        QCOMPARE(::parsePast("3 days ago", t), std::optional(QDate(2026, 12, 11)));
    }

    void rhythmDue() {
        QCOMPARE(::rhythmDue("3w", QDate(2026, 10, 26)), QDate(2026, 11, 16));
        QCOMPARE(::rhythmDue("1m", QDate(2026, 11, 9)), QDate(2026, 12, 9));
        QCOMPARE(::rhythmDue("monthly", QDate(2026, 11, 9)), QDate(2026, 12, 9));
        QCOMPARE(::rhythmDue("every 3 weeks", QDate(2026, 10, 26)), QDate(2026, 11, 16));
        QCOMPARE(::rhythmDue("quarterly", QDate(2026, 11, 30)), QDate(2027, 2, 28));
        QVERIFY(!::rhythmDue("soon", QDate(2026, 11, 9)).isValid());
        QCOMPARE(rhythmWords("3w"), QString("every 3 weeks"));
        QCOMPARE(rhythmWords("monthly"), QString("monthly"));
        QCOMPARE(rhythmWords("1m"), QString("every month"));
    }

    void inWordsIsEnglish() {
        const QLocale saved;
        QLocale::setDefault(QLocale("da"));
        QCOMPARE(inWords(QDate(2027, 1, 10)), QString("Sun 10 Jan 2027"));
        QLocale::setDefault(saved);
    }

    void todayFromEnvironment() {
        qputenv("KIN_TODAY", "2026-12-14");
        QCOMPARE(::today(), QDate(2026, 12, 14));
        qunsetenv("KIN_TODAY");
        QCOMPARE(::today(), QDate::currentDate());
    }
};

class VaultTests : public QObject {
    Q_OBJECT
private slots:
    void oneBadFileNeverStopsTheIndex() {
        Vault v(KIN_FIXTURES "/odd");
        v.refresh();
        QStringList ids;
        for (const Record &r : v.records())
            ids << r.id;
        ids.sort();
        QCOMPARE(ids, QStringList({"o-acme", "p-7f3k", "p-j4n5"}));
        QCOMPARE(v.byId("p-7f3k")->name, QString("Sanne Bakker"));
        QStringList files;
        for (const Problem &p : v.problems())
            files << p.file;
        files.sort();
        QCOMPARE(files, QStringList({"people/empty.md", "people/junk.md", "people/latin1.md", "people/open.md",
                                     "people/sanne-bakker.sync-conflict-20261214-101500-QWERTY1.md", "people/sanne-twin.md"}));
        for (const Problem &p : v.problems())
            QVERIFY2(!p.message.isEmpty(), qPrintable(p.file));
        QCOMPARE(v.orgOf(*v.byId("p-7f3k"))->name, QString("Acme"));
    }

    void obsidianRewriteReadsTheSame() {
        QTemporaryDir a, b;
        put(a.path(), "people/tomas.md", person("id: p-t0ma\nname: \"Tomás Ferreira\"\naliases: [Tom, \"T. Ferreira\"]\n"
                                                 "emails: [\"tomas@fernhill.example\"]\nrhythm: \"3w\"\nrhythm_paused_until: \"2027-01-05\""));
        put(b.path(), "people/tomas.md", person("id: p-t0ma\nname: Tomás Ferreira\naliases:\n  - Tom\n  - T. Ferreira\n"
                                                 "emails:\n  - tomas@fernhill.example\nrhythm: 3w\nrhythm_paused_until: 2027-01-05"));
        Vault va(a.path()), vb(b.path());
        va.refresh();
        vb.refresh();
        const Record &x = va.records().at(0), &y = vb.records().at(0);
        QCOMPARE(x.name, y.name);
        QCOMPARE(x.aliases, y.aliases);
        QCOMPARE(x.aliases, QStringList({"Tom", "T. Ferreira"}));
        QCOMPARE(x.emails, y.emails);
        QCOMPARE(x.rhythm, y.rhythm);
        QCOMPARE(x.pausedUntil, QDate(2027, 1, 5));
        QCOMPARE(x.pausedUntil, y.pausedUntil);
        QVERIFY(va.problems().isEmpty());
        QVERIFY(vb.problems().isEmpty());
    }

    void refreshPicksUpEdits() {
        QTemporaryDir dir;
        put(dir.path(), "people/jan.md", person("id: p-j4n5\nname: Jan Smit"));
        Vault v(dir.path());
        v.refresh();
        QCOMPARE(v.byId("p-j4n5")->name, QString("Jan Smit"));
        put(dir.path(), "people/jan.md", person("id: p-j4n5\nname: Jan Smit-Visser"));
        put(dir.path(), "people/ada.md", person("id: p-ad4a\nname: Ada Mol"));
        v.refresh();
        QCOMPARE(v.byId("p-j4n5")->name, QString("Jan Smit-Visser"));
        QVERIFY(v.byId("p-ad4a"));
        QFile::remove(dir.path() + "/people/ada.md");
        v.refresh();
        QVERIFY(!v.byId("p-ad4a"));
        QCOMPARE(v.records().size(), 1);
    }

    void indexRebuildsFromFiles() {
        QTemporaryDir dir;
        for (int i = 0; i < 30; ++i)
            put(dir.path(), QString("people/p%1.md").arg(i), person(QString("id: p-%1\nname: Person %1").arg(i, 4, 10, QChar('0'))));
        Vault a(dir.path()), b(dir.path());
        a.refresh();
        b.refresh();
        QCOMPARE(a.records().size(), 30);
        QCOMPARE(a.records().size(), b.records().size());
        for (int i = 0; i < a.records().size(); ++i) {
            QCOMPARE(a.records()[i].id, b.records()[i].id);
            QCOMPARE(a.records()[i].name, b.records()[i].name);
        }
    }

    void resolveRules() {
        QTemporaryDir dir;
        const QString f = dir.path();
        put(f, "orgs/acme.md", person("id: o-acme\nname: Acme"));
        put(f, "orgs/fernhill-studio.md", person("id: o-fernhill-studio\nname: Fernhill Studio"));
        put(f, "people/sanne-bakker.md", person("id: p-s4nn\nname: Sanne Bakker\norg: \"[[Acme]]\"\nemails: [sanne@acme.example]\nphones: [\"+31 6 1234 5678\"]"));
        put(f, "people/jan-de-vries.md", person("id: p-jdv1\nname: Jan de Vries\norg: o-fernhill-studio"));
        put(f, "people/jan-smit.md", person("id: p-j4n5\nname: Jan Smit"));
        put(f, "people/mehmet-yildiz.md", person("id: p-m3hm\nname: Mehmet Yıldız"));
        put(f, "people/tomas-ferreira.md", person("id: p-t0ma\nname: Tomás Ferreira"));
        put(f, "people/lotte-jansen.md", person("id: p-l0tt\nname: Lotte Jansen\norg: o-fernhill-studio"));
        Vault v(f);
        v.refresh();
        auto found = [&](const QString &who, const QString &name, const QString &why = {}) {
            const Resolution r = v.resolve(who);
            QVERIFY2(r.kind == Resolution::Found, qPrintable(who));
            QCOMPARE(r.record->name, name);
            if (!why.isEmpty())
                QCOMPARE(r.why, why);
        };
        found("p-s4nn", "Sanne Bakker", "id");
        found("sanne@ACME.example", "Sanne Bakker", "email");
        found("0031612345678", "Sanne Bakker", "phone");
        found("06 1234 5678", "Sanne Bakker", "phone");
        found("Sanne from Acme", "Sanne Bakker");
        found("Jan from Fernhill", "Jan de Vries");
        found("Jan (Fernhill Studio)", "Jan de Vries");
        found("Mehmet Yildiz", "Mehmet Yıldız");
        found("Ferreira Tomás", "Tomás Ferreira");
        found("tomas ferreira", "Tomás Ferreira");
        found("Acme", "Acme");

        const Resolution jan = v.resolve("Jan");
        QCOMPARE(jan.kind, Resolution::Unsure);
        // A whole first name wins over the start of a surname: not Lotte Jansen.
        QCOMPARE(namesOf(jan.candidates), QStringList({"Jan Smit", "Jan de Vries"}));
        QCOMPARE(jan.candidates[0].why, QString("first name"));
        // A half-typed name still finds someone when no word matches whole.
        found("Sann", "Sanne Bakker", "start of a name");
        const Resolution about = v.resolve("Jan", "p-j4n5");
        QCOMPARE(about.kind, Resolution::Found);
        QCOMPARE(about.record->name, QString("Jan Smit"));

        const Resolution typo = v.resolve("Sane Bakker");
        QCOMPARE(typo.kind, Resolution::Unsure);
        QCOMPARE(namesOf(typo.candidates), QStringList({"Sanne Bakker"}));
        QCOMPARE(typo.candidates[0].why, QString("similar"));
        QCOMPARE(v.resolve("Sane Bakker", "p-s4nn").kind, Resolution::Unsure);   // a typo is never taken on trust

        QCOMPARE(v.resolve("Ingrid").kind, Resolution::None);
        QCOMPARE(v.resolve("nobody@acme.example").kind, Resolution::None);
        QCOMPARE(v.resolve("+31 6 9999 0000").kind, Resolution::None);
        QCOMPARE(v.resolve("").kind, Resolution::None);

        QCOMPARE(namesOf(v.similar("Sanne Baker")), QStringList({"Sanne Bakker"}));
        QCOMPARE(namesOf(v.similar("Someone Else", {"SANNE@acme.example"})), QStringList({"Sanne Bakker"}));
        QVERIFY(v.similar("Ingrid Holm").isEmpty());
    }

    void foldAndSlug() {
        QCOMPARE(Vault::fold("Tomás Ferreira"), Vault::fold("ferreira, TOMAS"));
        QCOMPARE(Vault::fold("Mehmet Yıldız"), QString("mehmet yildiz"));
        QCOMPARE(Vault::fold("Søren Ærø"), QString("aero soren"));
        QCOMPARE(Vault::fold("Straße Łukasz Đorđe"), QString("dorde lukasz strasse"));
        QCOMPARE(Vault::fold(QString("ZOË Café — Jose") + QChar(0x0301) + " ¶ Ålborg"), QString("alborg cafe jose zoe"));
        QCOMPARE(Vault::slug("Tomás Ferreira"), QString("tomas-ferreira"));
        QCOMPARE(Vault::slug("李小龍"), QString("someone"));
    }

    void owedOldestFirst() {
        QTemporaryDir dir;
        put(dir.path(), "people/a.md", person("id: p-aaaa\nname: Ada Mol",
            "## Next\n- [ ] 2026-12-11 third\n- [ ] 2026-12-14 sixth\n- [x] 2026-12-08 done\n- [ ] 2026-12-20 later\n- [ ] 2026-12-09 first\n"));
        put(dir.path(), "people/b.md", person("id: p-bbbb\nname: Bo Lind",
            "## Next\n- [ ] 2026-12-12 fourth\n- [-] 2026-12-07 dropped\n- [ ] 2026-12-10 second\n- [ ] 2026-12-13 fifth\n"));
        Vault v(dir.path());
        v.refresh();
        const auto owed = v.owed(QDate(2026, 12, 14));
        QStringList texts;
        QList<int> late;
        for (const Owed &o : owed) {
            texts << o.task.text;
            late << o.lateDays;
        }
        QCOMPARE(texts, QStringList({"first", "second", "third", "fourth", "fifth", "sixth"}));
        QCOMPARE(late, QList<int>({5, 4, 3, 2, 1, 0}));
        QCOMPARE(owed[1].person->name, QString("Bo Lind"));
    }

    void quietCappedAtFive() {
        QTemporaryDir dir;
        for (int i = 1; i <= 7; ++i) {
            QString body = QString("## Timeline\n- 2026-11-0%1 call: talked\n").arg(i);
            if (i == 1)
                body += "- 2026-12-01 mail in: a newer mail\n- 2026-11-20 mail in: an older mail\n";
            put(dir.path(), QString("people/q%1.md").arg(i), person(QString("id: p-q%1\nname: Quiet %1\nrhythm: 2w").arg(i), body));
        }
        put(dir.path(), "people/paused.md", person("id: p-paus\nname: Paused Person\nrhythm: 2w\nrhythm_paused_until: 2027-01-01",
                                                   "## Timeline\n- 2026-10-01 call: talked\n"));
        put(dir.path(), "people/free.md", person("id: p-free\nname: No Rhythm", "## Timeline\n- 2026-10-01 call: talked\n"));
        put(dir.path(), "people/none.md", person("id: p-none\nname: No Entries\nrhythm: 2w"));
        put(dir.path(), "people/recent.md", person("id: p-rcnt\nname: Recent Call\nrhythm: 2w", "## Timeline\n- 2026-12-10 call: talked\n"));
        put(dir.path(), "people/mailonly.md", person("id: p-mail\nname: Mail Only\nrhythm: 2w",
                                                     "## Timeline\n- 2026-12-01 mail in: hello\n- 2026-11-03 mail in: first contact\n"));
        Vault v(dir.path());
        v.refresh();
        const auto quiet = v.quiet(QDate(2026, 12, 14));
        QStringList names;
        for (const Quiet &q : quiet)
            names << q.person->name;
        // Quiet 1 is 29 days past (1 Nov + 2 weeks); Mail Only counts from its first entry, 3 Nov.
        QCOMPARE(names, QStringList({"Quiet 1", "Quiet 2", "Mail Only", "Quiet 3", "Quiet 4"}));
        QCOMPARE(quiet[0].daysPast, 29);
        QCOMPARE(quiet[0].daysSince, 43);
        QCOMPARE(quiet[0].last.date, QDate(2026, 11, 1));
        QVERIFY(quiet[0].newerMail);
        QCOMPARE(quiet[0].newerMail->date, QDate(2026, 12, 1));
        QVERIFY(!quiet[1].newerMail);
        QCOMPARE(v.quiet(QDate(2026, 12, 14), -1).size(), 8);
    }

    void searchFindsFoldedText() {
        QTemporaryDir dir;
        put(dir.path(), "people/tomas.md", person("id: p-t0ma\nname: Tomás Ferreira", "## Facts\n- Team: twelve designers\n"));
        put(dir.path(), "people/ada.md", person("id: p-ad4a\nname: Ada Mol", "## Notes\nLoves sailing.\n"));
        Vault v(dir.path());
        v.refresh();
        QCOMPARE(v.search("tomas").size(), 1);
        QCOMPARE(v.search("DESIGNERS").at(0).record->name, QString("Tomás Ferreira"));
        QCOMPARE(v.search("sailing").at(0).line, QString("Loves sailing."));
        QVERIFY(v.search("nothing like it").isEmpty());
    }

    void loadsAThousandPeopleFast() {
        QTemporaryDir dir;
        for (int i = 0; i < 1000; ++i) {
            QString body = "## Next\n- [ ] 2027-01-10 Send the quote ^k-a1\n## Facts\n- Team: twelve ^k-a2\n## Timeline\n";
            for (int j = 0; j < 8; ++j)
                body += QString("- 2026-11-%1 call: talked about the plan ^k-b%2\n").arg(10 + j).arg(j);
            put(dir.path(), QString("people/person-%1.md").arg(i),
                person(QString("id: p-%1\nname: Person Number %1\nrhythm: 3w\nemails: [p%1@acme.example]").arg(i), body));
        }
        Vault v(dir.path());
        QElapsedTimer t;
        t.start();
        v.refresh();
        const qint64 first = t.elapsed();
        t.restart();
        v.refresh();
        const qint64 again = t.elapsed();
        qInfo("1,000 people: first refresh %lld ms, unchanged refresh %lld ms", first, again);
        QCOMPARE(v.records().size(), 1000);
        QVERIFY2(first < 500, qPrintable(QString::number(first)));
        QVERIFY2(again < 20, qPrintable(QString::number(again)));
    }
};

class WriterTests : public QObject {
    Q_OBJECT
private slots:
    void journalLineShape() {
        Board b;
        const Result r = b.w().addFollowup("Sanne", QDate(2027, 1, 10), "Send quote for 40 seats", said, false, Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        const QJsonObject j = QJsonDocument::fromJson(b.journalLines().last().toUtf8()).object();
        QVERIFY(j["id"].toString().startsWith("c-"));
        QCOMPARE(j["id"].toString(), r.change);
        QVERIFY(QRegularExpression("^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d([+-]\\d\\d:\\d\\d|Z)$").match(j["at"].toString()).hasMatch());
        QCOMPARE(j["host"].toString(), QString("test"));
        QCOMPARE(j["actor"].toString(), QString("cli"));
        QCOMPARE(j["op"].toString(), QString("add_followup"));
        QCOMPARE(j["status"].toString(), QString("applied"));
        QCOMPARE(j["source"].toObject()["kind"].toString(), QString("said"));
        const QJsonObject e = j["edits"].toArray().at(0).toObject();
        QCOMPARE(e["file"].toString(), QString("people/sanne-bakker.md"));
        QCOMPARE(e["subject"].toString(), QString("p-7f3k"));
        QVERIFY(e["line"].toString().startsWith("k-"));
        QCOMPARE(e["kind"].toString(), QString("followup"));
        QCOMPARE(e["before"].toString(), QString());
        QVERIFY(b.read("people/sanne-bakker.md").contains(e["after"].toString() + "\n"));
        QCOMPARE(e["after"].toString(), "- [ ] 2027-01-10 Send quote for 40 seats [via:: said 2026-12-14 09:12] ^" + e["line"].toString());
    }

    void pastDueRefused() {
        Board b;
        const QString before = b.read("people/sanne-bakker.md");
        const Result r = b.w().addFollowup("Sanne", QDate(2026, 12, 13), "Call back", said, false, Actor{}, kToday);
        QCOMPARE(r.status, QString("refused"));
        QCOMPARE(r.reason, QString("Follow-up not saved: Sun 13 Dec 2026 is in the past."));
        QCOMPARE(b.read("people/sanne-bakker.md"), before);
        QCOMPARE(QJsonDocument::fromJson(b.journalLines().last().toUtf8()).object()["status"].toString(), QString("refused"));
        QCOMPARE(b.w().addFollowup("Sanne", QDate(2026, 12, 13), "Call back", said, true, Actor{}, kToday).status, QString("applied"));
    }

    void echoInWords() {
        Board b;
        const Result r = b.w().addFollowup("Sanne", QDate(2027, 1, 10), "Send quote", said, false, Actor{}, kToday);
        QVERIFY2(r.echo.contains("Sun 10 Jan 2027"), qPrintable(r.echo));
    }

    void createPersonSimilarGoesPending() {
        Board b;
        const QJsonObject jan{{"name", "Jan Smith"}};
        const Result first = b.w().createPerson(jan, false, said, Actor{});
        QCOMPARE(first.status, QString("pending"));
        QCOMPARE(first.candidates.size(), 1);
        QCOMPARE(first.candidates[0].toObject()["name"].toString(), QString("Jan Smit"));
        Actor typed;
        typed.interactive = false;
        QCOMPARE(b.w().createPerson(jan, true, said, typed).status, QString("pending"));
        QCOMPARE(b.peopleFiles().size(), 3);
        const Result made = b.w().createPerson(jan, true, said, Actor{});
        QCOMPARE(made.status, QString("applied"));
        const QString text = b.read("people/jan-smith.md");
        QVERIFY(text.contains("name: Jan Smith\n"));
        QVERIFY(text.contains("distinct_from:\n  - p-j4n5\n"));
        QVERIFY(QRegularExpression("^---\nid: p-[a-z0-9]{4}\n").match(text).hasMatch());
        QVERIFY(text.endsWith("## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        // A new org by name gets its own file.
        QCOMPARE(b.w().createPerson({{"name", "Lotte Visser"}, {"org", "Fernhill Studio"}, {"kind", "lead"}}, false, said, Actor{}).status, QString("applied"));
        QVERIFY(b.read("orgs/fernhill-studio.md").contains("id: o-fernhill-studio\n"));
        QVERIFY(b.read("people/lotte-visser.md").contains("org: o-fernhill-studio\n"));
        QCOMPARE(b.w().createPerson({{"name", "Ingrid Holm"}, {"org", "acme"}}, false, said, Actor{}).status, QString("applied"));
        QVERIFY(b.read("people/ingrid-holm.md").contains("org: o-acme\n"));
    }

    void lineGoneRefuses() {
        Board b;
        const Result r = b.w().addFollowup("Sanne", QDate(2027, 1, 10), "Send quote", said, false, Actor{}, kToday);
        const QString line = QJsonDocument::fromJson(b.journalLines().last().toUtf8()).object()["edits"].toArray()[0].toObject()["line"].toString();
        QString text = b.read("people/sanne-bakker.md");
        text.remove(QRegularExpression("- \\[ \\] 2027-01-10 Send quote[^\n]*\n"));
        put(b.dir.path(), "people/sanne-bakker.md", text.toUtf8());
        const Result done = b.w().completeFollowup("Sanne", line, Actor{});
        QCOMPARE(done.status, QString("refused"));
        QCOMPARE(done.reason, QString("that line is gone"));
        QCOMPARE(b.read("people/sanne-bakker.md"), text);
        QVERIFY(r.ok());
    }

    void saveFailureLeavesNothingHalf() {
        Board b;
        const QString before = b.read("people/sanne-bakker.md");
        QFile::setPermissions(b.dir.path() + "/people", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const Result r = b.w().addFollowup("Sanne", QDate(2027, 1, 10), "Send quote", said, false, Actor{}, kToday);
        QFile::setPermissions(b.dir.path() + "/people", QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QCOMPARE(r.status, QString("failed"));
        QVERIFY2(r.reason.contains("people/sanne-bakker.md"), qPrintable(r.reason));
        QCOMPARE(b.read("people/sanne-bakker.md"), before);
        QCOMPARE(QDir(b.dir.path() + "/people").entryList(QDir::Files | QDir::Hidden).size(), 3);
    }

    void snoozeTwice() {
        Board b;
        b.w().addFollowup("Sanne", QDate(2026, 12, 12), "Send quote", said, true, Actor{}, kToday);
        const QString line = b.w().vault().byId("p-7f3k")->next.at(0).id;
        QCOMPARE(b.w().snooze("Sanne", line, Actor{}, kToday).status, QString("applied"));
        b.w().vault().refresh();
        QCOMPARE(b.w().vault().byId("p-7f3k")->next.at(0).due, QDate(2026, 12, 15));
        b.w().snooze("Sanne", line, Actor{}, kToday);
        b.w().vault().refresh();
        QCOMPARE(b.w().vault().byId("p-7f3k")->next.at(0).due, QDate(2026, 12, 21));
    }

    void clearDeckLateOnly() {
        Board b;
        for (int i = 0; i < 5; ++i)
            b.w().addFollowup(i % 2 ? "Sanne" : "Jan Smit", QDate(2026, 12, 9 + i), QString("late %1").arg(i), said, true, Actor{}, kToday);
        b.w().addFollowup("Sanne", kToday, "today one", said, false, Actor{}, kToday);
        b.w().addFollowup("Jan Smit", kToday, "today two", said, false, Actor{}, kToday);
        const Result r = b.w().clearDeck(false, Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(QJsonDocument::fromJson(b.journalLines().last().toUtf8()).object()["edits"].toArray().size(), 5);
        b.w().vault().refresh();
        const auto owed = b.w().vault().owed(kToday);
        QCOMPARE(owed.size(), 2);
        int moved = 0;
        for (const Record &rec : b.w().vault().records())
            for (const Task &t : rec.next)
                moved += t.due == QDate(2026, 12, 21);
        QCOMPARE(moved, 5);
        QCOMPARE(b.w().clearDeck(true, Actor{}, kToday).echo, QString("Nothing is late."));
        Board d;
        d.w().addFollowup("Sanne", QDate(2026, 12, 1), "old", said, true, Actor{}, kToday);
        QCOMPARE(d.w().clearDeck(true, Actor{}, kToday).status, QString("applied"));
        QVERIFY(d.read("people/sanne-bakker.md").contains("- [-] 2026-12-01 old"));
    }
};

class RecordTests : public QObject {
    Q_OBJECT
private slots:
    void appliedSpecPayload() {
        Board b;
        const Result r = b.w().record(specPayload(), Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QVERIFY2(r.echo.startsWith("Coffee with Sanne Bakker, follow-up Sun 10 Jan 2027"), qPrintable(r.echo));
        QVERIFY2(r.echo.endsWith("Wants: quote for 40 seats (was about 25 seats)"), qPrintable(r.echo));
        const PersonText p(b.read("people/sanne-bakker.md"));
        const QStringList lines = p.lines();
        const int timeline = int(lines.indexOf("## Timeline"));
        QVERIFY(QRegularExpression("^- 2026-12-14 coffee: Wants a quote for 40 seats before 10 Jan\\. \\[via:: said 2026-12-14 09:12\\] \\^k-[a-z0-9]{4}$")
                    .match(lines[timeline + 1]).hasMatch());
        QVERIFY(QRegularExpression("^- \\[ \\] 2027-01-10 Send quote for 40 seats \\[via:: said 2026-12-14 09:12\\] \\^k-").match(lines[lines.indexOf("## Next") + 1]).hasMatch());
        QVERIFY(p.text().contains("- Wants: about 25 seats → quote for 40 seats (2026-12-14) [via:: said 2026-12-14 09:12] ^k-42\n"));
        const QJsonObject j = QJsonDocument::fromJson(b.journalLines().last().toUtf8()).object();
        QCOMPARE(j["edits"].toArray().size(), 3);
        QCOMPARE(b.journalLines().size(), 1);
    }

    void alreadyRecorded() {
        Board b;
        QJsonObject payload{{"who", "Sanne"}, {"entry", QJsonObject{{"type", "mail in"}, {"text", "Asked again"}}},
                            {"source", QJsonObject{{"kind", "email"}, {"ref", "<CA+x12@acme.example>"}}}};
        const Result first = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(first.status, QString("applied"));
        const QString after = b.read("people/sanne-bakker.md");
        const Result second = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(second.status, QString("already_recorded"));
        QCOMPARE(second.change, first.change);
        QCOMPARE(b.read("people/sanne-bakker.md"), after);
        payload["who"] = "Jan Smit";
        QCOMPARE(b.w().record(payload, Actor{}, kToday).status, QString("applied"));
    }

    void pendingWhenUnsure() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Jan";
        payload.remove("facts");
        const QString smit = b.read("people/jan-smit.md"), vries = b.read("people/jan-de-vries.md");
        const Result r = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(r.status, QString("pending"));
        QCOMPARE(r.pending, r.change);
        QCOMPARE(r.candidates.size(), 2);
        QCOMPARE(b.read("people/jan-smit.md"), smit);
        QCOMPARE(b.read("people/jan-de-vries.md"), vries);
        QCOMPARE(b.w().journal().waiting().size(), 1);
    }

    void pendingSettledInteractive() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Jan";
        payload.remove("facts");
        const Result r = b.w().record(payload, Actor{}, kToday);
        payload["pending"] = r.pending;
        payload["who"] = "p-j4n5";
        const Result settled = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(settled.status, QString("applied"));
        QVERIFY(b.read("people/jan-smit.md").contains("coffee: Wants a quote"));
        QVERIFY(b.w().journal().waiting().isEmpty());
    }

    void typedCannotSettle() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Jan";
        payload.remove("facts");
        const Result r = b.w().record(payload, Actor{}, kToday);
        payload["pending"] = r.pending;
        payload["who"] = "p-j4n5";
        payload["source"] = QJsonObject{{"kind", "typed"}};
        const Result typed = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(typed.status, QString("refused"));
        QCOMPARE(typed.reason, QString("waiting for you to choose in Kin"));
        Actor window;
        window.interactive = false;
        QCOMPARE(b.w().resolvePending(r.pending, "drop", window, kToday).status, QString("refused"));
        QCOMPARE(b.w().journal().waiting().size(), 1);
    }

    void resolvePendingChoices() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Jan";
        payload.remove("facts");
        const Result r = b.w().record(payload, Actor{}, kToday);
        const Result made = b.w().resolvePending(r.pending, "new", Actor{}, kToday);
        QCOMPARE(made.status, QString("applied"));
        const QString jan = b.read("people/jan.md");
        QVERIFY2(jan.contains("distinct_from:\n  - p-"), qPrintable(jan));
        QVERIFY(jan.contains("p-j4n5") && jan.contains("p-jdv1"));
        QVERIFY(jan.contains("coffee: Wants a quote"));
        QVERIFY(b.w().journal().waiting().isEmpty());

        payload["who"] = "Ja";   // three Jans now
        payload["source"] = QJsonObject{{"kind", "said"}, {"quote", "another one"}};
        const Result again = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(again.candidates.size(), 3);
        QCOMPARE(again.status, QString("pending"));
        const QStringList files = b.peopleFiles();
        QCOMPARE(b.w().resolvePending(again.pending, "drop", Actor{}, kToday).status, QString("applied"));
        QCOMPARE(b.peopleFiles(), files);
        QVERIFY(b.w().journal().waiting().isEmpty());
    }

    void unknownCreatesWhenInteractive() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Ingrid Holm";
        const Result r = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QVERIFY(b.read("people/ingrid-holm.md").contains("coffee: Wants a quote"));
        QVERIFY(r.echo.endsWith("new in Kin"));
    }

    void unknownPendingWhenTyped() {
        Board b;
        QJsonObject payload = specPayload();
        payload["who"] = "Ingrid Holm";
        payload["source"] = QJsonObject{{"kind", "typed"}};
        payload["confirm_new"] = true;
        const Result r = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(r.status, QString("pending"));
        QVERIFY(!QFile::exists(b.dir.path() + "/people/ingrid-holm.md"));
        QCOMPARE(b.w().resolvePending(r.pending, "new", Actor{}, kToday).status, QString("applied"));
        QVERIFY(b.read("people/ingrid-holm.md").contains("[via:: typed "));
    }

    void invalidPartRefusesWhole() {
        Board b;
        QJsonObject payload = specPayload();
        payload["followups"] = QJsonArray{QJsonObject{{"due", "2027-01-10"}, {"text", "good"}}, QJsonObject{{"due", "2026-12-01"}, {"text", "past"}}};
        payload["entry"] = QJsonObject{{"type", "lunch"}, {"text", "x"}};
        const Result r = b.w().record(payload, Actor{}, kToday);
        QCOMPARE(r.status, QString("refused"));
        QCOMPARE(r.reason, QString("Nothing saved: \"lunch\" isn't an entry type; Tue 1 Dec 2026 is in the past."));
        QCOMPARE(b.read("people/sanne-bakker.md"), QString(sanneBefore));
    }

    // A refusal says what wasn't saved and why, in a sentence a person reads.
    void refusalSaysWhatWasntSaved() {
        Board b;
        const QString plain("Fact not saved: \"Reviews: when\" isn't a fact name.");
        QCOMPARE(b.w().setFact("Sanne Bakker", "Reviews: when", "after 10", said, Actor{}, kToday).reason, plain);
        QJsonObject payload{{"who", "Sanne Bakker"}, {"facts", QJsonArray{QJsonObject{{"key", "Reviews: when"}, {"value", "after 10"}}}}};
        QCOMPARE(b.w().record(payload, Actor{}, kToday).reason, plain);
        QCOMPARE(b.read("people/sanne-bakker.md"), QString(sanneBefore));
    }

    void orgFactGoesOnOrg() {
        Board b;
        const Result r = b.w().record({{"who", "Acme"}, {"facts", QJsonArray{QJsonObject{{"key", "Office"}, {"value", "moving in March"}}}}}, Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QVERIFY(b.read("orgs/acme.md").contains("## Facts\n- Office: moving in March [via:: said "));
    }

    void recordUnder100ms() {
        Board b;
        for (int i = 0; i < 300; ++i)
            put(b.dir.path(), QString("people/gen-%1.md").arg(i),
                person(QString("id: p-g%1\nname: Generated Person %1\nrhythm: 3w").arg(i, 3, 10, QChar('0')),
                       "## Next\n- [ ] 2027-01-10 Something ^k-a1\n\n## Facts\n- Team: twelve ^k-a2\n\n## Timeline\n- 2026-11-10 call: talked ^k-a3\n\n## Notes\n"));
        b.w().vault().refresh();
        QElapsedTimer t;
        t.start();
        const Result r = b.w().record(specPayload(), Actor{}, kToday);
        const qint64 ms = t.elapsed();
        qInfo("record() with 300 people: %lld ms", ms);
        QCOMPARE(r.status, QString("applied"));
        QVERIFY2(ms < 100, qPrintable(QString::number(ms)));
    }
};

class SameMomentTests : public QObject {
    Q_OBJECT
    // Runs the command in a program of its own, as far as Kin can tell: with its own writer on the folder.
    static CommandResult elsewhere(const Board &b, const QString &command, const QJsonObject &args, const QString &client = "cli") {
        Writer w(b.dir.path(), "test", b.locks.path());
        Actor actor;
        actor.client = client;
        actor.interactive = client == "cli";
        Context c{w, actor, kToday};
        return runCommand(command, args, c);
    }

private slots:
    // btrfs can leave a file that is just being replaced out of a listing. Seen
    // from there Sanne doesn't exist, and a note about her made a second Sanne.
    void aWriteReadsUnderTheLock() {
        Board b;
        const QString file = b.dir.path() + "/people/sanne-bakker.md", aside = b.dir.path() + "/sanne";
        QLockFile other(FolderLock::path(b.dir.path(), b.locks.path()));   // another write, replacing her file
        QVERIFY(other.tryLock(0));
        QVERIFY(QFile::rename(file, aside));
        CommandResult r;
        std::thread writing([&] { r = elsewhere(b, "log", {{"person", "Sanne"}, {"what", "Wants 40 seats"}}); });
        QTest::qSleep(300);
        const bool back = QFile::rename(aside, file);
        other.unlock();
        writing.join();
        QVERIFY(back);
        QCOMPARE(r.json["status"].toString(), QString("applied"));
        QVERIFY(b.read("people/sanne-bakker.md").contains("note: Wants 40 seats "));
        QCOMPARE(b.peopleFiles().size(), 3);
    }

    // A forget rewrites the journal, so a line added meanwhile would be gone.
    void whatWaitsOrIsRefusedIsWrittenUnderTheLockToo() {
        for (const auto &[command, args, status] : {std::tuple{QString("log"), QJsonObject{{"person", "Nobody Known"}, {"what", "Hello"}}, QString("pending")},
                                                    {QString("follow-up"), QJsonObject{{"person", "Sanne"}, {"when", "2026-12-01"}, {"what", "Too late"}}, QString("refused")}}) {
            Board b;
            QLockFile other(FolderLock::path(b.dir.path(), b.locks.path()));
            QVERIFY(other.tryLock(0));
            CommandResult r;
            std::thread writing([&, command = command, args = args] { r = elsewhere(b, command, args, "claude-code"); });
            QTest::qSleep(300);
            const qsizetype early = b.journalLines().size();
            other.unlock();
            writing.join();
            QCOMPARE(r.json["status"].toString(), status);
            QCOMPARE(early, 0);
            QCOMPARE(b.journalLines().size(), 1);
        }
    }

    // The lock file is found by the cache folder and the path as it was given;
    // a service, a container or a link can have those different.
    void everyWayToTheFolderIsOneLock() {
        Board b;
        QTemporaryDir links, cache;
        const QString link = links.path() + "/Kin";
        QVERIFY(QFile::link(b.dir.path(), link));
        for (const auto &[folder, locks] : {std::pair{b.dir.path(), cache.path()}, {b.dir.path() + '/', b.locks.path()}, {link, b.locks.path()}}) {
            Writer other(folder, "test", locks);
            Result theirs;
            std::thread writing;
            const Result ours = b.w().commit(b.w().start("record", Actor{}), [&](Change &c, Writer::Files &files, QString *reason) {
                PersonText *p = files.open("people/sanne-bakker.md", reason);
                c.edits << p->addEntry(kToday, "note", "Ours", {});
                writing = std::thread([&] { theirs = other.setFact("Sanne", "Theirs", folder + locks, said, Actor{}, kToday); });
                QTest::qSleep(300);
                return true;
            });
            writing.join();
            QCOMPARE(ours.status, QString("applied"));
            QCOMPARE(theirs.status, QString("applied"));
            QVERIFY(b.read("people/sanne-bakker.md").contains(folder + locks));
        }
        QCOMPARE(b.read("people/sanne-bakker.md").count("note: Ours"), 3);
    }

    // The window and the server keep what they read. A file replaced within one
    // tick of the clock by one of the same size has the same time and size.
    void aReplacedFileIsReadAgain() {
        Board b;
        const QString file = b.dir.path() + "/people/sanne-bakker.md";
        QCOMPARE(b.w().setFact("Sanne", "Colour", "red", said, Actor{}, kToday).status, QString("applied"));
        const auto time = std::filesystem::last_write_time(file.toStdString());
        put(b.dir.path(), "people/new.tmp", b.read("people/sanne-bakker.md").replace("Colour: red", "Colour: tan").toUtf8());
        std::filesystem::last_write_time((b.dir.path() + "/people/new.tmp").toStdString(), time);
        std::filesystem::rename((b.dir.path() + "/people/new.tmp").toStdString(), file.toStdString());
        QVERIFY(!b.w().setFact("Sanne", "Colour", "red", said, Actor{}, kToday).change.isEmpty());
        QVERIFY(b.read("people/sanne-bakker.md").contains("Colour: tan → red"));
    }

    void aFileBeingReplacedIsStillThere() {
        const auto reset = qScopeGuard([] { listing::beingReplaced.clear(), listing::always = false; });
        for (const auto &[command, args, status] :
             {std::tuple{QString("log"), QJsonObject{{"person", "Sanne Bakker"}, {"what", "Wants 40 seats"}}, QString("applied")},
              {QString("fact"), QJsonObject{{"person", "Sanne"}, {"key", "Colour"}, {"value", "red"}}, QString("applied")},
              {QString("new"), QJsonObject{{"name", "Sanne Bakker"}}, QString("pending")}}) {
            Board b;
            listing::beingReplaced = (b.dir.path() + "/people/sanne-bakker.md").toStdString();
            listing::listings = 0;
            const CommandResult r = elsewhere(b, command, args);
            QVERIFY(listing::listings > 1);
            listing::beingReplaced.clear();
            QCOMPARE(r.json["status"].toString(), status);
            QCOMPARE(b.peopleFiles().size(), 3);
        }
        // Whoever read it before knows it, however often a listing leaves it out.
        Board b;
        b.w().vault().refresh();
        listing::beingReplaced = (b.dir.path() + "/people/sanne-bakker.md").toStdString();
        listing::always = true;
        QCOMPARE(b.w().setFact("Sanne", "Colour", "red", said, Actor{}, kToday).status, QString("applied"));
        QVERIFY(QFile::remove(b.dir.path() + "/people/sanne-bakker.md"));   // and once it is gone, it is
        b.w().vault().refresh();
        QVERIFY(!b.w().vault().byId("p-7f3k"));
    }

    // With thousands of files the first look takes a while, and everyone else
    // would wait for it. What it saw may be old by the time the turn comes.
    void theFirstLookHoldsUpNobodyAndDecidesNothing() {
        const auto reset = qScopeGuard([] { listing::beingReplaced.clear(); });
        for (const auto &[command, args] : {std::pair{QString("log"), QJsonObject{{"person", "Sanne"}, {"what", "Wants 40 seats"}}},
                                            {QString("fact"), QJsonObject{{"person", "Sanne"}, {"key", "Colour"}, {"value", "red"}}},
                                            {QString("done"), QJsonObject{{"person", "Sanne"}, {"line", "k-81"}}},
                                            {QString("set-outreach"), QJsonObject{{"person", "Sanne"}, {"status", "contacted"}}},
                                            {QString("merge"), QJsonObject{{"keep", "p-j4n5"}, {"gone", "Sanne"}}},
                                            {QString("forget"), QJsonObject{{"person", "Sanne"}, {"yes", true}}}}) {
            Board b;
            auto other = std::make_unique<FolderLock>(b.dir.path(), b.locks.path());
            QVERIFY(other->take(0));
            listing::beingReplaced = (b.dir.path() + "/people/jan-smit.md").toStdString();
            listing::listings = 0;
            CommandResult r;
            std::thread writing([&, command = command, args = args] { r = elsewhere(b, command, args); });
            const bool looked = QTest::qWaitFor([] { return listing::listings > 1; }, 5000);
            QTest::qSleep(50);
            // Now there are two of them, so nobody can say which one was meant.
            put(b.dir.path(), "people/sanne-visser.md", person("id: p-s4n2\nname: Sanne Visser"));
            other.reset();
            writing.join();
            listing::beingReplaced.clear();
            QVERIFY(looked);
            QVERIFY2(r.json["status"].toString() != "applied", qPrintable(command));
            QCOMPARE(b.read("people/sanne-bakker.md"), QString::fromUtf8(sanneBefore));
        }
    }

    // In a burst of writes the folder is free for a moment between two of them.
    void aWaitingWriteTakesTheFirstChance() {
        Board b;
        auto other = std::make_unique<FolderLock>(b.dir.path(), b.locks.path());
        QVERIFY(other->take(0));
        qint64 waited = -1;
        QElapsedTimer since;
        std::thread writing([&] {
            FolderLock mine(b.dir.path(), b.locks.path());
            if (mine.take(10000))
                waited = since.elapsed();
        });
        QTest::qSleep(1700);
        since.start();
        other.reset();
        writing.join();
        QVERIFY(waited >= 0);
        QVERIFY2(waited < 700, qPrintable(QString::number(waited)));
    }

    // Looking for problems writes nothing, so it waits for nobody.
    void lintWaitsOnlyToFix() {
        Board b;
        put(b.dir.path(), "people/jan-smit.md", person("id: p-7f3k\nname: Jan Smit"));   // Sanne's id
        FolderLock other(b.dir.path(), b.locks.path());
        QVERIFY(other.take(0));
        QElapsedTimer timer;
        timer.start();
        const CommandResult r = elsewhere(b, "lint", {});
        QVERIFY(timer.elapsed() < 5000);
        QVERIFY(!r.json.contains("status"));
        QVERIFY(!r.json["problems"].toArray().isEmpty());
        QVERIFY(b.journalLines().isEmpty());
    }

    // A full disk cuts the line it was writing off in the middle.
    void theJournalGoesOnAfterACutOffLine() {
        Board b;
        QCOMPARE(b.w().setFact("Sanne", "Colour", "red", said, Actor{}, kToday).status, QString("applied"));
        const QString file = b.dir.path() + "/.kin/changes-test.jsonl";
        const QByteArray whole = b.read(".kin/changes-test.jsonl").toUtf8();
        put(b.dir.path(), ".kin/changes-test.jsonl", whole + whole.left(100));   // what an earlier Kin left behind
        const Result after = b.w().setFact("Sanne", "Colour", "blue", said, Actor{}, kToday);
        QCOMPARE(after.status, QString("applied"));
        Journal journal(b.dir.path(), "test");
        QCOMPARE(journal.all().size(), 2);
        QVERIFY(journal.find(after.change));
        QCOMPARE(b.w().undo(after.change, -1, Actor{}).status, QString("applied"));
        QVERIFY(b.read(".kin/changes-test.jsonl").startsWith(QString::fromUtf8(whole)));

        // And a line that doesn't fit leaves nothing behind.
        const qint64 size = QFileInfo(file).size();
        rlimit before;
        getrlimit(RLIMIT_FSIZE, &before);
        rlimit small = before;
        small.rlim_cur = rlim_t(size) + 50;
        const auto old = std::signal(SIGXFSZ, SIG_IGN);
        setrlimit(RLIMIT_FSIZE, &small);
        QString error;
        const bool written = journal.append(*journal.find(after.change), &error);
        setrlimit(RLIMIT_FSIZE, &before);
        std::signal(SIGXFSZ, old);
        QVERIFY(!written);
        QVERIFY(!error.isEmpty());
        QCOMPARE(QFileInfo(file).size(), size);
    }
};

class UndoTests : public QObject {
    Q_OBJECT
private slots:
    void undoRecordGroup() {
        Board b;
        b.w().record(specPayload(), Actor{}, kToday);
        const Result u = b.w().undo({}, -1, Actor{});
        QCOMPARE(u.status, QString("applied"));
        QCOMPARE(b.read("people/sanne-bakker.md"), QString(sanneBefore));
    }

    void undoOneEdit() {
        Board b;
        const Result r = b.w().record(specPayload(), Actor{}, kToday);
        QCOMPARE(b.w().undo(r.change, 1, Actor{}).status, QString("applied"));   // the follow-up
        const QString text = b.read("people/sanne-bakker.md");
        QVERIFY(!text.contains("Send quote for 40 seats"));
        QVERIFY(text.contains("coffee: Wants a quote"));
        QVERIFY(text.contains("→ quote for 40 seats"));
    }

    void undoAfterLineMoved() {
        Board b;
        const Result r = b.w().addFollowup("Sanne", QDate(2027, 1, 10), "Send quote", said, false, Actor{}, kToday);
        QString text = b.read("people/sanne-bakker.md");
        const QString line = text.section('\n', text.split('\n').indexOf("## Next") + 1).section('\n', 0, 0);
        text.remove(line + "\n");
        text.replace("## Notes\n", "## Notes\n");
        text.replace("## Next\n", "## Next\n- [ ] 2027-02-01 Hand written one\n- [ ] 2027-03-01 Another by hand\n");
        text.replace("## Timeline\n", "## Timeline\n" + line + "\n");   // moved by hand, oddly
        put(b.dir.path(), "people/sanne-bakker.md", text.toUtf8());
        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("applied"));
        QString expected = text;
        expected.remove(line + "\n");
        QCOMPARE(b.read("people/sanne-bakker.md"), expected);
    }

    void undoConflict() {
        Board b;
        const Result r = b.w().record(specPayload(), Actor{}, kToday);
        QString text = b.read("people/sanne-bakker.md");
        text.replace("→ quote for 40 seats (2026-12-14)", "→ quote for 45 seats (2026-12-14)");
        put(b.dir.path(), "people/sanne-bakker.md", text.toUtf8());
        const Result u = b.w().undo(r.change, 2, Actor{});
        QCOMPARE(u.status, QString("conflict"));
        QCOMPARE(u.candidates.size(), 1);
        QVERIFY(u.candidates[0].toObject()["now"].toString().contains("45 seats"));
        QVERIFY(u.candidates[0].toObject()["undo"].toString().contains("- Wants: about 25 seats"));
        QCOMPARE(b.read("people/sanne-bakker.md"), text);
        QCOMPARE(b.w().undo(r.change, 2, Actor{}, true).status, QString("applied"));
        QVERIFY(b.read("people/sanne-bakker.md").contains("- Wants: about 25 seats [via:: email <CA+x12@acme.example>] ^k-42\n"));
    }

    void redoIsUndoOfUndo() {
        Board b;
        b.w().record(specPayload(), Actor{}, kToday);
        const QString after = b.read("people/sanne-bakker.md");
        const Result u = b.w().undo({}, -1, Actor{});
        QCOMPARE(b.w().undo(u.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(b.read("people/sanne-bakker.md"), after);
    }

    void undoFactChange() {
        Board b;
        const Result r = b.w().setFact("Sanne", "Wants", "60 seats", said, Actor{}, kToday);
        QCOMPARE(r.echo, QString("Sanne Bakker, Wants: 60 seats (was about 25 seats)"));
        b.w().undo(r.change, -1, Actor{});
        QVERIFY(b.read("people/sanne-bakker.md").contains("- Wants: about 25 seats [via:: email <CA+x12@acme.example>] ^k-42\n"));
    }

    void undoCreatePerson() {
        Board b;
        const Result r = b.w().createPerson({{"name", "Ingrid Holm"}}, false, said, Actor{});
        QVERIFY(QFile::exists(b.dir.path() + "/people/ingrid-holm.md"));
        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("applied"));
        QVERIFY(!QFile::exists(b.dir.path() + "/people/ingrid-holm.md"));
        const Result again = b.w().createPerson({{"name", "Ingrid Holm"}}, false, said, Actor{});
        put(b.dir.path(), "people/ingrid-holm.md", (b.read("people/ingrid-holm.md") + "Met at the fair.\n").toUtf8());
        QCOMPARE(b.w().undo(again.change, -1, Actor{}).status, QString("conflict"));
        QVERIFY(QFile::exists(b.dir.path() + "/people/ingrid-holm.md"));
    }

    void undoTwiceRefused() {
        Board b;
        const Result r = b.w().record(specPayload(), Actor{}, kToday);
        b.w().undo(r.change, -1, Actor{});
        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("refused"));
        QCOMPARE(b.w().undo(r.change, 0, Actor{}).status, QString("refused"));
    }
};

namespace {

// J. Smit, the same man as Jan Smit, written down twice.
const char *jSmit =
    "---\n"
    "id: p-js22\n"
    "name: J. Smit\n"
    "emails: [jan@smit.example]\n"
    "how_we_met: The 2025 fair\n"
    "---\n"
    "\n"
    "## Next\n"
    "- [ ] 2027-01-05 Call about the van [via:: said 2026-12-01 10:00] ^k-11\n"
    "\n"
    "## Facts\n"
    "- Drives: a red van [via:: said 2026-12-01 10:00] ^k-12\n"
    "\n"
    "## Timeline\n"
    "- 2026-12-01 call: Talked about the van. [via:: said 2026-12-01 10:00] ^k-13\n"
    "\n"
    "## Notes\n"
    "Likes trains.\n";

// Every file under `folder`, by relative path.
QMap<QString, QByteArray> snapshot(const QString &folder) {
    QMap<QString, QByteArray> out;
    QDirIterator it(folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (path.contains("/.kin/"))
            continue;
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
            out.insert(QDir(folder).relativeFilePath(path), file.readAll());
    }
    return out;
}

void copyTree(const QString &from, const QString &to) {
    QDirIterator it(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString target = to + '/' + QDir(from).relativeFilePath(path);
        QDir().mkpath(QFileInfo(target).absolutePath());
        QVERIFY(QFile::copy(path, target));
        QFile(target).setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    }
}

int countOf(const QVector<Problem> &problems, const QString &part) {
    return std::count_if(problems.begin(), problems.end(), [&](const Problem &p) { return p.message.contains(part); });
}

} // namespace

class MergeTests : public QObject {
    Q_OBJECT
private slots:
    void mergeJoinsAndKeepsSources() {
        Board b;
        put(b.dir.path(), "people/jan-smit.md", person("id: p-j4n5\nname: Jan Smit",
            "## Next\n\n## Facts\n\n## Timeline\n- 2026-11-20 coffee: First coffee. [via:: said 2026-11-20 09:00] ^k-11\n\n## Notes\nTall.\n"));
        put(b.dir.path(), "people/j-smit.md", jSmit);
        const QMap<QString, QByteArray> before = snapshot(b.dir.path());

        const Result r = b.w().merge("p-j4n5", "p-js22", Actor{});
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(r.echo, QString("Merged J. Smit into Jan Smit"));
        QCOMPARE(r.extra["keep"].toString(), QString("p-j4n5"));
        QCOMPARE(r.extra["gone"].toString(), QString("p-js22"));
        QVERIFY(!QFile::exists(b.dir.path() + "/people/j-smit.md"));
        QCOMPARE(b.journalLines().size(), 1);

        const QString text = b.read("people/jan-smit.md");
        QVERIFY(text.contains("- [ ] 2027-01-05 Call about the van [via:: said 2026-12-01 10:00] ^k-"));
        QVERIFY(text.contains("- Drives: a red van [via:: said 2026-12-01 10:00] ^k-12\n"));
        const int first = text.indexOf("- 2026-11-20 coffee: First coffee."), second = text.indexOf("- 2026-12-01 call: Talked about the van.");
        QVERIFY(second > 0 && first > second);   // the timeline runs newest first
        QCOMPARE(text.count("^k-11"), 1);   // gone's ^k-11 got a new id
        const FrontMatter fm = PersonText(text).frontMatter();
        QCOMPARE(fm.list("aliases"), QStringList{"J. Smit"});
        QCOMPARE(fm.list("emails"), QStringList{"jan@smit.example"});
        QCOMPARE(fm.scalar("how_we_met"), QString("The 2025 fair"));
        QVERIFY(text.contains("From J. Smit:\nLikes trains.\n"));
        QVERIFY(text.indexOf("Tall.") > text.indexOf("## Notes") && text.indexOf("From J. Smit:") > text.indexOf("Tall."));

        b.w().vault().refresh();
        QCOMPARE(b.w().vault().resolve("jan@smit.example").record->id, QString("p-j4n5"));

        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(snapshot(b.dir.path()), before);
    }

    void mergeRewritesLinks() {
        Board b;
        put(b.dir.path(), "people/j-smit.md", jSmit);
        QString sanne = sanneBefore;
        sanne.replace("## Timeline\n", "- Introduced by: [[j-smit]] and [[j-smit|Jan]], not [[j-smithers]]\n\n## Timeline\n");
        put(b.dir.path(), "people/sanne-bakker.md", sanne.toUtf8());
        put(b.dir.path(), "people/jan-de-vries.md", person("id: p-jdv1\nname: Jan de Vries\ndistinct_from: [p-js22]"));
        const QMap<QString, QByteArray> before = snapshot(b.dir.path());

        const Result r = b.w().merge("Jan Smit", "p-js22", Actor{});
        QCOMPARE(r.status, QString("applied"));
        const QString now = b.read("people/sanne-bakker.md");
        QVERIFY(now.contains("- Introduced by: [[jan-smit]] and [[jan-smit|Jan]], not [[j-smithers]]\n"));
        QCOMPARE(PersonText(b.read("people/jan-de-vries.md")).frontMatter().list("distinct_from"), QStringList{"p-j4n5"});

        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(snapshot(b.dir.path()), before);
    }

    void mergeRefusesNonsense() {
        Board b;
        QCOMPARE(b.w().merge("p-j4n5", "p-j4n5", Actor{}).status, QString("error"));
        QCOMPARE(b.w().merge("p-j4n5", "o-acme", Actor{}).status, QString("error"));
        QCOMPARE(b.w().merge("p-j4n5", "p-nobody", Actor{}).status, QString("error"));
        QVERIFY(b.journalLines().isEmpty());
    }
};

class ForgetTests : public QObject {
    Q_OBJECT
private slots:
    void forgetScrubsJournal() {
        Board b;
        b.w().record(specPayload(), Actor{}, kToday);
        b.w().addFollowup("Jan Smit", QDate(2027, 1, 4), "Return the ladder", said, false, Actor{}, kToday);
        const Result r = b.w().forget("Sanne", Actor{}, false, kToday);
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(r.echo, QString("Forgot Sanne Bakker."));
        QVERIFY(!QFile::exists(b.dir.path() + "/people/sanne-bakker.md"));

        const QStringList lines = b.journalLines();
        QCOMPARE(lines.size(), 3);
        for (const QString &line : lines) {
            for (const char *trace : {"Sanne", "Bakker", "sanne@acme", "40 seats", "Wants"})
                QVERIFY2(!line.contains(trace), qPrintable(line));
        }
        QVERIFY(lines[1].contains("Return the ladder"));   // Jan's change is his own
        const QJsonObject last = QJsonDocument::fromJson(lines[2].toUtf8()).object();
        QCOMPARE(last["op"].toString(), QString("forget"));
        QCOMPARE(last["call"].toObject()["subject"].toString(), QString("p-7f3k"));
        QVERIFY(!b.w().vault().resolve("Sanne").record);
    }

    void forgetAfterMergeScrubsBoth() {
        Board b;
        put(b.dir.path(), "people/j-smit.md", jSmit);
        QJsonObject payload = specPayload();
        payload["who"] = "J. Smit";
        payload["source"] = QJsonObject{{"kind", "said"}, {"quote", "J. Smit sold me the red van"}, {"at", "2026-12-14T09:12:00"}};
        QCOMPARE(b.w().record(payload, Actor{}, kToday).status, QString("applied"));
        QCOMPARE(b.w().merge("Jan Smit", "J. Smit", Actor{}).status, QString("applied"));
        QCOMPARE(b.w().forget("Jan Smit", Actor{}, false, kToday).status, QString("applied"));
        for (const QString &line : b.journalLines()) {
            for (const char *trace : {"J. Smit", "red van", "Likes trains", "40 seats", "jan@smit"})
                QVERIFY2(!line.contains(trace), qPrintable(line));
        }
    }

    void linkOutsideFolderRefused() {
        Board b;
        QTemporaryDir outside;
        put(outside.path(), "secret.md", person("id: p-out1\nname: Out Side", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\nSecret.\n"));
        QVERIFY(QFile::link(outside.path() + "/secret.md", b.dir.path() + "/people/out-side.md"));
        const Result r = b.w().setFact("Out Side", "Likes", "tea", said, Actor{}, kToday);
        QCOMPARE(r.status, QString("refused"));
        QVERIFY(r.reason.contains("outside Kin's folder"));
    }

    void forgetFollowsLinksBothWays() {
        QTemporaryDir dir;
        Journal journal(dir.path(), "test");
        Change asked;
        asked.id = "c-1";
        asked.at = QDateTime(kToday, QTime(9, 0));
        asked.op = "record";
        asked.status = "pending";
        asked.call = {{"who", "the tall one from the fair"}};
        asked.source = Source{"said", "the tall one from the fair wants a demo", {}, {}, {}};
        asked.echo = "Who is \"the tall one from the fair\"?";
        Change settled = asked;
        settled.id = "c-2";
        settled.status = "applied";
        settled.resolves = "c-1";
        settled.call = {};
        settled.edits = {Edit{"people/ola-berg.md", "p-0la1", "file", "file", {}, "---\nname: Ola Berg\n---\n"}};
        QVERIFY(journal.append(asked));
        QVERIFY(journal.append(settled));
        QString error;
        QVERIFY(journal.scrub("p-0la1", {"Ola Berg"}, &error));
        QFile file(dir.path() + "/.kin/changes-test.jsonl");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray text = file.readAll();
        QVERIFY2(!text.contains("tall one") && !text.contains("Ola Berg"), text.constData());
    }

    void forgetIgnoresUndoneMerge() {
        Board b;
        put(b.dir.path(), "people/j-smit.md", jSmit);
        const Result m = b.w().merge("Jan Smit", "J. Smit", Actor{});
        QCOMPARE(b.w().undo(m.change, -1, Actor{}).status, QString("applied"));
        b.w().addFollowup("J. Smit", QDate(2027, 1, 4), "Bring the red van back", said, false, Actor{}, kToday);
        b.w().markSeen(Actor{});
        QCOMPARE(b.w().forget("Jan Smit", Actor{}, false, kToday).status, QString("applied"));
        const QStringList lines = b.journalLines();
        QVERIFY(std::any_of(lines.begin(), lines.end(), [](const QString &l) { return l.contains("Bring the red van back"); }));
        QVERIFY(std::any_of(lines.begin(), lines.end(), [](const QString &l) { return l.contains("\"op\":\"seen\""); }));
    }

    void forgetFollowsRedoneMerge() {
        Board b;
        put(b.dir.path(), "people/j-smit.md", jSmit);
        QJsonObject payload = specPayload();
        payload["who"] = "J. Smit";
        payload["source"] = QJsonObject{{"kind", "said"}, {"quote", "J. Smit sold me the red van"}, {"at", "2026-12-14T09:12:00"}};
        b.w().record(payload, Actor{}, kToday);
        const Result m = b.w().merge("Jan Smit", "J. Smit", Actor{});
        const Result u = b.w().undo(m.change, -1, Actor{});
        QCOMPARE(b.w().undo(u.change, -1, Actor{}).status, QString("applied"));   // merged again
        QCOMPARE(b.w().forget("Jan Smit", Actor{}, false, kToday).status, QString("applied"));
        for (const QString &line : b.journalLines())
            QVERIFY2(!line.contains("red van"), qPrintable(line));
    }

    void forgetNamesBackupDate() {
        Board b;
        const Result on = b.w().forget("Sanne Bakker", Actor{}, true, kToday);
        QCOMPARE(on.echo, QString("Forgot Sanne Bakker. Sanne Bakker stays in the nightly backups until Wed 13 Jan 2027."));
        QCOMPARE(on.extra["backups_until"].toString(), QString("2027-01-13"));
        QCOMPARE(on.toJson()["backups_until"].toString(), QString("2027-01-13"));
        const Result off = b.w().forget("Jan Smit", Actor{}, false, kToday);
        QCOMPARE(off.echo, QString("Forgot Jan Smit."));
        QVERIFY(!off.extra.contains("backups_until"));
    }
};

class LintTests : public QObject {
    Q_OBJECT
private slots:
    void lintReportsAndFixes() {
        QTemporaryDir dir, locks;
        copyTree(KIN_FIXTURES "/odd", dir.path());
        put(dir.path(), "people/no-id.md", person("name: Nobody Yet", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        put(dir.path(), "people/lena-lines.md", person("id: p-l1n3\nname: Lena Lines\norg: o-nowhere",
            "## Next\n"
            "- [ ] call back soon\n"
            "- [ ] 2027-01-05 Send the deck [via:: said 2026-12-01 10:00]\n"
            "\n## Facts\n"
            "- Likes: tea [via:: said 2026-12-01 10:00] ^k-11\n"
            "- Drinks: coffee [via:: said 2026-12-01 10:00] ^k-11\n"
            "\n## Timeline\n"
            "- sometime last year we met\n"));
        put(dir.path(), "people/jan-smit-twice.md", person("id: p-js2\nname: Jan Smit", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        Writer w(dir.path(), "test", locks.path());
        const QMap<QString, QByteArray> before = snapshot(dir.path());

        const LintReport seen = lint(w, false, Actor{});
        QVERIFY(seen.fixed.isEmpty() && seen.change.isEmpty());
        QCOMPARE(snapshot(dir.path()), before);
        const QVector<Problem> &p = seen.problems;
        QCOMPARE(countOf(p, "a line Kin wrote has lost its id"), 1);
        QCOMPARE(countOf(p, "the id ^k-11 is used twice"), 1);
        QCOMPARE(countOf(p, "a follow-up without a date"), 1);
        QCOMPARE(countOf(p, "an entry Kin can't read"), 1);
        QCOMPARE(countOf(p, "the org \"o-nowhere\" isn't in Kin"), 1);
        QCOMPARE(countOf(p, "no id; kin lint --fix"), 1);
        QCOMPARE(countOf(p, "kin merge"), 1);
        QVERIFY(countOf(p, "kin merge p-j4n5 p-js2") + countOf(p, "kin merge p-js2 p-j4n5") == 1);
        QCOMPARE(countOf(p, "no \"## Notes\" heading"), 4);   // Lena, Jan Smit, Sanne, Acme
        QCOMPARE(countOf(p, "conflict"), 1);
        QCOMPARE(countOf(p, "not valid UTF-8"), 1);
        QCOMPARE(countOf(p, "not a text file"), 1);
        QCOMPARE(countOf(p, "an empty file"), 1);
        QCOMPARE(countOf(p, "the same id as"), 1);

        const LintReport fixed = lint(w, true, Actor{});
        QVERIFY(!fixed.change.isEmpty());
        QVERIFY(!fixed.fixed.isEmpty());
        const QVector<Problem> &left = fixed.problems;
        for (const char *gone : {"lost its id", "used twice", "no id", "heading"})
            QVERIFY2(countOf(left, gone) == 0, gone);
        QCOMPARE(countOf(left, "a follow-up without a date"), 1);
        QCOMPARE(countOf(left, "an entry Kin can't read"), 1);
        QCOMPARE(countOf(left, "isn't in Kin"), 1);
        QCOMPARE(countOf(left, "kin merge"), 1);
        QCOMPARE(countOf(left, "not valid UTF-8"), 1);

        QFile lena(dir.path() + "/people/lena-lines.md");
        QVERIFY(lena.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(lena.readAll());
        QCOMPARE(text.count("^k-11"), 1);
        QVERIFY(text.contains(QRegularExpression("Send the deck \\[via:: said 2026-12-01 10:00\\] \\^k-[a-z0-9]{4}\\n")));
        QVERIFY(text.contains("## Notes"));
        QFile noId(dir.path() + "/people/no-id.md");
        QVERIFY(noId.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(noId.readAll()).contains(QRegularExpression("\\nid: p-[a-z0-9]{4}\\n")));

        QCOMPARE(w.journal().all().size(), 1);
        QCOMPARE(w.undo(fixed.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(snapshot(dir.path()), before);
    }

    void lintCleanFolderSaysNothing() {
        Board b;
        put(b.dir.path(), "orgs/acme.md", person("id: o-acme\nname: Acme", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        put(b.dir.path(), "people/jan-de-vries.md", person("id: p-jdv1\nname: Jan de Vries", "## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"));
        const LintReport r = lint(b.w(), true, Actor{});
        for (const Problem &p : r.problems)
            qWarning() << p.file << p.line << p.message;
        QVERIFY(r.problems.isEmpty());
        QVERIFY(r.change.isEmpty());
        QVERIFY(b.journalLines().isEmpty());
    }
};

class PrivateTests : public QObject {
    Q_OBJECT
private slots:
    void privatePermissions() {
        QTemporaryDir dir;
        PrivateStore store(dir.path() + "/kin/private");
        namespace fs = std::filesystem;
        QVERIFY(fs::status((dir.path() + "/kin/private").toStdString()).permissions() == fs::perms::owner_all);
        const QString path = store.ensure("p-7f3k", "Sanne Bakker");
        QCOMPARE(path, dir.path() + "/kin/private/p-7f3k.md");
        QVERIFY(fs::status(path.toStdString()).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
        QVERIFY(store.path("../escape").isEmpty());
        QVERIFY(store.ensure("../escape", "x").isEmpty());
    }

    void privateMoveAfterMerge() {
        QTemporaryDir dir;
        PrivateStore store(dir.path());
        put(dir.path(), "p-js22.md", "<!-- header -->\n\n- Home: Oak Lane 4\n");
        put(dir.path(), "p-j4n5.md", "<!-- header -->\n\n- Birthday: 3 May\n");
        QVERIFY(store.move("p-js22", "p-j4n5"));
        QCOMPARE(store.ids(), QStringList{"p-j4n5"});
        const auto facts = store.facts("p-j4n5");
        QCOMPARE(facts.size(), 2);
        QCOMPARE(facts[1], qMakePair(QString("Home"), QString("Oak Lane 4")));
        QVERIFY(store.remove("p-j4n5"));
        QVERIFY(store.ids().isEmpty());
    }

    void privateNeverLeavesTheStore() {
        Board b;
        QTemporaryDir home;
        PrivateStore store(home.path());
        QFile f(store.ensure("p-7f3k", "Sanne Bakker"));
        QVERIFY(f.open(QIODevice::Append));
        f.write("- Partner: SENTINEL-7781\n");
        f.close();
        QByteArray seen;
        seen += QJsonDocument(b.w().record(specPayload(), Actor{}, kToday).toJson()).toJson();
        for (const Hit &h : b.w().vault().search("Sanne"))
            seen += h.line.toUtf8();
        for (const Problem &p : lint(b.w(), true, Actor{}).problems)
            seen += p.message.toUtf8();
        put(b.dir.path(), "people/s-bakker.md", person("id: p-sb22\nname: S. Bakker"));
        seen += QJsonDocument(b.w().merge("p-7f3k", "p-sb22", Actor{}).toJson()).toJson();
        QVERIFY(!seen.contains("SENTINEL"));
        for (const QByteArray &bytes : snapshot(b.dir.path()))
            QVERIFY(!bytes.contains("SENTINEL"));
        for (const QString &line : b.journalLines())
            QVERIFY(!line.contains("SENTINEL"));
    }
};

class SettingsTests : public QObject {
    Q_OBJECT
private slots:
    void tomlTolerant() {
        const auto t = readToml(
            "# a comment\n"
            "top = 1\n"
            "[server]\n"
            "url = \"http://127.0.0.1:7350\"   # the server\n"
            "edit = 'ssh box -t nvim /srv/kin/{file}'\n"
            "[agent]\n"
            "model = sonnet\n"
            "max_budget_usd = 0.10\n"
            "[weird.table]\n"
            "what = true\n"
            "this line is nonsense\n"
            "[kinds.client]\n"
            "label = \"Client\"\n"
            "plural = \"Clients\"\n");
        QCOMPARE(t[""]["top"].toDouble(), 1.0);
        QCOMPARE(t["server"]["url"].toString(), QString("http://127.0.0.1:7350"));
        QCOMPARE(t["server"]["edit"].toString(), QString("ssh box -t nvim /srv/kin/{file}"));
        QCOMPARE(t["agent"]["model"].toString(), QString("sonnet"));
        QCOMPARE(t["agent"]["max_budget_usd"].toDouble(), 0.10);
        QCOMPARE(t["weird.table"]["what"].toBool(), true);
        QCOMPARE(t["kinds.client"]["plural"].toString(), QString("Clients"));

        QTemporaryDir dir;
        const ClientSettings none = ClientSettings::read(dir.path() + "/missing.toml");
        QVERIFY(none.server.isEmpty());
        QCOMPARE(none.model, QString("haiku"));
        QCOMPARE(none.maxBudgetUsd, 0.05);
        QVERIFY(!none.ownSettings);
        put(dir.path(), "kin.toml", "[server]\nurl = \"http://127.0.0.1:7350/\"\n[agent]\nmodel = \"sonnet\"\nown_settings = true\n");
        const ClientSettings some = ClientSettings::read(dir.path() + "/kin.toml");
        QCOMPARE(some.server, QString("http://127.0.0.1:7350"));
        QCOMPARE(some.model, QString("sonnet"));
        QVERIFY(some.ownSettings);

        const FolderSettings defaults = FolderSettings::read(dir.path() + "/missing.toml");
        QStringList keys;
        for (const Kind &k : defaults.kinds)
            keys << k.key + "|" + k.label;
        QCOMPARE(keys, (QStringList{"client|", "lead|", "collaborator|", "maintainer|", "friend|"}));
        put(dir.path(), "folder.toml", "[kinds.friend]\n[kinds.client]\nlabel = \"Klant\"\nplural = \"Klanten\"\n[kinds.supplier]\n");
        const FolderSettings own = FolderSettings::read(dir.path() + "/folder.toml");
        QCOMPARE(own.kinds.size(), 3);
        QCOMPARE(own.kinds[1].label, QString("Klant"));
        QCOMPARE(own.kinds[2].key, QString("supplier"));
    }
};


class ShortFormTests : public QObject {
    Q_OBJECT
private slots:
    void parses() {
        const QDate today(2026, 12, 14);
        ShortForm f = parseShortForm("Sanne: coffee; follow up fri \"send quote\"", today);
        QVERIFY(f.ok);
        QCOMPARE(f.payload["who"].toString(), QString("Sanne"));
        QCOMPARE(f.payload["entry"].toObject(), (QJsonObject{{"type", "coffee"}, {"date", "2026-12-14"}, {"text", ""}}));
        QCOMPARE(f.payload["followups"].toArray(), (QJsonArray{QJsonObject{{"due", "2026-12-18"}, {"text", "send quote"}}}));
        QCOMPARE(f.payload["source"].toObject()["kind"].toString(), QString("typed"));

        f = parseShortForm("Jan de Vries: call yesterday, venue is booked; follow up next week book the band; fact Venue: De Pletterij", today);
        QVERIFY(f.ok);
        QCOMPARE(f.payload["who"].toString(), QString("Jan de Vries"));
        QCOMPARE(f.payload["entry"].toObject()["date"].toString(), QString("2026-12-13"));
        QCOMPARE(f.payload["entry"].toObject()["text"].toString(), QString("venue is booked"));
        QCOMPARE(f.payload["followups"].toArray()[0].toObject()["due"].toString(), QString("2026-12-21"));
        QCOMPARE(f.payload["followups"].toArray()[0].toObject()["text"].toString(), QString("book the band"));
        QCOMPARE(f.payload["facts"].toArray(), (QJsonArray{QJsonObject{{"key", "Venue"}, {"value", "De Pletterij"}}}));

        f = parseShortForm("coffee; follow up 10 jan \"Send quote for 40 seats\"", today, "Sanne Bakker");
        QVERIFY(f.ok);
        QCOMPARE(f.payload["who"].toString(), QString("Sanne Bakker"));
        QCOMPARE(f.payload["followups"].toArray()[0].toObject()["due"].toString(), QString("2027-01-10"));

        f = parseShortForm("Daniel: mail in, asks for a review of #212", today);
        QVERIFY(f.ok);
        QCOMPARE(f.payload["entry"].toObject()["type"].toString(), QString("mail in"));
        QCOMPARE(f.payload["entry"].toObject()["text"].toString(), QString("asks for a review of #212"));
    }
    void notShortForm() {
        const QDate today(2026, 12, 14);
        QVERIFY(!parseShortForm("Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan.", today).ok);
        QVERIFY(!parseShortForm("Sanne: wants a quote", today).ok);
        QVERIFY(!parseShortForm("coffee; follow up fri x", today).ok);   // no who, no page
        const ShortForm f = parseShortForm("Sanne: coffee; follow up someday x", today);
        QVERIFY(!f.ok);
        QVERIFY(f.why.contains("someday"));
        QVERIFY(!parseShortForm("Sanne: coffee; and then something else", today).ok);
    }
};

class AgentTests : public QObject {
    Q_OBJECT
private slots:
    void argumentsMatchDesign() {
        qunsetenv("ANTHROPIC_API_KEY");
        ClientSettings settings;
        const QStringList a = AgentJobs::arguments(settings, "/jobs/j-1.mcp.json", "PROMPT");
        QCOMPARE(a, (QStringList{"-p", "--setting-sources", "", "--strict-mcp-config", "--mcp-config", "/jobs/j-1.mcp.json",
                                 "--tools", "", "--allowedTools", "mcp__kin__*", "--no-session-persistence", "--output-format",
                                 "stream-json", "--verbose", "--model", "haiku", "--append-system-prompt", "PROMPT"}));
        qputenv("ANTHROPIC_API_KEY", "x");
        QCOMPARE(AgentJobs::arguments(settings, "c", "p").mid(18), (QStringList{"--max-budget-usd", "0.05"}));
        qunsetenv("ANTHROPIC_API_KEY");
        // own_settings gives the plain invocation, with the user's settings and hooks.
        settings.ownSettings = true;
        QCOMPARE(AgentJobs::arguments(settings, "/jobs/j-1.mcp.json", "PROMPT"), a.mid(0, 1) + a.mid(3));
    }

    void mcpConfigBothModes() {
        ClientSettings local;
        Dispatch here(local, {}, "/tmp/nowhere", "/tmp/nowhere-lock");
        QCOMPARE(AgentJobs::mcpConfig(here, "/usr/bin/kin", "j-1", {}),
                 (QJsonObject{{"mcpServers", QJsonObject{{"kin", QJsonObject{{"command", "/usr/bin/kin"},
                                                                           {"args", QJsonArray{"mcp", "--sentence", "j-1"}}}}}}}));
        ClientSettings remote;
        remote.server = "http://127.0.0.1:7350";
        Dispatch there(remote, "kin_secret", {}, {});
        QCOMPARE(AgentJobs::mcpConfig(there, "/usr/bin/kin", "s-abc", "kin_secret"),
                 (QJsonObject{{"mcpServers", QJsonObject{{"kin", QJsonObject{
                     {"type", "http"}, {"url", "http://127.0.0.1:7350/mcp?sentence=s-abc"},
                     {"headers", QJsonObject{{"Authorization", "Bearer kin_secret"}}}}}}}}));
    }

    void systemPromptHasDate() {
        const QString p = AgentJobs::systemPrompt(QDate(2026, 12, 14), "Europe/Amsterdam", "About Sanne.");
        QVERIFY(p.startsWith("Today is Monday 14 December 2026 (Europe/Amsterdam).\n"));
        QVERIFY(p.contains("pending"));
        QVERIFY(p.endsWith("About Sanne.\n"));
        QVERIFY(!AgentJobs::systemPrompt(QDate(2026, 12, 14), "UTC", {}).contains("About"));
    }

    void outcomeTable() {
        const auto result = [](bool error, const QString &text) {
            return QJsonDocument(QJsonObject{{"type", "result"}, {"is_error", error}, {"result", text}}).toJson(QJsonDocument::Compact);
        };
        const QByteArray init = "{\"type\":\"system\",\"subtype\":\"init\"}\n";
        struct Row { QByteArray stream; int writes, exit; QString outcome; };
        const QVector<Row> rows{
            {init + result(false, "Filed it."), 1, 0, "applied"},
            {init + result(false, "Which Jan?"), 0, 0, "asked"},
            {init + result(true, "Not logged in · Please run /login"), 0, 1, "not_logged_in"},
            {init + result(true, "API Error: 429 rate limit"), 0, 1, "rate_limited"},
            {init + result(true, "Tool failed"), 1, 1, "partial"},
            {init, 0, 1, "failed"},
        };
        for (const Row &row : rows) {
            QString reply;
            QCOMPARE(AgentJobs::outcome(row.stream, row.writes, row.exit, &reply), row.outcome);
        }
        QString reply;
        AgentJobs::outcome(init + result(false, "Which Jan?"), 0, 0, &reply);
        QCOMPARE(reply, QString("Which Jan?"));
    }

    void queueFilesArePrivate() {
        QTemporaryDir dir;
        AgentJobs jobs(dir.path());
        const QString id = jobs.enqueue("Coffee with Sanne", {});
        QVERIFY(id.startsWith("j-"));
        QCOMPARE(QFileInfo(dir.path() + "/jobs/" + id + ".json").permissions() & 0077, QFileDevice::Permissions());
        QCOMPARE(QFileInfo(dir.path() + "/jobs").permissions() & 0077, QFileDevice::Permissions());
        QCOMPARE(jobs.job(id)->sentence, QString("Coffee with Sanne"));
        QVERIFY(!jobs.job("../x"));
    }

    // enqueue creates the file empty (for its mode) a moment before it
    // writes it; a runner reading it then must not see a queued job.
    void halfWrittenJobIsNoJob() {
        QTemporaryDir dir;
        AgentJobs jobs(dir.path());
        const QString id = jobs.enqueue("Coffee with Sanne", {});
        for (const QByteArray &body : {QByteArray(), QByteArray("{\"sentence\": \"x\"}"),
                                       QByteArray("{\"id\": \"j-20261214-000000-zzzz\", \"sentence\": \"x\"}")}) {
            QFile half(dir.path() + "/jobs/j-20261214-000000-abcd.json");
            QVERIFY(half.open(QIODevice::WriteOnly | QIODevice::Truncate));
            half.write(body);
            half.close();
            QCOMPARE(jobs.jobs().size(), 1);
            QCOMPARE(jobs.jobs().first().id, id);
            QVERIFY(!jobs.job("j-20261214-000000-abcd"));
        }
    }

    void runnerLock() {
        QTemporaryDir dir;
        AgentJobs jobs(dir.path());
        QVERIFY(!jobs.runnerActive());
        {
            QLockFile held(dir.path() + "/jobs/jobs.lock");
            QVERIFY(held.tryLock(0));
            QVERIFY(jobs.runnerActive());
        }
        // A runner that died leaves its lock behind; it doesn't block the queue.
        QFile stale(dir.path() + "/jobs/jobs.lock");
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.write("2147483646\n" + QCoreApplication::applicationName().toUtf8() + "\n" + QSysInfo::machineHostName().toUtf8() + "\n");
        stale.close();
        QVERIFY(!jobs.runnerActive());
    }
};

class OutboundTests : public QObject {
    Q_OBJECT

    const Actor you{};
    const Actor claude{"claude-code", "laptop", true, {}};
    const Source typed{"typed", "", "", "", "2026-12-14T09:12:00"};
    const QString mid = "<kin.20261214091203.abcdefgh@example.com>";

    // A draft to Sanne, by Claude.
    QString drafted(Board &b, const QString &subject = "Your quote", const QString &text = "Hi Sanne,\n\nHere it is.") {
        return b.w().writeDraft("Sanne", "", subject, text, typed, claude).extra["draft"].toString();
    }
    Draft draft(Board &b, const QString &id) {
        for (const Draft &d : readDrafts(b.dir.path()))
            if (d.id == id)
                return d;
        return {};
    }

private slots:
    void onlyPlainAddresses() {
        for (const char *good : {"sanne@acme.example", "a.b+c@mail.acme.example", "o'neil_1@x-y.example"})
            QVERIFY2(isMailAddress(good), good);
        for (const char *bad : {"", "sanne", "@acme.example", "sanne@", "sanne@acme", "-oops@acme.example", "a b@acme.example", "a@b@acme.example",
                                "a@acme.example,b@acme.example", "a@acme.example b@acme.example", "Sanne <sanne@acme.example>", "a@acme.example\nBcc: b@x.example",
                                "a@acme.example\r", ".a@acme.example", "a..b@acme.example", "|sh@acme.example", "/etc/x@acme.example", "a@-acme.example",
                                "a@acme.example.", "\"a\"@acme.example", "a(b)@acme.example", "s\xc3\xa4nne@acme.example", "a@\xc3\xa4.example", "a@[127.0.0.1]"})
            QVERIFY2(!isMailAddress(QString::fromUtf8(bad)), bad);
        QVERIFY(!isMailAddress(QString(65, 'a') + "@acme.example"));
    }

    void theSenderIsOneAddress() {
        QString name, address;
        QVERIFY(parseFrom("Robin Example <robin@me.example>", &name, &address));
        QCOMPARE(name + "|" + address, QString("Robin Example|robin@me.example"));
        QVERIFY(parseFrom("robin@me.example", &name, &address));
        QCOMPARE(name + "|" + address, QString("|robin@me.example"));
        QVERIFY(parseFrom("\"Example, Robin\" <robin@me.example>", &name, &address));
        QCOMPARE(name, QString("Example, Robin"));
        for (const char *bad : {"Robin", "Robin\nBcc: x@y.example <robin@me.example>", "a <b@me.example> <c@me.example>", "a@me.example, b@me.example", "Robin <>"})
            QVERIFY2(!parseFrom(bad, &name, &address), bad);
    }

    void theMessage() {
        Mail mail{"Zoë \"Z\" Example", "zoe@me.example", "sanne@acme.example", "Offerte voor 40 plaatsen – één prijs, tot en met januari 😀",
                  QString::fromUtf8("Hoi Sanne,\n\nFrom here on = fine.\n.\nEén regel ") + QString(200, 'x') + QString::fromUtf8(" 😀 \nGroet"),
                  mid, QDateTime(QDate(2026, 12, 14), QTime(9, 12, 3), QTimeZone::fromSecondsAheadOfUtc(3600)), {}};
        const QByteArray m = message(mail);
        for (const char c : m)
            QVERIFY(c == '\n' || (uchar(c) >= 0x20 && uchar(c) < 0x7f));
        const QList<QByteArray> lines = m.split('\n');
        for (const QByteArray &line : lines)
            QVERIFY2(line.size() <= 76 && line != "." && !line.startsWith("From ") && !line.endsWith(' '), line.constData());
        const qsizetype blank = m.indexOf("\n\n");
        QStringList headers;
        for (const QByteArray &line : m.left(blank).split('\n'))
            if (!line.startsWith(' '))
                headers << QString::fromLatin1(line.split(':').first());
        QCOMPARE(headers, (QStringList{"From", "To", "Subject", "Date", "Message-ID", "MIME-Version", "Content-Type"}));
        QVERIFY(m.contains("\nTo: sanne@acme.example\n"));
        QVERIFY(m.contains("\nDate: 14 Dec 2026 09:12:03 +0100\n") || m.contains("\nDate: Mon, 14 Dec 2026 09:12:03 +0100\n"));
        // Read back, the text is what was shown. test_cli.py reads the whole message with Python's email.
        const qsizetype text = m.indexOf("quoted-printable\n\n") + 18;
        QByteArray body = m.mid(text, m.indexOf("\n--=_kin", text) - text);
        body.replace("=\n", "");
        QByteArray plain;
        for (qsizetype i = 0; i < body.size(); ++i) {
            if (body[i] == '=') {
                plain += char(body.mid(i + 1, 2).toInt(nullptr, 16));
                i += 2;
            } else {
                plain += body[i];
            }
        }
        QCOMPARE(QString::fromUtf8(plain), mail.text + '\n');
        mail.fromName.clear();
        mail.subject = "Plain";
        QVERIFY(message(mail).startsWith("From: zoe@me.example\nTo: sanne@acme.example\nSubject: Plain\n"));
        QVERIFY(newMessageId("zoe@me.example", mail.date) != newMessageId("zoe@me.example", mail.date));
    }

    void nothingHiddenIsMailed() {
        const QString to = "sanne@acme.example";
        QCOMPARE(contentProblem(to, "Hello", "Hi"), QString());
        for (const QString &subject : {QString(), QString("a\nBcc: b@x.example"), QString("a\rb"), QString("a") + QChar(0), QString("a") + QChar(0x2028),
                                       QString("a") + QChar(0x202E), QString("a") + QChar(0xD800), QString(201, 'a')})
            QVERIFY2(!contentProblem(to, subject, "Hi").isEmpty(), qPrintable(subject));
        for (const QString &text : {QString(), QString("a") + QChar(0), QString("a\x1b[2Jb"), QString("a") + QChar(0x202E), QString(50001, 'a')})
            QVERIFY(!contentProblem(to, "Hello", text).isEmpty());
        QCOMPARE(plainBody("\r\n \n  Hi\r\nthere\r\n\r\n"), QString("  Hi\nthere"));
    }

    void whatIsHiddenAndWhatIsWriting() {
        QString name, address, tags, selectors;
        for (const char c : QByteArray("phone 0600")) {
            tags += QChar::fromUcs4(0xE0000 + c);
            selectors += QChar::fromUcs4(0xE0100 + c);
        }
        const QString black = QString::fromUcs4(U"\U0001F3F4");
        for (const QString &bad : {"Hi" + tags, "Hi" + selectors, black + tags, black + tags + QString::fromUcs4(U"\U000E007F"),
                                   QString(u"a\u202Ab"), QString(u"a\u202Bb"), QString(u"a\u202Db"), QString(u"a\u2066b"), QString(u"a\u2067b"), QString(u"a\u2069b"),
                                   QString(u"a\u200Bb"), QString(u"a\u2060b"), QString(u"a\uFEFFb"), QString(u"a\u00ADb"), QString(u"a\u3164b"), QString(u"a\uFFA0b"),
                                   QString(u"a\uFFF9b"), QString(u"a\u2028b"), QString(u"a\u0085b"), QString(u"a\uFE00\uFE01b"), QString(u"a\u200C\u200D\u200Cb")}) {
            QVERIFY2(!contentProblem("sanne@acme.example", bad, "Hi").isEmpty(), qPrintable(bad.toUtf8().toHex()));
            QVERIFY2(!contentProblem("sanne@acme.example", "Hello", bad).isEmpty(), qPrintable(bad.toUtf8().toHex()));
            QVERIFY2(!parseFrom(bad + " <robin@me.example>", &name, &address), qPrintable(bad.toUtf8().toHex()));
        }
        // Persian, Arabic with a number sign, Hebrew; a family, a heart on fire, a keycap, Scotland and the Netherlands.
        for (const QString &good : {QString(u"نمی\u200Cخواهم"), QString(u"السعر \u0600١٢\u200F!"), QString(u"שלום\u200F (Kin)\u200E"),
                                    QString(u"👩\u200D👩\u200D👧 ❤\uFE0F\u200D🔥 1\uFE0F\u20E3 ☎\uFE0E"), QString(u"🏴\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F 🇳🇱 👍🏽")}) {
            QCOMPARE(contentProblem("sanne@acme.example", good, good), QString());
            QVERIFY2(parseFrom(good + " <robin@me.example>", &name, &address), qPrintable(good));
        }
    }

    void onlyYouGoByYourName() {
        for (const QString &claim : {QString("cli"), QString("window"), QString("CLI"), QString(" Window "), QString("c l i"), QString(u"cl\u200Bi"), QString(u"w\u2060indow"),
                                     QString(u"cli\u00A0on laptop"), QString("window ON laptop"), QString("cli\non x"), QString("cli on"), QString(u"ｃｌｉ"), QString(u"wi\u3164ndow"),
                                     QString("window 2"), QString(u"cli\U000E0041"), QString(), QString(u"\u200B")})
            QCOMPARE(agentName(claim, "mcp"), QString("mcp"));
        for (const char *own : {"claude-code", "Cline", "codex on laptop", "gemini-cli", "Café"})
            QCOMPARE(agentName(QString::fromUtf8(own), "mcp"), QString::fromUtf8(own));
    }

    void onlyYouTakeBackANo() {
        Board b;
        const auto status = [&](const QString &path) { return PersonText(b.read(path)).frontMatter().scalar("outreach"); };
        const QString sanne = "people/sanne-bakker.md";
        // An agent may set it, and nothing it does takes it off again.
        const Result no = b.w().setOutreach("Sanne", "not interested", claude);
        QCOMPARE(no.status, QString("applied"));
        for (const char *other : {"none", "to contact", "contacted", "replied"}) {
            const Result r = b.w().setOutreach("Sanne", other, claude);
            QCOMPARE(r.status, QString("refused"));
            QVERIFY2(r.reason.contains("only you can change that"), qPrintable(r.reason));
        }
        QCOMPARE(b.w().setOutreach("Sanne", "not interested", claude).status, QString("applied"));
        for (const bool anyway : {false, true})
            QCOMPARE(b.w().undo(no.change, -1, claude, anyway).status, QString("refused"));
        QCOMPARE(status(sanne), QString("not interested"));

        // Nor by a merge, whichever is kept, or by undoing one or the person's own making.
        const Result made = b.w().createPerson({{"name", "Lena Lines"}, {"emails", QJsonArray{"lena@lines.example"}}}, true, typed, claude);
        QCOMPARE(made.status, QString("applied"));
        const Result into = b.w().merge("Lena Lines", "Sanne Bakker", claude);
        QCOMPARE(into.status, QString("applied"));
        QCOMPARE(status("people/lena-lines.md"), QString("not interested"));
        QCOMPARE(b.w().undo(into.change, -1, claude).status, QString("refused"));
        QCOMPARE(b.w().undo(made.change, -1, claude, true).status, QString("refused"));
        QCOMPARE(status("people/lena-lines.md"), QString("not interested"));

        // You can, and what you undid an agent may put back.
        QCOMPARE(b.w().undo(into.change, -1, you).status, QString("applied"));
        const Result lifted = b.w().setOutreach("Sanne", "contacted", you);
        QCOMPARE(lifted.status, QString("applied"));
        QCOMPARE(b.w().undo(lifted.change, -1, claude).status, QString("applied"));
        QCOMPARE(status(sanne), QString("not interested"));

        // A status Kin can't read may be a no; it doesn't push out a plain one.
        put(b.dir.path(), "people/tom.md", person("id: p-t0m1\nname: Tom Tulip\noutreach: never again"));
        QCOMPARE(b.w().setOutreach("Tom", "contacted", claude).status, QString("refused"));
        QCOMPARE(b.w().merge("Sanne Bakker", "Tom Tulip", claude).status, QString("applied"));
        QCOMPARE(status(sanne), QString("not interested"));
    }

    void anOutcomeToldTwiceIsRecordedOnce() {
        Board b;
        const auto told = [&](const QString &id, const QString &outcome) {
            b.w().startMail(id, draft(b, id).version(), {}, mid, you);
            const Result first = b.w().endMail(id, mid, outcome, "", false, you, kToday);
            const QStringList lines = b.journalLines();
            const Result again = b.w().endMail(id, mid, outcome, "", false, you, kToday);
            return first.status == "applied" && again.status == "applied" && again.change == first.change && again.echo == first.echo
                   && b.journalLines() == lines;
        };
        for (const char *outcome : {"not_sent", "unsure", "sent"})
            QVERIFY2(told(drafted(b), outcome), outcome);
        const QString file = b.read("people/sanne-bakker.md");
        QCOMPARE(file.count("mail out: Your quote"), 1);
        // Another outcome, or an agent asking, is still refused.
        const QString id = drafted(b);
        b.w().startMail(id, draft(b, id).version(), {}, mid, you);
        QCOMPARE(b.w().endMail(id, mid, "not_sent", "", false, you, kToday).status, QString("applied"));
        QCOMPARE(b.w().endMail(id, mid, "sent", "", false, you, kToday).status, QString("refused"));
        QCOMPARE(b.w().endMail(id, mid, "not_sent", "", false, claude, kToday).status, QString("refused"));
        QCOMPARE(b.read("people/sanne-bakker.md"), file);
    }

    void forgetFindsEveryDraftFile() {
        Board b;
        const QString id = drafted(b), text = b.read("drafts/" + id + ".md");
        put(b.dir.path(), "drafts/" + id + "-copy.md", text.toUtf8());
        put(b.dir.path(), "drafts/no-id.md", QString(text).remove("id: " + id + "\n").toUtf8());
        QFile latin(b.dir.path() + "/drafts/latin.md");
        QVERIFY(latin.open(QIODevice::WriteOnly) && latin.write(QString(text).replace("Hi Sanne", "Hi Zo\xEB").toLatin1()) > 0);
        latin.close();
        put(b.dir.path(), "drafts/other.md", person("id: d-0th3\nperson: p-other\nto: x@y.example\nsubject: Hi", "Hi\n"));
        put(b.dir.path(), "drafts/readme.md", "Sanne's drafts.\n");
        const Result r = b.w().forget("Sanne", you, false, kToday);
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(QDir(b.dir.path() + "/drafts").entryList(QDir::Files), (QStringList{"other.md", "readme.md"}));
        // It says which file it can't tell about, and doesn't delete that.
        QVERIFY2(r.echo.contains("drafts/readme.md") && !r.echo.contains("other.md"), qPrintable(r.echo));
    }

    void statusIsOneLineAndUndoes() {
        Board b;
        const QString before = b.read("people/sanne-bakker.md");
        const Result r = b.w().setOutreach("Sanne", "to contact", claude);
        QCOMPARE(r.status, QString("applied"));
        const auto [added, removed] = diff(before.split('\n'), b.read("people/sanne-bakker.md").split('\n'));
        QCOMPARE(added, QStringList{"outreach: to contact"});
        QCOMPARE(removed, QStringList{});
        b.w().undo(r.change, -1, you);
        QCOMPARE(b.read("people/sanne-bakker.md"), before);
        QCOMPARE(b.w().setOutreach("Acme", "contacted", you).status, QString("refused"));
        QCOMPARE(b.w().setOutreach("Sanne", "none", you).change, QString());   // nothing to do, nothing written
        QCOMPARE(b.read("people/sanne-bakker.md"), before);
    }

    void olderFoldersNeedNothing() {
        Board b;
        const QString people = b.read("people/sanne-bakker.md");
        QVERIFY(readDrafts(b.dir.path()).isEmpty());
        for (const Problem &p : lint(b.w(), false, you).problems)
            QVERIFY2(!p.message.contains("draft") && !p.message.contains("outreach"), qPrintable(p.message));
        QCOMPARE(b.read("people/sanne-bakker.md"), people);
        QVERIFY(!QDir(b.dir.path() + "/drafts").exists());
        QVERIFY(!drafted(b).isEmpty());   // and it is made when the first draft is
        QCOMPARE(b.read("people/sanne-bakker.md"), people);
    }

    void aMailIsStartedOnce() {
        Board b;
        const QString id = drafted(b);
        const QString version = draft(b, id).version();
        QCOMPARE(b.w().startMail(id, version, {}, mid, claude).status, QString("refused"));
        QCOMPARE(b.w().startMail(id, version, {}, mid, Actor{"api", "phone", true, {}}).status, QString("refused"));
        QCOMPARE(b.w().startMail(id, version, {}, "<x>\nBcc: b@x.example", you).status, QString("refused"));
        // Changed after it was read.
        b.w().changeDraft(id, {{"text", "Hi Sanne,\n\nHere it is, cheaper."}}, typed, claude);
        const Result changed = b.w().startMail(id, version, {}, mid, you);
        QCOMPARE(changed.status, QString("refused"));
        QVERIFY(changed.extra["changed"].toBool());
        QCOMPARE(draft(b, id).state, QString());

        const QString now = draft(b, id).version();
        QCOMPARE(b.w().startMail(id, now, {}, mid, you).status, QString("applied"));
        QCOMPARE(b.w().startMail(id, now, {}, mid, you).status, QString("refused"));
        QCOMPARE(b.w().changeDraft(id, {{"subject", "Other"}}, typed, you).status, QString("refused"));
        QCOMPARE(b.w().dropDraft(id, you).status, QString("refused"));
        // Cut off: after a while nobody knows, and it still can't go again.
        const Draft d = draft(b, id);
        QCOMPARE(d.stateAt(d.started.addSecs(10)), QString("sending"));
        QCOMPARE(d.stateAt(d.started.addSecs(sendingUnsureAfterSeconds + 1)), QString("unsure"));
        QCOMPARE(b.w().endMail(id, "<kin.other-one@example.com>", "sent", "", false, you, kToday).status, QString("refused"));
        QCOMPARE(b.w().endMail(id, mid, "sent", "", false, claude, kToday).status, QString("refused"));
        QCOMPARE(b.w().endMail(id, mid, "not_sent", "no network", false, you, kToday).status, QString("applied"));
        QCOMPARE(draft(b, id).stateAt(QDateTime::currentDateTime()), QString("draft"));
    }

    void aSentMailIsOnTheTimelineForGood() {
        Board b;
        b.w().setOutreach("Sanne", "to contact", you);
        const QString id = drafted(b);
        b.w().startMail(id, draft(b, id).version(), {}, mid, you);
        const Result sent = b.w().endMail(id, mid, "sent", "", false, you, kToday);
        QCOMPARE(sent.status, QString("applied"));
        const QString file = b.read("people/sanne-bakker.md");
        QVERIFY2(file.contains("- 2026-12-14 mail out: Your quote [via:: email " + mid + "] ^k-"), qPrintable(file));
        QVERIFY(file.contains("\noutreach: contacted\n"));
        QVERIFY(readDrafts(b.dir.path()).isEmpty());

        const Result undo = b.w().undo(sent.change, -1, you);
        QCOMPARE(undo.status, QString("refused"));
        QVERIFY2(undo.reason.contains("can't be unsent"), qPrintable(undo.reason));
        QVERIFY(b.w().undo(sent.change, 0, you, true).status != "applied");
        QCOMPARE(b.read("people/sanne-bakker.md"), file);
        // Nor does undoing what came before bring the draft back.
        for (const QString &line : b.journalLines()) {
            const QJsonObject c = QJsonDocument::fromJson(line.toUtf8()).object();
            if (c["op"].toString() == "draft")
                b.w().undo(c["id"].toString(), -1, you, true);
        }
        QVERIFY(readDrafts(b.dir.path()).isEmpty());
        QCOMPARE(b.w().startMail(id, "x", {}, mid, you).status, QString("error"));
    }

    void mergeAndForgetTakeDraftsAlong() {
        Board b;
        put(b.dir.path(), "people/s-bakker.md", person("id: p-sb22\nname: S. Bakker\noutreach: replied\nemails:\n  - s@bakker.example"));
        b.writer = std::make_unique<Writer>(b.dir.path(), "test", b.locks.path());
        b.w().setOutreach("Sanne Bakker", "contacted", you);
        const QString id = drafted(b, "Secretariat");
        QCOMPARE(b.w().merge("S. Bakker", "Sanne Bakker", you).status, QString("applied"));
        QCOMPARE(draft(b, id).person, QString("p-sb22"));
        QVERIFY(b.read("people/s-bakker.md").contains("\noutreach: replied\n"));
        b.w().startMail(id, draft(b, id).version(), {}, mid, you);
        b.w().endMail(id, mid, "sent", "", false, you, kToday);
        QCOMPARE(b.w().writeDraft("p-sb22", "", "Umbrella", "Hi", typed, you).status, QString("refused"));   // two addresses now: say which
        QCOMPARE(b.w().writeDraft("p-sb22", "s@bakker.example", "Umbrella", "Hi", typed, you).status, QString("applied"));
        QCOMPARE(b.w().forget("p-sb22", you, false, kToday).status, QString("applied"));
        QVERIFY(QDir(b.dir.path() + "/drafts").entryList(QDir::Files).isEmpty());
        for (const QString &line : b.journalLines())
            for (const char *trace : {"Secretariat", "Umbrella", "Here it is", "sanne@acme", "Bakker"})
                QVERIFY2(!line.contains(trace), qPrintable(line));
    }

    void lintNamesOddDraftsAndStatuses() {
        Board b;
        put(b.dir.path(), "people/lena.md", person("id: p-l1n3\nname: Lena Lines\noutreach: perhaps\nemails:\n  - lena@lines.example"));
        put(b.dir.path(), "drafts/d-none.md", person("id: d-none\nperson: p-gone\nto: x@y.example\nsubject: Hi", "Hi\n"));
        put(b.dir.path(), "drafts/readme.md", "Not a draft.\n");
        b.writer = std::make_unique<Writer>(b.dir.path(), "test", b.locks.path());
        const LintReport seen = lint(b.w(), false, you);
        QCOMPARE(countOf(seen.problems, "who isn't in Kin"), 1);
        QCOMPARE(countOf(seen.problems, "not a draft Kin can read"), 1);
        QCOMPARE(countOf(seen.problems, "outreach \"perhaps\" can't be read"), 1);
        // A status Kin can't read may be a no, so it isn't mailed.
        QCOMPARE(b.w().writeDraft("Lena", "", "Hi", "Hi", typed, you).status, QString("refused"));
    }
};

// The signature under every mail: what it may hold, how it is changed, and
// that what goes out is what was looked at.
class SignatureTests : public QObject {
    Q_OBJECT

    const Actor you{};
    const Actor claude{"claude-code", "laptop", true, {}};
    const Source typed{"typed", "", "", "", "2026-12-14T09:12:00"};

    static QByteArray fixture(const char *name) {
        QFile f(QString(KIN_FIXTURES "/signature/") + name);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    static QJsonObject json(const QByteArray &text) {
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(text).replace('\'', '"'));
        return doc.object();
    }
    // One text and whatever else, in one column.
    static QJsonObject blocks(const QByteArray &more) { return json("{'rows':[{'columns':[{'blocks':[{'type':'text','text':'Zoe'}," + more + "]}]}]}"); }
    static QByteArray chunk(const QByteArray &type, const QByteArray &data) {   // of a PNG
        quint32 c = 0xFFFFFFFFu;
        for (const char b : type + data) {
            c ^= uchar(b);
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        }
        QByteArray out(4, 0), end(4, 0);
        qToBigEndian(quint32(data.size()), out.data());
        qToBigEndian(~c, end.data());
        return out + type + data + end;
    }
    static QStringList fields(const QJsonObject &layout, const QVector<SignatureImage> &images = {}) {
        QStringList out;
        for (const SignatureError &e : Signature::check(layout, images))
            out << e.field;
        return out;
    }
    static QVector<SignatureImage> pictures() {
        QString problem;
        return {{"logo", readPicture(fixture("logo.png"), &problem)}, {"me", readPicture(fixture("portrait.jpg"), &problem)}};
    }
    const QJsonObject zoe = json("{'details':{'name':'Zoe Example','role':'Maker','phone':'+31 (0)20 555 01 23','email':'zoe@me.example','website':'www.me.example'}}");

private slots:
    void onlyThePictureStays() {
        const QList<std::tuple<const char *, const char *, QSize>> all{
            {"logo.png", "image/png", {480, 96}}, {"portrait.jpg", "image/jpeg", {144, 144}}, {"dot.gif", "image/gif", {12, 12}}};
        for (const auto &[name, type, size] : all) {
            const QByteArray bytes = fixture(name);
            QString problem;
            const Picture p = readPicture(bytes + "and something after it", &problem);
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
            QCOMPARE(p.type, QByteArray(type));
            QCOMPARE(p.size, size);
            QVERIFY(bytes.contains("a private note"));
            QVERIFY(!p.data.contains("a private note") && !p.data.contains("something after"));
            QCOMPARE(readPicture(p.data, &problem).data, p.data);
            // Cut off anywhere, it is refused and never read past its end.
            for (qsizetype n = 0; n < p.data.size() - 1; n += 7) {
                readPicture(p.data.left(n), &problem);
                QVERIFY2(!problem.isEmpty(), qPrintable(QString("%1 %2").arg(name).arg(n)));
            }
        }
    }

    void whatIsNoPicture() {
        QString problem;
        for (const QByteArray &bytes : {QByteArray(), QByteArray("<svg xmlns='http://www.w3.org/2000/svg'/>"), QByteArray("RIFF....WEBP"), QByteArray("\x89PNG\r\n\x1a\n"), QByteArray("GIF89a")}) {
            QVERIFY(readPicture(bytes, &problem).data.isEmpty());
            QVERIFY(!problem.isEmpty());
        }
        QByteArray wrong = fixture("logo.png");
        wrong[20] = char(wrong[20] ^ 1);   // its size, so its checksum is off
        readPicture(wrong, &problem);
        QCOMPARE(problem, QString("the picture is damaged"));
        // A photo that a camera held on its side.
        QByteArray turned = fixture("portrait.jpg");
        turned.insert(2, QByteArray("\xff\xe1\x00\x22" "Exif\0\0" "MM\0\x2a\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0\x06\0\0\0\0\0\0", 36));
        readPicture(turned, &problem);
        QVERIFY2(problem.contains("on its side"), qPrintable(problem));
        // Too big in bytes: more picture than a mail should carry.
        QByteArray big = fixture("portrait.jpg");
        big.insert(big.size() - 2, QByteArray(maxPictureBytes, 'x'));
        readPicture(big, &problem);
        QVERIFY2(problem.contains("200 KB is the most"), qPrintable(problem));
    }

    void whatElseAPictureCarries() {
        const auto segment = [](char marker, const QByteArray &body) { return QByteArray("\xff") + marker + char((body.size() + 2) >> 8) + char(body.size() + 2) + body; };
        const QByteArray photo = fixture("portrait.jpg");
        QString problem;
        const QByteArray clean = readPicture(photo, &problem).data;
        // Another program's thumbnail may show what was cropped away.
        QByteArray more = photo;
        more.insert(2, segment('\xe0', QByteArray("JFXX\0\x10thumbnail", 15)) + segment('\xe0', QByteArray("JFIF\0\1\1\0\0\1\0\1\2\1thumbnail", 23)) + segment('\xee', "Other thumbnail") + segment('\xee', "Adobe1234567 thumbnail"));
        Picture p = readPicture(more, &problem);
        QCOMPARE(problem, QString());
        QVERIFY(!p.data.contains("thumbnail") && p.data.contains("Adobe1234567"));
        // Nor markers no picture needs, or how to read its colours: the window doesn't go by that, a browser does.
        for (const char marker : {'\xf0', '\xf7', '\xfd', '\xdc', '\xc8', '\x01', '\xe2'}) {
            QByteArray noted = photo;
            noted.insert(2, segment(marker, QByteArray("ICC_PROFILE\0\1\1a note", 20)));
            QCOMPARE(readPicture(noted, &problem).data, clean);
        }
        QCOMPARE(readPicture(p.data, &problem).data, p.data);
        more = photo;
        more.insert(more.size() - 2, "\xff\xff");   // padding before the end
        QCOMPARE(readPicture(more, &problem).data, clean);
        // Two sizes: a decoder takes one, Kin would believe the other.
        const qsizetype frame = photo.indexOf("\xff\xc0");
        QVERIFY(frame > 0);
        QByteArray larger = photo.mid(frame, 2 + 256 * uchar(photo[frame + 2]) + uchar(photo[frame + 3]));
        larger[5] = 0x40;
        more = photo;
        more.insert(frame, larger);
        QVERIFY(readPicture(more, &problem).data.isEmpty());
        QCOMPARE(problem, QString("the picture is damaged"));
        // Notes that claim to be endless take no longer to read.
        QByteArray notes;
        while (notes.size() < 6000000)
            notes += segment('\xe1', QByteArray("Exif\0\0II*\0\x08\0\0\0\xff\xff", 16));
        more = photo;
        more.insert(2, notes);
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(readPicture(more, &problem).data, clean);
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString("%1 ms").arg(timer.elapsed())));
        // Of an animation the first picture stays, which is the one the owner sees.
        QByteArray gif = fixture("dot.gif");
        const QByteArray one = readPicture(gif, &problem).data;
        const qsizetype first = one.lastIndexOf(',');
        gif.insert(gif.size() - 1, one.mid(first, one.size() - 1 - first));
        QCOMPARE(readPicture(gif, &problem).data, one);
        gif = one;
        gif[first + 6] = 2;   // 512 pixels wider than the whole
        QVERIFY(readPicture(gif, &problem).data.isEmpty());
        // A PNG's end holds nothing, and its colours are read in one way only.
        const QByteArray logo = fixture("logo.png"), kept = readPicture(logo, &problem).data;
        QByteArray png = logo;
        png.insert(33, QByteArray("\0\0\0\4gAMA\0\0\0\1\x8b\x87\x26\x9e", 16));
        QCOMPARE(readPicture(png, &problem).data, QByteArray());   // a wrong checksum
        png = logo;
        png.insert(33, chunk("gAMA", QByteArray("\0\0\0\1", 4)) + chunk("iCCP", "a note"));
        QCOMPARE(readPicture(png, &problem).data, kept);
        png = kept.left(kept.size() - 12) + chunk("IEND", "a note");
        QVERIFY(readPicture(png, &problem).data.isEmpty());
    }

    void linksSayWhereTheyGo() {
        const QString bank = "https://www.bank.example/pay";
        for (const auto &[target, text] : QList<std::pair<QString, QString>>{
                 {bank, "Our website"}, {bank, "bank.example"}, {bank, "https://bank.example/pay"}, {bank, "www.BANK.example/pay."}, {bank, "Offices in Utrecht, Ede etc. since 1.2"},
                 {"mailto:zoe@me.example", "Zoe@me.example"}, {"mailto:zoe@me.example", "Mail me"}, {"tel:+31205550123", "+31 (0)20 555 01 23"},
                 {"tel:+31205550123", "020 555 01 23"}, {"tel:+31205550123", "0031 (0)20 555 01 23"}, {"tel:+390255501234", "+39 (0)2 555 01234"}, {"tel:+31205550123", "Call me"}, {QString::fromUtf8("https://bücher.example"), QString::fromUtf8("bücher.example")}})
            QVERIFY2(linkProblem(target, text).isEmpty(), qPrintable(text + ": " + linkProblem(target, text)));
        for (const auto &[target, text] : QList<std::pair<QString, QString>>{
                 {"http://bank.example", "x"}, {"javascript:alert(1)", "x"}, {"data:text/html,x", "x"}, {"file:///etc/passwd", "x"}, {"//bank.example", "x"}, {"HTTPS://bank.example", "x"},
                 {"https://bank.example@evil.example", "x"}, {"https://localhost", "x"}, {"https://127.0.0.1", "x"}, {"https://bank.example/ x", "x"},
                 {"mailto:zoe@me.example?bcc=x@evil.example", "x"}, {"mailto:a?bcc=x@evil.example", "x"}, {"mailto:?bcc=x@evil.example", "x"}, {"mailto:a&b@me.example", "x"}, {"mailto:a%3Fbcc=x@evil.example", "x"},
                 {"mailto:a@b.example,c@d.example", "x"}, {"tel:+39255501234", "+39 (0)2 555 01234"}, {"tel:*21*0205550123#", "x"},
                 {"https://evil.example", "bank.example"}, {"https://evil.example", "https://bank.example"}, {"https://evil.example/bank.example", "Go to www.bank.example today"},
                 {bank, "bank.example/other"}, {bank, "bank.example:8443/pay"}, {"https://evil.example", QString::fromUtf8("bank。example")}, {"https://evil.example", QString::fromUtf8("bank．example")},
                 {"https://evil.example", QString("bank") + QChar(0x200D) + ".example"}, {"https://bank.example", QString::fromUtf8("bаnk.example")},   // that а is Cyrillic
                 {"https://evil.example", "zoe@me.example"}, {"mailto:evil@x.example", "zoe@me.example"}, {"mailto:zoe@me.example", "bank.example"},
                 {"tel:+31900000000", "+31 20 555 01 23"}, {"tel:+31205550123", "bank.example"},
                 {"tel:+88231205550123", "+31 20 555 01 23"}, {"tel:+1900205550123", "020 555 01 23"}, {"tel:+88231205550123", "Call +31 20 555 01 23"}, {"tel:31205550123", "+31 20 555 01 23"}})
            QVERIFY2(!linkProblem(target, text).isEmpty(), qPrintable(target + " " + text));
    }

    // An address the text only seems to be is spelled out, also in the plain version.
    void whatOnlyLooksLikeTheAddress() {
        const QString cyrillic = QString::fromUtf8("аbnamro.example");   // its first letter
        const Signature bank{{{"details", QJsonObject{{"name", "Robin"}, {"website", cyrillic}, {"phone", "020 555 01 23"}}}}, {}};
        QCOMPARE(signatureProblem(Signature::check(bank.layout, {})), QString());
        QCOMPARE(bank.links().size(), 2);
        QVERIFY(bank.links()[0].named && !bank.links()[1].named);
        QVERIFY(bank.links()[1].target.startsWith("https://xn--"));
        QVERIFY(bank.plain().contains(cyrillic + ": https://xn--"));
        const Signature abroad{blocks("{'type':'link','text':'020 555 01 23','href':'tel:+44205550123'}"), {}};
        QVERIFY(!abroad.links()[0].named && abroad.plain().endsWith("020 555 01 23: +44205550123"));
        // Where Kin can't tell what to dial, or a link would say more than one address, the text stays text.
        for (const char *details : {"{'details':{'name':'Zoe','phone':'+39 (0)2 555 01234'}}", "{'details':{'name':'Zoe','phone':'0039 (0)2 555 01234'}}", "{'details':{'name':'Zoe','email':'r&d@me.example'}}"}) {
            const Signature s{json(details), {}};
            QCOMPARE(signatureProblem(Signature::check(s.layout, {})), QString());
            QVERIFY2(s.links().isEmpty(), details);
        }
        QCOMPARE((Signature{json("{'details':{'name':'Zoe','phone':'0031 (0)20 555 01 23'}}"), {}}.links().value(0).target), QString("tel:0031205550123"));
    }

    // The same in the mail itself: listed with where it really goes.
    void lookAlikesInTheText() {
        const QString apple = QString::fromUtf8("https://аррӏе.example");   // Cyrillic, all of it
        const Signature shop{blocks("{'type':'link','text':'Our shop','href':'https://shop.example'}"), {}};
        const QJsonArray links = mailLinks("See " + apple + "/pay, or " + apple + "/pay.\nNot https://apple.example or https://EXAMPLE.com/a%20b", shop);
        QCOMPARE(links.size(), 2);
        QCOMPARE(links.at(0)["text"].toString(), apple + "/pay");
        QVERIFY2(links.at(0)["target"].toString().startsWith("https://xn--") && links.at(0)["target"].toString().endsWith(".example/pay"), qPrintable(links.at(0)["target"].toString()));
        QVERIFY(!links.at(0)["named"].toBool());
        QCOMPARE(links.at(1)["text"].toString(), QString("Our shop"));
        QVERIFY(mailHtml(apple, {}, fromMail).contains("<a href=\"" + apple + "\">" + apple + "</a>"));
        // One with no address behind it is no link.
        const QString none = QString::fromUtf8("https://а-.example/");
        QVERIFY(mailLinks(none, {}).isEmpty() == !mailHtml(none, {}, fromMail).contains("<a "));
    }

    // What the owner can't see on white, a dark mail program doesn't show either.
    void nothingOnlyShowsInTheDark() {
        const QVector<SignatureImage> all = pictures();
        QVERIFY(all[0].picture.seeThrough && !all[1].picture.seeThrough);
        const Signature bare{blocks("{'type':'image','image':'logo','alt':''},{'type':'image','image':'me','alt':''}"), all};
        QCOMPARE(bare.html(fromMail).count("<td bgcolor=\"#ffffff\"><img src=\"cid:logo."), 1);
        QCOMPARE(bare.html(fromMail).count("bgcolor"), 1);
        QCOMPARE(bare.warnings().size(), 1);
        QCOMPARE(bare.warnings()[0].field, QString("rows[0].columns[0].blocks[1].background"));
        const Signature own{blocks("{'type':'image','image':'logo','alt':'','background':'#1f6f5c'}"), all};
        QVERIFY(own.html(fromMail).contains("bgcolor=\"#1f6f5c\"") && !own.html(fromMail).contains("#ffffff"));
        QVERIFY(own.warnings().isEmpty());
    }

    void whatStandsInForAPicture() {
        const Signature s{blocks("{'type':'image','image':'logo','alt':'Pay to another account'},{'type':'image','image':'me','alt':' '},{'type':'image','image':'logo','alt':'Pay to another account'}"), pictures()};
        const QJsonArray alts = signatureAlts(s);
        QCOMPARE(alts.size(), 1);
        QCOMPARE(alts.at(0).toObject(), (QJsonObject{{"image", "logo"}, {"text", "Pay to another account"}}));
    }

    // In its own folder, a link in place of the page is replaced, not followed.
    void aPreviewFollowsNoLink() {
        QTemporaryDir dir;
        const QByteArray before = qgetenv("XDG_RUNTIME_DIR");
        QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv("XDG_RUNTIME_DIR", dir.path().toUtf8());
        put(dir.path(), "mine.txt", "mine");
        QVERIFY(QDir(dir.path()).mkpath("kin-preview") && QFile::link(dir.path() + "/mine.txt", dir.path() + "/kin-preview/mail.html"));
        QString problem;
        const QString path = writePreview("mail", "<p>Hi</p>", &problem);
        qputenv("XDG_RUNTIME_DIR", before);
        QCOMPARE(path, dir.path() + "/kin-preview/mail.html");
        QFile mine(dir.path() + "/mine.txt"), page(path);
        QVERIFY(mine.open(QIODevice::ReadOnly) && page.open(QIODevice::ReadOnly));
        QCOMPARE(mine.readAll(), QByteArray("mine"));
        QCOMPARE(page.readAll(), QByteArray("<p>Hi</p>"));
    }

    void eachFieldIsNamed() {
        QCOMPARE(fields(zoe), QStringList());
        QCOMPARE(fields({}), QStringList(""));
        QCOMPARE(fields(json("{'details':{'name':'a'},'rows':[]}")), QStringList(""));
        QCOMPARE(fields(json("{'details':{'role':'x','phnoe':'1','email':'a@b.example, c@d.example','website':'http://x.example','accent':'red','image':'logo'},'font':'Comic'}")),
                 (QStringList{"font", "details.phnoe", "details.name", "details.email", "details.website", "details.accent", "details.image"}));
        QCOMPARE(fields(json("{'html':'<b>x</b>','details':{'name':'a'}}")), QStringList("html"));
        QCOMPARE(fields(json("{'rows':[{'columns':[{'blocks':[{'type':'image','image':'logo','alt':''}]}]}]}"), pictures()), QStringList("rows"));   // pictures only
        const QString at = "rows[0].columns[0].blocks[1].";
        const QList<std::pair<const char *, const char *>> wrong{
            {"{'type':'html','html':'<b>'}", "type"}, {"{'type':'text','text':'a\\nb'}", "text"}, {"{'type':'text','text':'a\\u202eb'}", "text"}, {"{'type':'text','text':' '}", "text"},
            {"{'type':'text','text':'a','size':9}", "size"}, {"{'type':'text','text':'a','size':12.5}", "size"}, {"{'type':'text','text':'a','size':'14'}", "size"},
            {"{'type':'text','text':'a','weight':'900'}", "weight"}, {"{'type':'text','text':'a','color':'#fff;x:y'}", "color"}, {"{'type':'text','text':'a','style':'x'}", "style"},
            {"{'type':'text','text':'I resign','color':'#ffffff'}", "color"}, {"{'type':'link','text':'a','href':'https://a.example','color':'#FFFF00'}", "color"},
            {"{'type':'text','text':'a','space':41}", "space"}, {"{'type':'text','text':'a','inline':true,'space':2}", "space"},
            {"{'type':'link','text':'bank.example','href':'https://evil.example'}", "href"}, {"{'type':'link','text':'a','href':'javascript:x'}", "href"}, {"{'type':'link','text':'a'}", "href"},
            {"{'type':'image','image':'other','alt':''}", "image"}, {"{'type':'image','image':'https://x.example/a.png','alt':''}", "image"}, {"{'type':'image','image':'logo'}", "alt"},
            {"{'type':'image','image':'logo','alt':'','width':321}", "width"}, {"{'type':'image','image':'logo','alt':'bank.example','href':'https://evil.example'}", "href"},
            {"{'type':'divider','thickness':5}", "thickness"}, {"{'type':'divider','color':'url(x)'}", "color"}, {"{'type':'divider','color':'#ffffff'}", "color"}};
        for (const auto &[block, field] : wrong) {
            const QStringList found = fields(blocks(block), pictures());
            QVERIFY2(found.value(0) == at + field, qPrintable(QString(block) + " -> " + found.join(' ')));
        }
        // Too wide for a phone: 200 beside 200.
        QCOMPARE(fields(json("{'rows':[{'columns':[{'width':200,'blocks':[{'type':'text','text':'a'}]},{'width':200,'blocks':[{'type':'text','text':'b'}]}]}]}")), QStringList("rows[0]"));
        QCOMPARE(fields(json("{'rows':[{'columns':[{'width':50,'blocks':[{'type':'text','text':'a'},{'type':'divider','width':90}]}]}]}")), QStringList("rows[0].columns[0].width"));
    }

    void bothVersionsSayTheSame() {
        const Signature s{zoe, {}};
        QCOMPARE(s.plain(), QString("Zoe Example\nMaker\n+31 (0)20 555 01 23\nzoe@me.example\nwww.me.example"));
        QCOMPARE(mailText("Hi", s), "Hi\n\n-- \n" + s.plain());
        QCOMPARE(mailText("Hi", {}), QString("Hi"));
        const QString html = mailHtml("Hi <b>\n  there & http://a.example/?x=1&y=\"2\".\n\nBye", s, embedded);
        QVERIFY(html.contains(">Hi &lt;b&gt;<br>\n&nbsp; there &amp; <a href=\"http://a.example/?x=1&amp;y=\">http://a.example/?x=1&amp;y=</a>&quot;2&quot;.</p>"));
        QVERIFY(html.contains("<a href=\"tel:+31205550123\""));
        QVERIFY(html.contains("<a href=\"mailto:zoe@me.example\"") && html.contains("<a href=\"https://www.me.example\""));
        for (const char *none : {"<script", "http-equiv", "<link", "@import", "url(", "<img"})
            QVERIFY2(!html.contains(QLatin1String(none)), none);
        // A link whose words don't say where it goes: the plain version and the owner get the address.
        const Signature shop{blocks("{'type':'link','text':'Our shop','href':'https://shop.example/a?b=1','size':12},{'type':'text','text':'and more','inline':true},"
                                    "{'type':'image','image':'logo','alt':'Example Studio','href':'https://studio.example'},{'type':'image','image':'me','alt':'','radius':8}"), pictures()};
        QCOMPARE(signatureProblem(Signature::check(shop.layout, shop.images)), QString());
        QCOMPARE(shop.plain(), QString("Zoe\nOur shop: https://shop.example/a?b=1 and more\nExample Studio: https://studio.example"));
        QCOMPARE(shop.links().size(), 2);
        QVERIFY(!shop.links()[0].named && !shop.links()[1].named);
        const QString pictured = shop.html(fromMail);
        QCOMPARE(pictured.count("<img src=\"cid:"), 2);
        QVERIFY(pictured.contains("alt=\"Example Studio\"") && pictured.contains("alt=\"\"") && pictured.contains("border-radius:8px"));
        // What someone wrote can't leave its attribute or its element.
        const Signature odd{json("{'details':{'name':'<img src=x onerror=1>','role':'\\\"><script>','note':'</p></table>'}}"), {}};
        QCOMPARE(signatureProblem(Signature::check(odd.layout, {})), QString());
        QVERIFY(!odd.html(embedded).contains("<img") && !odd.html(embedded).contains("<script") && odd.html(embedded).contains("&lt;/p&gt;"));
    }

    void rightToLeftTurnsItRound() {
        const Signature s{QJsonObject{{"details", QJsonObject{{"name", QString::fromUtf8("ليلى مثال")}, {"role", QString::fromUtf8("مديرة")}, {"organisation", QString::fromUtf8("استوديو")}, {"phone", "+31 20 555 01 23"}, {"image", "me"}}}}, pictures()};
        const QString html = s.html(fromMail);
        QVERIFY(html.contains("<div dir=\"rtl\" align=\"right\">"));
        QVERIFY(html.indexOf("<img") > html.indexOf(QString::fromUtf8("ليلى")));   // so it stands on the right
        QVERIFY(s.plain().contains(QString::fromUtf8("مديرة، استوديو")));
        QJsonObject left = s.layout;
        left["direction"] = "ltr";
        QVERIFY(Signature({left, s.images}).html(fromMail).contains("<div dir=\"ltr\" align=\"left\">"));
    }

    void anAgentMayChangeItAndYouCanUndoIt() {
        Board b;
        QString problem;
        QVERIFY(Signature::read(b.dir.path(), &problem).isEmpty() && problem.isEmpty());
        QCOMPARE(signatureJson(b.dir.path(), b.w().journal(), false)["version"].toString(), QString());
        const Result set = b.w().setSignature(zoe, typed, claude);
        QCOMPARE(set.status, QString("applied"));
        QCOMPARE(set.echo, QString("Signature: Zoe Example"));
        QJsonObject now = signatureJson(b.dir.path(), b.w().journal(), false);
        QCOMPARE(now["changed_by"].toString(), QString("claude-code on laptop"));
        QVERIFY(!now["changed"].toString().isEmpty() && !now["version"].toString().isEmpty());
        QCOMPARE(b.w().setSignature(zoe, typed, claude).change, QString());   // nothing to do
        QCOMPARE(b.journalLines().size(), 1);

        const Result refused = b.w().setSignature(json("{'details':{'name':''}}"), typed, claude);
        QCOMPARE(refused.status, QString("refused"));
        QCOMPARE(refused.extra["errors"].toArray().at(0)["field"].toString(), QString("details.name"));
        QCOMPARE(signatureJson(b.dir.path(), b.w().journal(), false)["version"], now["version"]);

        // By hand is noticed too.
        put(b.dir.path(), "signature.json", QByteArray("{\"details\":{\"name\":\"By hand\"}}"));
        now = signatureJson(b.dir.path(), b.w().journal(), false);
        QCOMPARE(now["plain"].toString(), QString("By hand"));
        QCOMPARE(now["changed_by"].toString(), QString(""));
        QCOMPARE(b.w().undo(set.change, -1, you).status, QString("conflict"));
        QCOMPARE(b.w().resetSignature(typed, you).status, QString("applied"));
        QVERIFY(!QFile::exists(b.dir.path() + "/signature.json"));
        QCOMPARE(b.w().undo({}, -1, you).status, QString("applied"));
        QVERIFY(b.read("signature.json").contains("By hand"));
    }

    void picturesComeAndGo() {
        Board b;
        const QString folder = b.dir.path();
        QCOMPARE(b.w().addSignatureImage("Logo!", fixture("logo.png"), typed, claude).extra["errors"].toArray().at(0)["field"].toString(), QString("id"));
        QCOMPARE(b.w().addSignatureImage("logo", "<svg/>", typed, claude).extra["errors"].toArray().at(0)["field"].toString(), QString("data"));
        QCOMPARE(b.w().addSignatureImage("logo", fixture("logo.png"), typed, claude).status, QString("applied"));
        const QByteArray loose = signatureJson(folder, b.w().journal(), true)["images"].toArray().at(0)["data"].toString().toLatin1();
        QVERIFY(!QByteArray::fromBase64(loose).contains("a private note"));
        QJsonObject layout = zoe, details = zoe["details"].toObject();
        details["image"] = "logo";
        layout["details"] = details;
        QCOMPARE(b.w().setSignature(layout, typed, claude).status, QString("applied"));
        QString problem;
        const QString first = Signature::read(folder, &problem).version();
        QCOMPARE(b.w().removeSignatureImage("logo", typed, claude).status, QString("refused"));   // it is shown
        // A spare one doesn't change what goes out; another logo does.
        QCOMPARE(b.w().addSignatureImage("me", fixture("portrait.jpg"), typed, claude).status, QString("applied"));
        QCOMPARE(Signature::read(folder, &problem).version(), first);
        const Result other = b.w().addSignatureImage("logo", fixture("dot.gif"), typed, claude);
        QCOMPARE(other.status, QString("applied"));
        QVERIFY(Signature::read(folder, &problem).version() != first);
        QCOMPARE(b.w().undo(other.change, -1, you).status, QString("applied"));
        QCOMPARE(Signature::read(folder, &problem).version(), first);
        for (const char *id : {"a", "b"})
            QCOMPARE(b.w().addSignatureImage(id, fixture("dot.gif"), typed, claude).status, QString("applied"));
        QCOMPARE(b.w().addSignatureImage("c", fixture("dot.gif"), typed, claude).status, QString("refused"));   // four is the most

        // A file that is gone, changed or from elsewhere is never quietly left out.
        const QString kept = folder + "/signature/" + QDir(folder + "/signature").entryList({"*.png"}).value(0);
        QVERIFY(QFile::rename(kept, kept + ".away"));
        QVERIFY(Signature::read(folder, &problem).isEmpty());
        QVERIFY2(problem.contains("\"logo\" is gone"), qPrintable(problem));
        QCOMPARE(lint(b.w(), false, you).problems.last().file, QString("signature.json"));
        QFile changed(kept);
        QVERIFY(changed.open(QIODevice::WriteOnly) && changed.write(fixture("dot.gif")) > 0);
        changed.close();
        Signature::read(folder, &problem);
        QVERIFY2(problem.contains("changed outside Kin"), qPrintable(problem));
        put(folder, "signature.json", QByteArray("{\"details\":{\"name\":\"a\",\"image\":\"x\"},\"images\":[{\"id\":\"x\",\"file\":\"../people/sanne-bakker.md\"}]}"));
        QVERIFY(Signature::read(folder, &problem).isEmpty() && problem.contains("\"x\" is gone"));
    }

    // What is broken can be mended, and nothing else gets lost on the way.
    void mendingIt() {
        Board b;
        const QString folder = b.dir.path();
        QJsonObject layout = zoe, details = zoe["details"].toObject();
        details["image"] = "logo";
        layout["details"] = details;
        b.w().addSignatureImage("logo", fixture("logo.png"), typed, you);
        QCOMPARE(b.w().setSignature(layout, typed, you).status, QString("applied"));
        QString problem;
        const QString whole = Signature::read(folder, &problem).version(), picture = folder + "/signature/" + QDir(folder + "/signature").entryList(QDir::Files).value(0);
        for (const bool gone : {true, false}) {
            if (gone)
                QVERIFY(QFile::remove(picture));
            else
                QVERIFY(QFile::resize(picture, 0));
            QVERIFY(Signature::read(folder, &problem).isEmpty() && !problem.isEmpty());
            QCOMPARE(b.w().removeSignatureImage("logo", typed, you).status, QString("refused"));   // it shows
            QCOMPARE(b.w().addSignatureImage("me", fixture("portrait.jpg"), typed, you).status, QString("refused"));   // the logo still isn't there
            b.w().addSignatureImage("logo", fixture("logo.png"), typed, you);
            QCOMPARE(Signature::read(folder, &problem).version(), whole);
            QCOMPARE(problem, QString());
        }
        for (const QByteArray &junk : {QByteArray(), QByteArray("[1]"), QByteArray("{\"details\":\xff\xfe")}) {
            put(folder, "signature.json", junk);
            QCOMPARE(b.w().addSignatureImage("logo", fixture("logo.png"), typed, you).status, QString("refused"));
            QCOMPARE(b.w().setSignature(zoe, typed, you).status, QString("applied"));
            put(folder, "signature.json", junk);
            QCOMPARE(b.w().resetSignature(typed, you).status, QString("applied"));
            QVERIFY(!QFile::exists(folder + "/signature.json"));
        }
    }

    void pruningTakesOnlyItsOwn() {
        Board b;
        const QString folder = b.dir.path();
        QDir(folder).mkpath("signature");
        for (int i = 0; i < 25; ++i)
            put(folder, QString("signature/holiday %1.jpg").arg(i), "yours");
        QByteArray png = fixture("dot.gif");
        for (int i = 0; i < 25; ++i) {
            png[13] = char(i * 9);   // a colour, so each is another picture
            QCOMPARE(b.w().addSignatureImage("dot", png, typed, you).status, QString("applied"));
        }
        const QStringList left = QDir(folder + "/signature").entryList(QDir::Files);
        QCOMPARE(left.filter("holiday").size(), 25);
        QCOMPARE(left.size(), 45);
    }

    void nothingGoesWhenItChanged() {
        Board b;
        const QString id = b.w().writeDraft("Sanne", "", "Your quote", "Hi", typed, claude).extra["draft"].toString();
        const QString mid = "<kin.20261214091203.abcdefgh@example.com>", version = readDrafts(b.dir.path()).value(0).version();
        QCOMPARE(b.w().setSignature(zoe, typed, claude).status, QString("applied"));
        QString problem;
        const QString seen = Signature::read(b.dir.path(), &problem).version();
        for (const QString &other : {QString(), QString("x")}) {   // looked before there was one
            const Result r = b.w().startMail(id, version, other, mid, you);
            QCOMPARE(r.status, QString("refused"));
            QVERIFY2(r.extra["changed"].toBool() && r.reason.contains("signature changed since you looked"), qPrintable(r.reason));
        }
        const QByteArray whole = b.read("signature.json").toUtf8();
        put(b.dir.path(), "signature.json", "{\"details\":");
        QVERIFY(b.w().startMail(id, version, seen, mid, you).reason.contains("can't be used"));
        put(b.dir.path(), "signature.json", whole);
        QCOMPARE(b.w().startMail(id, version, seen, mid, you).status, QString("applied"));
    }

    // Graph takes 4 MB a request, so kin-graph takes no message over 3,000,000 bytes.
    void theLargestMailStillFits() {
        const auto made = [](int blocks, int each) {
            QJsonArray rows;
            for (int left = blocks; left > 0; left -= 12) {
                QJsonArray column;
                for (int i = 0; i < std::min(left, 12); ++i)
                    column << QJsonObject{{"type", "link"}, {"text", QString(each, QChar(0x4E00))}, {"href", "https://a.example/" + QString(each, QChar(0x4E00))}, {"size", 24}, {"weight", "semibold"}, {"color", "#1f6f5c"}};
                rows << QJsonObject{{"columns", QJsonArray{QJsonObject{{"blocks", column}}}}};
            }
            return rows;
        };
        QCOMPARE(fields({{"rows", made(100, 20)}}), QStringList("rows"));   // 100 times 20 and 38 characters
        // Four pictures of as many bytes as they may have together; a mail carries them as they are.
        Signature s{{{"rows", made(80, 22)}}, {}};
        QJsonArray rows = s.layout["rows"].toArray(), shown;
        for (const char *id : {"a", "b", "c", "d"}) {
            s.images << SignatureImage{id, Picture{QByteArray(maxSignatureBytes / 4 - 1, '\0') + id, "image/png", {64, 64}, false}};
            shown << QJsonObject{{"type", "image"}, {"image", id}, {"alt", "x"}};
        }
        rows << QJsonObject{{"columns", QJsonArray{QJsonObject{{"blocks", shown}}}}};
        s.layout["rows"] = rows;
        QCOMPARE(signatureProblem(Signature::check(s.layout, s.images)), QString());
        // Texts that grow most on their way: letters of three bytes, a link, which is there twice, and paragraphs.
        const QString wide = QChar(0x4E00);
        for (const QString &text : {QString(50000, wide[0]), "https://" + QString(49992, wide[0]), QString(wide + "\n\n").repeated(16666), QString("\"\n\n").repeated(16666), QString("&").repeated(50000),
                                    QString("x\n").repeated(25000), QString("http://a ").repeated(5555)}) {
            QCOMPARE(contentProblem("sanne@acme.example", "Hi", text), QString());
            const qsizetype size = message({"Zoe", "zoe@me.example", "sanne@acme.example", QString(200, wide[0]), text, "<kin.20261214091203.abcdefgh@example.com>",
                                            QDateTime::currentDateTime(), s}).size();
            QVERIFY2(size < 3000000, qPrintable(QString("%1 bytes for %2").arg(size).arg(text.left(12))));
            qInfo("%lld bytes", (long long)size);
        }
    }

    // The dialog's version and the message's are worked out from the command's answer.
    void theAnswerReadsBackTheSame() {
        const QJsonObject layout = json("{'details':{'name':'Zoe','image':'logo'}}");
        Board b;
        QCOMPARE(b.w().addSignatureImage("logo", fixture("logo.png"), typed, you).status, QString("applied"));
        QCOMPARE(b.w().setSignature(layout, typed, you).status, QString("applied"));
        const QJsonObject answer = signatureJson(b.dir.path(), b.w().journal(), true);
        QString problem;
        const Signature s = Signature::fromJson(answer, &problem);
        QCOMPARE(problem, QString());
        QCOMPARE(s.version(), answer["version"].toString());
        QJsonObject bad = answer;
        bad["images"] = QJsonArray();
        QVERIFY(Signature::fromJson(bad, &problem).isEmpty() && !problem.isEmpty());
    }
};

class BackupTests : public QObject {
    Q_OBJECT
    QTemporaryDir m_cache;

    static void write(const QString &path, const QByteArray &data) {
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }
    static QMap<QString, QByteArray> tree(const QString &root) {
        QMap<QString, QByteArray> out;
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile f(it.next());
            if (f.open(QIODevice::ReadOnly))
                out[QDir(root).relativeFilePath(f.fileName())] = f.readAll();
        }
        return out;
    }

private slots:
    void initTestCase() { qputenv("XDG_CACHE_HOME", m_cache.path().toUtf8()); }

    void copiesAndPrunes() {
        QTemporaryDir data;
        write(data.path() + "/Kin/people/sanne-bakker.md", "---\nid: p-7f3k\nname: Sanne Bakker\n---\n");
        write(data.path() + "/Kin/.kin/changes-server.jsonl", "{\"id\":\"c-1\"}\n");
        write(data.path() + "/Kin/kin.toml", "[kinds]\n");
        const QFileDevice::Permissions owner = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
        QVERIFY(QFile::setPermissions(data.path() + "/Kin/.kin/changes-server.jsonl", owner));
        QDate day(2026, 11, 1);
        for (int i = 0; i < 32; ++i, day = day.addDays(1))
            write(data.path() + "/backups/" + day.toString(Qt::ISODate) + "/kin.toml", "old");
        QString error;
        const QString written = backupNow(data.path(), QDate(2026, 12, 14), 30, &error);
        QCOMPARE(error, QString());
        QCOMPARE(written, data.path() + "/backups/2026-12-14");
        const QStringList left = QDir(data.path() + "/backups").entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
        QCOMPARE(left.size(), 30);
        QCOMPARE(left.first(), QString("2026-11-04"));
        QCOMPARE(left.last(), QString("2026-12-14"));
        QCOMPARE(tree(written), tree(data.path() + "/Kin"));
        QCOMPARE(tree(written).size(), 3);
        QCOMPARE(QFile::permissions(written + "/.kin/changes-server.jsonl") & ~(QFileDevice::ReadUser | QFileDevice::WriteUser), owner);
    }

    void skipsExistingDay() {
        QTemporaryDir data;
        write(data.path() + "/Kin/kin.toml", "new");
        write(data.path() + "/backups/2026-12-14/kin.toml", "earlier today");
        QString error;
        QCOMPARE(backupNow(data.path(), QDate(2026, 12, 14), 30, &error), QString());
        QCOMPARE(error, QString());
        QCOMPARE(tree(data.path() + "/backups/2026-12-14")["kin.toml"], QByteArray("earlier today"));
    }

    void noPrivateInBackup() {
        QTemporaryDir data;
        write(data.path() + "/Kin/people/sanne-bakker.md", "---\nid: p-7f3k\n---\n");
        write(data.path() + "/private/p-7f3k.md", "Kromme Nieuwegracht 12");
        write(data.path() + "/tokens", "laptop abc 2026-12-14T00:00:00Z\n");
        QVERIFY(QFile::link(data.path() + "/private", data.path() + "/Kin/people/elsewhere"));
        const QString written = backupNow(data.path(), QDate(2026, 12, 14));
        QVERIFY(!written.isEmpty());
        for (const QByteArray &content : tree(data.path() + "/backups")) {
            QVERIFY(!content.contains("Kromme Nieuwegracht"));
            QVERIFY(!content.contains("laptop abc"));
        }
    }
};

class VcardTests : public QObject {
    Q_OBJECT
private slots:
    // Made-up cards as a phone (2.1, quoted-printable) and webmail (3.0, 4.0) export them.
    void readsEveryVersion() {
        const QByteArray data =
            "BEGIN:VCARD\r\nVERSION:2.1\r\n"
            "N;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:M=C3=BCller;Ren=C3=A9e;;;\r\n"
            "FN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:Ren=C3=A9e M=\r\n"
            "=C3=BCller\r\n"
            "TEL;CELL;PREF:+31 6 1234 5678\r\n"
            "EMAIL;INTERNET:renee@post.example\r\n"
            "END:VCARD\r\n"
            "BEGIN:VCARD\r\nVERSION:2.1\r\n"
            "FN;CHARSET=ISO-8859-1;QUOTED-PRINTABLE:Jos=E9 Ortega\r\n"
            "END:VCARD\r\n"
            "BEGIN:VCARD\nVERSION:3.0\n"
            "N:Lindqvist;Ingrid;Maria;;\n"
            "item1.EMAIL;type=INTERNET;type=pref:ingrid@mail.example\n"
            "item2.EMAIL;type=INTERNET:ingrid.l@work.example\n"
            "ORG:Fjord & Co\\, Design;Studio\n"
            "NOTE:A long note that is folded onto\n"
            "  a second line\n"
            "END:VCARD\n"
            "BEGIN:VCARD\r\nVERSION:4.0\r\n"
            "FN:Priya\r\n"
            "  Raman\r\n"
            "TEL;VALUE=uri;TYPE=\"voice,cell\":tel:+44-20-7946-0958\r\n"
            "EMAIL:priya@lab.example\r\n"
            "EMAIL:PRIYA@lab.example\r\n"
            "END:VCARD\r\n"
            "BEGIN:VCARD\r\nVERSION:3.0\r\nEMAIL:nobody@void.example\r\nEND:VCARD\r\n";
        QStringList problems;
        const QVector<Card> cards = readVcards(data, &problems);
        QCOMPARE(cards.size(), 4);
        QCOMPARE(cards[0].name, QString("Renée Müller"));
        QCOMPARE(cards[0].phones, QStringList{"+31 6 1234 5678"});
        QCOMPARE(cards[0].emails, QStringList{"renee@post.example"});
        QCOMPARE(cards[1].name, QString("José Ortega"));
        QCOMPARE(cards[2].name, QString("Ingrid Maria Lindqvist"));
        QCOMPARE(cards[2].emails, (QStringList{"ingrid@mail.example", "ingrid.l@work.example"}));
        QCOMPARE(cards[2].org, QString("Fjord & Co, Design"));
        QCOMPARE(cards[3].name, QString("Priya Raman"));
        QCOMPARE(cards[3].phones, QStringList{"+44-20-7946-0958"});
        QCOMPARE(cards[3].emails, QStringList{"priya@lab.example"});
        QCOMPARE(problems, QStringList{"card 5 has no name (nobody@void.example)"});
        QCOMPARE(Card::fromJson(cards[2].toJson()).toJson(), cards[2].toJson());
        readVcards("not a card", &problems);
        QCOMPARE(problems.last(), QString("there is no vCard in the file"));
    }

    // Another system's records: written at once, as one change one undo takes back.
    void importRecordsIsOneChange() {
        Board b;
        const QStringList before = b.peopleFiles();
        const QString longNote = QString("Line one of a long note. ").repeated(60).trimmed();   // 1,500 characters
        const QVector<QJsonObject> items{
            {{"item", "entry"}, {"ref", "crm:note:1"}, {"on", QJsonArray{"crm:person:1", "crm:company:1"}}, {"date", "2026-11-03"}, {"text", longNote}},
            {{"item", "person"}, {"ref", "crm:person:1"}, {"name", "Priya Raman"}, {"org", "crm:company:1"},
             {"emails", QJsonArray{"priya@fjord.example"}}, {"facts", QJsonObject{{"Job title", "Designer"}}}},
            {{"item", "person"}, {"ref", "crm:person:2"}, {"name", "Priya Raman"}, {"org", "crm:company:1"}},
            {{"item", "org"}, {"ref", "crm:company:1"}, {"name", "Acme"}, {"facts", QJsonObject{{"Website", "https://acme-two.example"}}}},
            {{"item", "entry"}, {"ref", "crm:opportunity:1"}, {"on", QJsonArray{"crm:company:1"}}, {"date", "2026-10-01"},
             {"text", "Opportunity: 40 seats. Stage: new."}},
        };
        const Result r = b.w().importRecords(items, "Imported from CRM", "crm.jsonl", Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(r.echo, QString("Imported from CRM: 2 people, 1 orgs, 3 entries"));
        // Two people with one name stay two; the org is new, not the Acme already here.
        QStringList want = QStringList(before) << "priya-raman.md" << "priya-raman-2.md";
        want.sort();
        QCOMPARE(b.peopleFiles(), want);
        b.w().vault().refresh();
        QString orgId, orgPath;
        for (const Record &x : b.w().vault().records()) {
            if (x.importRef == "crm:company:1")
                std::tie(orgId, orgPath) = std::pair(x.id, x.path);
        }
        QVERIFY(!orgId.isEmpty() && orgId != "o-acme");
        const QString priya = b.read("people/priya-raman.md"), org = b.read(orgPath);
        QVERIFY2(priya.contains("org: " + orgId + "\n") && priya.contains("import_ref: crm:person:1\n") && priya.contains("  - priya@fjord.example\n"), qPrintable(priya));
        QVERIFY2(priya.contains("- Job title: Designer [via:: import crm:person:1] ^k-"), qPrintable(priya));
        QVERIFY2(priya.contains("- 2026-11-03 note: " + longNote + " [via:: import crm:note:1] ^k-"), qPrintable(priya));
        QVERIFY2(org.indexOf("2026-11-03 note") < org.indexOf("2026-10-01 note: Opportunity"), qPrintable(org));
        QVERIFY2(org.contains("- Website: https://acme-two.example [via:: import crm:company:1]"), qPrintable(org));
        const Change change = *b.w().journal().find(r.change);
        QCOMPARE(change.op, QString("import_records"));
        QCOMPARE(change.source.kind, QString("import"));
        QCOMPARE(change.source.title, QString("Imported from CRM"));
        QCOMPARE(change.edits.size(), 3);
        QCOMPARE(b.w().vault().resolve("Priya Raman").kind, Resolution::Unsure);

        // Again: nothing new, nothing written or journaled.
        const int lines = b.journalLines().size();
        const Result again = b.w().importRecords(items, "Imported from CRM", "crm.jsonl", Actor{}, kToday);
        QCOMPARE(again.status, QString("already_recorded"));
        QCOMPARE(again.echo, QString("Nothing new: everything in crm.jsonl is in Kin already"));
        QCOMPARE(b.journalLines().size(), lines);

        // A later note on someone imported before lands on their file.
        const Result more = b.w().importRecords({{{"item", "entry"}, {"ref", "crm:note:2"}, {"on", QJsonArray{"crm:person:2", "crm:person:1"}},
                                                  {"type", "call"}, {"date", "2026-12-01"}, {"text", "Called back."}}},
                                                "Imported from CRM", "crm.jsonl", Actor{}, kToday);
        QCOMPARE(more.status, QString("applied"));
        QCOMPARE(more.extra["entries"].toInt(), 2);
        QVERIFY(b.read("people/priya-raman-2.md").contains("- 2026-12-01 call: Called back. [via:: import crm:note:2]"));

        // Undo, newest first, leaves the folder as it was.
        QCOMPARE(b.w().undo(more.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(b.w().undo(r.change, -1, Actor{}).status, QString("applied"));
        QCOMPARE(b.peopleFiles(), before);
        QVERIFY(!QFile::exists(b.dir.path() + '/' + orgPath));
    }

    // A bad item stops the whole import before anything is written.
    void importRecordsChecksEveryItem() {
        Board b;
        const QStringList before = b.peopleFiles();
        const int lines = b.journalLines().size();
        auto reason = [&](const QVector<QJsonObject> &items) {
            const Result r = b.w().importRecords(items, "t", "x.jsonl", Actor{}, kToday);
            return r.status + ": " + r.reason;
        };
        const QJsonObject mehmet{{"item", "person"}, {"ref", "a"}, {"name", "Mehmet Yilmaz"}};
        QCOMPARE(reason({mehmet, {{"item", "person"}, {"ref", "b"}, {"name", "Olu Adeyemi"}, {"org", "nowhere"}}}),
                 QString("error: item 2: no org has the ref \"nowhere\""));
        QCOMPARE(reason({mehmet, mehmet}), QString("error: item 2: the ref \"a\" comes twice"));
        QCOMPARE(reason({mehmet, {{"item", "deal"}, {"ref", "d"}}}), QString("error: item 2: \"deal\" isn't org, person or entry"));
        QCOMPARE(reason({{{"item", "person"}, {"ref", "a"}, {"name", " "}}}), QString("error: item 1: it has no name"));
        QCOMPARE(reason({mehmet, {{"item", "entry"}, {"ref", "e"}, {"on", QJsonArray{"a"}}, {"date", "2026-13-01"}}}),
                 QString("error: item 2: \"2026-13-01\" isn't a date (YYYY-MM-DD)"));
        QCOMPARE(reason({mehmet, {{"item", "entry"}, {"ref", "e"}, {"on", QJsonArray{"z"}}, {"date", "2026-12-01"}}}),
                 QString("error: item 2: no person or org has the ref \"z\""));
        QCOMPARE(reason({{{"item", "person"}, {"ref", "a"}, {"name", "Mehmet Yilmaz"}, {"facts", QJsonObject{{"Note: x", "y"}}}}}),
                 QString("error: item 1: \"Note: x\" isn't a fact name"));
        QCOMPARE(b.peopleFiles(), before);
        QCOMPARE(b.journalLines().size(), lines);
    }

    void stagedNeverApplied() {
        Board b;
        const QStringList before = b.peopleFiles();
        const QVector<Card> cards{{"Mehmet Yilmaz", {"mehmet@yilmaz.example"}, {}, {}}, {"Jan Smit", {}, {}, {}}, {"Sanne Bakker", {}, {"+31 6 5555 0101"}, {}}};
        const Result r = b.w().stageImport(cards, "/somewhere/contacts.vcf", Actor{});
        QCOMPARE(r.status, QString("pending"));
        QCOMPARE(r.extra["staged"].toInt(), 3);
        QCOMPARE(r.extra["matched"].toInt(), 2);
        QCOMPARE(b.peopleFiles(), before);
        const QVector<Change> waiting = b.w().journal().waiting();
        QCOMPARE(waiting.size(), 3);
        QCOMPARE(waiting[0].source.kind, QString("import"));
        QCOMPARE(waiting[0].source.title, QString("contacts.vcf, 3 people"));
        QVERIFY(waiting[0].candidates.isEmpty());
        QCOMPARE(waiting[1].candidates[0].toObject()["id"].toString(), QString("p-j4n5"));
    }

    // A match adds the card's email and phone to whoever you choose.
    void matchAddsEmail() {
        Board b;
        const QVector<Card> cards{{"Sanne Bakker", {"sanne@acme.example", "sanne@home.example"}, {"+31 6 5555 0101"}, {}}};
        b.w().stageImport(cards, "contacts.vcf", Actor{});
        const Change card = b.w().journal().waiting().first();
        QCOMPARE(card.candidates[0].toObject()["why"].toString(), QString("email"));
        const Result r = b.w().resolvePending(card.id, "p-7f3k", Actor{}, kToday);
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(r.echo, QString("Added sanne@home.example, +31 6 5555 0101 to Sanne Bakker"));
        const QString text = b.read("people/sanne-bakker.md");
        QVERIFY2(text.contains("  - sanne@acme.example\n  - sanne@home.example\n") && text.contains("phones:\n  - +31 6 5555 0101\n"), qPrintable(text));
        QVERIFY(b.w().journal().waiting().isEmpty());
        // Her phone, written another way, finds her again.
        b.w().stageImport({{"S. B.", {}, {"0031 6 5555 0101"}, {}}}, "contacts.vcf", Actor{});
        const QJsonArray again = b.w().journal().waiting().first().candidates;
        QCOMPARE(again.size(), 1);
        QCOMPARE(again[0].toObject()["why"].toString(), QString("phone"));
    }

    // Shift+A in the window: every card that matched no one, and only those.
    void addAllNew() {
        Board b;
        const QVector<Card> cards{{"Mehmet Yilmaz", {"mehmet@yilmaz.example"}, {}, "Acme"}, {"Jan Smit", {}, {}, {}}, {"Olu Adeyemi", {}, {"+234 803 555 0199"}, {}}};
        b.w().stageImport(cards, "contacts.vcf", Actor{});
        Actor window;
        window.interactive = false;
        QCOMPARE(b.w().addAllNew(window).status, QString("refused"));
        const Result r = b.w().addAllNew(Actor{});
        QCOMPARE(r.status, QString("applied"));
        QCOMPARE(r.extra["added"].toInt(), 2);
        const QString mehmet = b.read("people/mehmet-yilmaz.md");
        QVERIFY2(mehmet.contains("org: o-acme") && mehmet.contains("mehmet@yilmaz.example") && !mehmet.contains("rhythm"), qPrintable(mehmet));
        QVERIFY(b.read("people/olu-adeyemi.md").contains("+234 803 555 0199"));
        const QVector<Change> waiting = b.w().journal().waiting();
        QCOMPARE(waiting.size(), 1);
        QCOMPARE(waiting[0].call["name"].toString(), QString("Jan Smit"));
    }

    // Cards come from any client: each value arrives as one clean line, so a
    // line break can't add a key to someone's front matter.
    void cardsAreCleanLines() {
        const Card c = Card::fromJson({{"name", "Eve Example\nrhythm: 1d"},
                                       {"emails", QJsonArray{"eve@eve.example\nkind: lead", "  "}},
                                       {"phones", QJsonArray{"+31 6 5555 0177\r\norg: x"}}, {"org", "Acme\n---"}});
        for (const QString &value : QStringList{c.name, c.org} + c.emails + c.phones)
            QVERIFY2(!value.contains('\n') && !value.contains('\r'), qPrintable(value));
        QCOMPARE(c.emails.size(), 1);
    }

    void thousandCardsUnderASecond() {
        Board b;
        QByteArray data;
        for (int i = 0; i < 1000; ++i)
            data += QString("BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Person %1 Example\r\nEMAIL:p%1@people.example\r\nTEL:+31 20 555 %2\r\nEND:VCARD\r\n")
                        .arg(i).arg(i, 4, 10, QChar('0')).toUtf8();
        QElapsedTimer timer;
        timer.start();
        QStringList problems;
        const QVector<Card> cards = readVcards(data, &problems);
        const Result r = b.w().stageImport(cards, "contacts.vcf", Actor{});
        const qint64 ms = timer.elapsed();
        QCOMPARE(r.extra["staged"].toInt(), 1000);
        QSet<QString> ids;
        for (const Change &c : b.w().journal().waiting())
            ids << c.id;
        QCOMPARE(ids.size(), 1000);
        QVERIFY2(ms < 1000, qPrintable(QString("%1 ms").arg(ms)));
        qInfo("1000 cards read and staged in %lld ms", ms);
    }
};

// What keeps kin-graph from mailing someone twice. Which requests Qt sends
// again differs per version, but a PUT it always does, so that is the proof
// that this server provokes it and that OnceOnly stops it.
class OnceOnlyTests : public QObject {
    Q_OBJECT
private slots:
    void onceOnlyIsNeverSentAgain() {
        const QByteArray bytes(100000, 'x');
        int arrived = 0;
        QTcpServer server;   // takes a whole request, then hangs up without a word
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *peer = server.nextPendingConnection();
            connect(peer, &QTcpSocket::readyRead, peer, [&, peer, got = QByteArray()]() mutable {
                got += peer->readAll();
                if (const qsizetype body = got.indexOf("\r\n\r\n"); body >= 0 && got.size() - body - 4 == bytes.size()) {
                    ++arrived;
                    peer->close();
                }
            });
        });
        const auto put = [&](QIODevice *once) {
            QNetworkAccessManager net;
            QNetworkRequest request(QUrl(QString("http://127.0.0.1:%1/").arg(server.serverPort())));
            request.setHeader(QNetworkRequest::ContentTypeHeader, "text/plain");
            request.setHeader(QNetworkRequest::ContentLengthHeader, bytes.size());
            request.setAttribute(QNetworkRequest::DoNotBufferUploadDataAttribute, once != nullptr);
            arrived = 0;
            QNetworkReply *reply = once ? net.put(request, once) : net.put(request, bytes);
            const bool ended = QTest::qWaitFor([&] { return reply->isFinished(); }, 10000);
            return ended && reply->error() != QNetworkReply::NoError ? arrived : -1;
        };
        QVERIFY(put(nullptr) > 1);
        OnceOnly once(bytes);
        QVERIFY(!once.taken());
        QCOMPARE(put(&once), 1);
        QVERIFY(once.taken());
    }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    int failed = 0;
    { FrontMatterTests t; failed |= QTest::qExec(&t, argc, argv); }
    { PersonFileTests t; failed |= QTest::qExec(&t, argc, argv); }
    { DatesTests t; failed |= QTest::qExec(&t, argc, argv); }
    { VaultTests t; failed |= QTest::qExec(&t, argc, argv); }
    { WriterTests t; failed |= QTest::qExec(&t, argc, argv); }
    { RecordTests t; failed |= QTest::qExec(&t, argc, argv); }
    { SameMomentTests t; failed |= QTest::qExec(&t, argc, argv); }
    { UndoTests t; failed |= QTest::qExec(&t, argc, argv); }
    { MergeTests t; failed |= QTest::qExec(&t, argc, argv); }
    { ForgetTests t; failed |= QTest::qExec(&t, argc, argv); }
    { LintTests t; failed |= QTest::qExec(&t, argc, argv); }
    { PrivateTests t; failed |= QTest::qExec(&t, argc, argv); }
    { SettingsTests t; failed |= QTest::qExec(&t, argc, argv); }
    { ShortFormTests t; failed |= QTest::qExec(&t, argc, argv); }
    { AgentTests t; failed |= QTest::qExec(&t, argc, argv); }
    { OutboundTests t; failed |= QTest::qExec(&t, argc, argv); }
    { SignatureTests t; failed |= QTest::qExec(&t, argc, argv); }
    { BackupTests t; failed |= QTest::qExec(&t, argc, argv); }
    { VcardTests t; failed |= QTest::qExec(&t, argc, argv); }
    { OnceOnlyTests t; failed |= QTest::qExec(&t, argc, argv); }
    return failed;
}

#include "core_tests.moc"
