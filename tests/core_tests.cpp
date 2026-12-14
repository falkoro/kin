// The core without a window: files, writes, undo, the server's parts.
// Every person here is made up; every address uses an .example domain.
#include <QtTest>

#include "frontmatter.h"

namespace {

QStringList L(const char *text) { return QString::fromUtf8(text).split('\n'); }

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

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    int failed = 0;
    { FrontMatterTests t; failed |= QTest::qExec(&t, argc, argv); }
    return failed;
}

#include "core_tests.moc"
