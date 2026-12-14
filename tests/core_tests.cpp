// The core without a window: files, writes, undo, the server's parts.
// Every person here is made up; every address uses an .example domain.
#include <QtTest>

#include "dates.h"
#include "frontmatter.h"
#include "personfile.h"
#include "vault.h"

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
        QCOMPARE(namesOf(jan.candidates), QStringList({"Jan Smit", "Jan de Vries"}));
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

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    int failed = 0;
    { FrontMatterTests t; failed |= QTest::qExec(&t, argc, argv); }
    { PersonFileTests t; failed |= QTest::qExec(&t, argc, argv); }
    { DatesTests t; failed |= QTest::qExec(&t, argc, argv); }
    { VaultTests t; failed |= QTest::qExec(&t, argc, argv); }
    return failed;
}

#include "core_tests.moc"
