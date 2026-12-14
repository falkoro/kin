// The core without a window: files, writes, undo, the server's parts.
// Every person here is made up; every address uses an .example domain.
#include <QtTest>

#include "dates.h"
#include "frontmatter.h"
#include "personfile.h"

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

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    int failed = 0;
    { FrontMatterTests t; failed |= QTest::qExec(&t, argc, argv); }
    { PersonFileTests t; failed |= QTest::qExec(&t, argc, argv); }
    { DatesTests t; failed |= QTest::qExec(&t, argc, argv); }
    return failed;
}

#include "core_tests.moc"
