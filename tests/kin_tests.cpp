#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "backend.h"
#include "dispatch.h"
#include "filepicker.h"
#include "nonetwork.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

bool copyTree(const QString &from, const QString &to) {
    QDir().mkpath(to);
    for (const QFileInfo &info : QDir(from).entryInfoList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        const QString target = to + "/" + info.fileName();
        if (info.isDir() ? !copyTree(info.filePath(), target) : !QFile::copy(info.filePath(), target))
            return false;
    }
    return true;
}

// [mail] set to a mail program that only writes down what it gets, in `folder`.
void fakeMail(ClientSettings &settings, const QString &folder) {
    QDir().mkpath(folder);
    settings.mailFrom = "Robin Example <robin@me.example>";
    settings.mailCommand = "python3 \"" KIN_FIXTURES "/../fake_sendmail.py\" \"" + folder + '"';
}

QList<QJsonObject> sentMails(const QString &folder) {
    QList<QJsonObject> mails;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.json"}, QDir::Files, QDir::Name))
        mails << readCatalog(info.filePath());
    return mails;
}

// The board fixture in a temp folder, with its private file, and a window
// backend on it in local mode.
struct Board {
    QTemporaryDir dir;
    QString folder = dir.path() + "/Kin", state = dir.path() + "/state", privateDir = dir.path() + "/private";
    std::unique_ptr<Backend> backend;
    QElapsedTimer made;   // since the backend was made, for the first-frame time
    ClientSettings settings;
    explicit Board(bool fixture = true, bool mail = false) {
        if (fixture) {
            copyTree(KIN_FIXTURES "/board", folder);
            copyTree(KIN_FIXTURES "/board-private", privateDir);
        }
        settings.agent = dir.path() + "/no-agent";
        if (mail)
            fakeMail(settings, dir.path() + "/mail");
        made.start();
        backend = std::make_unique<Backend>(Dispatch(settings, {}, folder, dir.path() + "/locks"), state, privateDir,
                                            QDate(2026, 12, 14), KIN_BINARY);
        // The opener and the job runner write down what they were given.
        for (const QString &fake : {QString("opener"), QString("runner")}) {
            write(dir.path() + "/" + fake, "#!/bin/sh\necho \"$@\" >> '" + dir.path().toUtf8() + "/" + fake.toUtf8() + ".log'\n");
            QFile::setPermissions(dir.path() + "/" + fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        backend->setOpener(dir.path() + "/opener");
        backend->setRunner(dir.path() + "/runner");
    }
    QString log(const QString &fake) const {
        QFile f(dir.path() + "/" + fake + ".log");
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
    QString id(const QString &name) const {
        for (const QVariant &p : backend->people())
            if (p.toMap()["name"].toString() == name)
                return p.toMap()["id"].toString();
        return {};
    }
    QList<QJsonObject> mails() const { return sentMails(dir.path() + "/mail"); }
    // A draft in the outbox, written from the window: its id.
    QString draftTo(const QString &name, const QString &subject, const QString &text) {
        if (!QTest::qWaitFor([&] { return !id(name).isEmpty(); }, 5000))
            return {};
        backend->saveDraft(id(name), {}, {}, subject, text);
        (void)QTest::qWaitFor([&] { return !backend->drafts().isEmpty(); }, 5000);
        return backend->drafts().value(0).toMap()["id"].toString();
    }
    QString file(const QString &name) const {
        QFile f(folder + "/" + name);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
};

// A throwaway kin serve on loopback with the board's people, a fresh device
// token, and a window backend that talks to it. It has config folders of its
// own, so nothing reaches a real Kin.
struct Served {
    QTemporaryDir dir;
    QProcess server;
    QString url;
    std::unique_ptr<Backend> backend;
    QElapsedTimer made;
    bool start(const QString &edit = {}, bool mail = false) {
        const QString data = dir.path() + "/data";
        if (!copyTree(KIN_FIXTURES "/board", data + "/Kin"))
            return false;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (const char *name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
            env.insert(name, dir.path() + "/xdg");
        env.remove("KIN_DIR");
        env.remove("KIN_SERVER");
        QProcess add;
        add.setProcessEnvironment(env);
        add.start(KIN_BINARY, {"token", "add", "laptop", "--data", data});
        if (!add.waitForFinished(10000) || add.exitCode() != 0)
            return false;
        const QString token = QString::fromUtf8(add.readAllStandardOutput()).trimmed();
        server.setProcessEnvironment(env);
        server.start(KIN_BINARY, {"serve", "--data", data, "--port", "0"});
        static const QRegularExpression listening("Listening on (http://\\S+)");
        QString banner;
        while (url.isEmpty() && server.waitForReadyRead(10000)) {
            banner += QString::fromUtf8(server.readAllStandardOutput());
            url = listening.match(banner).captured(1);
        }
        if (url.isEmpty())
            return false;
        write(dir.path() + "/opener", "#!/bin/sh\necho \"$@\" >> '" + dir.path().toUtf8() + "/opener.log'\n");
        QFile::setPermissions(dir.path() + "/opener", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        ClientSettings settings;
        settings.server = url;
        settings.edit = edit;
        settings.agent = dir.path() + "/no-agent";
        if (mail)
            fakeMail(settings, dir.path() + "/mail");
        made.start();
        backend = std::make_unique<Backend>(Dispatch(settings, token, {}, dir.path() + "/locks"), dir.path() + "/state",
                                            dir.path() + "/private", QDate(2026, 12, 14), KIN_BINARY);
        return true;
    }
    QString log() const {
        QFile f(dir.path() + "/opener.log");
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }
    ~Served() {
        server.terminate();
        server.waitForFinished(5000);
    }
};

// The desktop's file chooser, answered by the test.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    int opened = 0;
    void openContacts() override { ++opened; }
};

// Main.qml on a backend, failing on any QML warning.
struct Window {
    NoNetwork noNetwork;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;
    Window(Translator &translator, Theme &theme, Backend &backend, bool network = false) {
        if (!network)
            engine.setNetworkAccessManagerFactory(&noNetwork);
        QObject::connect(&engine, &QQmlEngine::warnings, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        if (!engine.rootObjects().isEmpty())
            window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    }
    QQuickItem *find(const QString &name) const { return item(window->contentItem(), name); }
};

// Opens Main.qml on a backend and waits for the first frame with its people
// on it: milliseconds since the backend was made, or -1.
qint64 firstFrame(Backend &backend, const QElapsedTimer &made) {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Window w(translator, theme, backend);
    qint64 at = -1;
    if (!w.window)
        return at;
    QObject::connect(w.window, &QQuickWindow::frameSwapped, w.window, [&] {
        if (at < 0 && backend.loaded() && backend.peopleCount() > 0)
            at = made.elapsed();
    });
    (void)QTest::qWaitFor([&] { return at >= 0; }, 10000);
    return at;
}

// The real window on the board fixture, active, with a temp language and theme.
struct Open {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Board board;
    std::unique_ptr<Window> w;
    explicit Open(bool fixture = true, bool mail = false) : board(fixture, mail) { QCoreApplication::installTranslator(&translator); }
    ~Open() { QCoreApplication::removeTranslator(&translator); }
    bool start(bool network = false) {
        if (!QTest::qWaitFor([this] { return board.backend->loaded(); }, 10000))
            return false;
        w = std::make_unique<Window>(translator, theme, *board.backend, network);
        if (!w->window || !QTest::qWaitForWindowExposed(w->window))
            return false;
        w->window->requestActivate();
        return QTest::qWaitForWindowActive(w->window);
    }
    QObject *root() const { return w->window; }
    int page() const { return w->window->property("page").toInt(); }
    void key(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) { QTest::keyClick(w->window, key, modifiers); }
    void key(char key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) { QTest::keyClick(w->window, key, modifiers); }
    void type(const QString &text) {
        for (const QChar c : text)
            QTest::keyClick(w->window, c.toLatin1());
    }
    // Opens someone from People, the way a person does: / and the name.
    bool openPerson(const QString &name) {
        key('/');
        type(name);
        if (!QTest::qWaitFor([this, name] {
                const QVariantList found = board.backend->found();
                return !found.isEmpty() && found[0].toMap()["name"].toString() == name;
            }, 5000))
            return false;
        key(Qt::Key_Return);
        return QTest::qWaitFor([this, name] { return board.backend->person().value("name").toString() == name; }, 5000);
    }
};

} // namespace

class KinTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        qputenv("KIN_TODAY", "2026-12-14");
        qputenv("TZ", "Europe/Amsterdam");
        // Also when an agent runs the tests: the window is its owner's, unless a test says otherwise.
        qunsetenv("CLAUDECODE");
        qunsetenv("KIN_ACTOR");
    }

    void themeReadable() {
        // Catppuccin Latte's accent and yellow are too light to read as text
        // on its background; the theme darkens them until they do.
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "background = \"#eff1f5\"\nforeground = \"#4c4f69\"\n"
                                                         "accent = \"#1e66f5\"\nyellow = \"#df8e1d\"\n"));
        Theme latte(dir.path());
        QVERIFY(latte.light());
        for (const QColor &ground : {latte.background(), latte.pane()}) {
            QVERIFY2(Theme::contrast(latte.accentText(), ground) >= 4.5, qPrintable(latte.accentText().name()));
            QVERIFY2(Theme::contrast(latte.secondary(), ground) >= 4.5, qPrintable(latte.secondary().name()));
            QVERIFY2(Theme::contrast(latte.marker(), ground) >= 3.0, qPrintable(latte.marker().name()));
        }

        QTemporaryDir night;
        QVERIFY(QDir(night.path()).mkpath("theme"));
        QVERIFY(write(night.path() + "/theme/colors.toml", "background = \"#1a1b26\"\nforeground = \"#a9b1d6\"\n"
                                                           "accent = \"#7aa2f7\"\nlighter_background = \"#24283b\"\n"));
        Theme tokyo(night.path());
        QCOMPARE(tokyo.accentText(), QColor("#7aa2f7"));
        QCOMPARE(tokyo.pane(), QColor("#24283b"));
    }

    void themeFollowsTheTextSize() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        Theme theme(dir.path());
        QCOMPARE(theme.textSize(), 12);
        QVERIFY(write(dir.path() + "/shell.toml", "[font]\nbase-size = 15\n"));
        QTRY_COMPARE(theme.textSize(), 15);
    }

    void todayModelMatchesBoard() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        const QVariantList owed = board.backend->owed();
        QCOMPARE(owed.size(), 9);
        QStringList late;
        for (const QVariant &o : owed)
            late << o.toMap()["person"].toMap()["name"].toString() + " " + o.toMap()["late_days"].toString();
        QCOMPARE(late.mid(0, 5), (QStringList{"Amara Okafor 5", "Wouter Bos 4", "Pieter de Vries 3", "Ingrid Larsen 2", "Yara Haddad 1"}));
        QCOMPARE(board.backend->quiet().size(), 4);
        const QVariantList review = board.backend->review();
        QCOMPARE(review.size(), 3);
        QCOMPARE(review[0].toMap()["kind"].toString(), QString("waiting"));
        QCOMPARE(review[0].toMap()["candidates"].toList().size(), 2);
        // The two changes from Daniel's mail are one group; Sanne's sentence the other, newest first.
        QCOMPARE(review[1].toMap()["sentence"].toString(), QString("Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan."));
        QCOMPARE(review[1].toMap()["items"].toList().size(), 3);
        const QVariantMap fact = review[1].toMap()["items"].toList()[2].toMap();
        QCOMPARE(fact["key"].toString(), QString("Wants"));
        QCOMPARE(fact["value"].toString(), QString("quote for 40 seats"));
        QCOMPARE(fact["was"].toString(), QString("about 25 seats"));
        QCOMPARE(review[2].toMap()["changes"].toStringList().size(), 2);
        QCOMPARE(board.backend->peopleCount(), 17);
        QCOMPARE(board.backend->where(), board.folder);
    }

    void doneTicksOnlyThatLine() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        const QString before = board.file("people/amara-okafor.md");
        board.backend->done("p-amara", "k-suvq");
        QTRY_COMPARE(board.backend->owed().size(), 8);
        const QString after = board.file("people/amara-okafor.md");
        QCOMPARE(after.count("[x]"), before.count("[x]") + 1);
        QCOMPARE(after.size(), before.size());
        // Your own action isn't news on Today.
        QCOMPARE(board.backend->review().size(), 3);
        QVERIFY(board.backend->canUndo());
    }

    void undoAndRedo() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        const QString before = board.file("people/amara-okafor.md");
        board.backend->done("p-amara", "k-suvq");
        QTRY_COMPARE(board.backend->owed().size(), 8);
        board.backend->undoLast();
        QTRY_COMPARE(board.backend->owed().size(), 9);
        QCOMPARE(board.file("people/amara-okafor.md"), before);
        QVERIFY(board.backend->canRedo());
        board.backend->redo();
        QTRY_COMPARE(board.backend->owed().size(), 8);
        QVERIFY(board.backend->canUndo());
        QVERIFY(!board.backend->canRedo());
    }

    void chooseSettlesPending() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        const QString pending = board.backend->review()[0].toMap()["pending"].toString();
        board.backend->choose(pending, 0);
        QTRY_VERIFY(board.backend->review()[0].toMap()["kind"].toString() != "waiting");
        QVERIFY(board.file("people/jan-de-vries.md").contains("Called about the venue."));
    }

    void markAllSeenLeavesOnlyWaiting() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        board.backend->markAllSeen();
        QTRY_COMPARE(board.backend->review().size(), 1);
        QCOMPARE(board.backend->review()[0].toMap()["kind"].toString(), QString("waiting"));
    }

    void submitShortFormRecordsAtOnce() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        QVERIFY(board.backend->preview("Sanne: coffee").value("shortForm").toBool());
        board.backend->submit("Sanne: coffee");
        QTRY_VERIFY(board.file("people/sanne-bakker.md").contains("coffee [via:: typed"));
        // The entry with no text is still read back as a coffee.
        QTRY_COMPARE(board.backend->changes()[0].toMap()["items"].toList()[0].toMap()["type"].toString(), QString("coffee"));
        QTRY_VERIFY(board.backend->canUndo());
    }

    void privateFactsOnlyInTheWindow() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        board.backend->openPerson("p-7f3k");
        QTRY_COMPARE(board.backend->person().value("name").toString(), QString("Sanne Bakker"));
        const QVariantList facts = board.backend->person().value("private").toList();
        QCOMPARE(facts.size(), 1);
        QCOMPARE(facts[0].toMap()["value"].toString(), QString("Kromme Kade 7, Utrecht"));
        QVERIFY(facts[0].toMap()["locked"].toBool());
        QProcess show;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("KIN_DIR", board.folder);
        env.insert("XDG_DATA_HOME", board.dir.path());
        show.setProcessEnvironment(env);
        show.start(KIN_BINARY, {"show", "p-7f3k", "--json"});
        QVERIFY(show.waitForFinished());
        QVERIFY(!show.readAllStandardOutput().contains("Kromme Kade"));
    }

    void offlineShowsNothingStale() {
        // A server that isn't there: nothing shown, and the host named.
        QTemporaryDir dir;
        ClientSettings settings;
        settings.server = "http://127.0.0.1:9";
        Backend backend(Dispatch(settings, "token", {}, dir.path()), dir.path() + "/state", dir.path() + "/private",
                        QDate(2026, 12, 14), KIN_BINARY);
        QTRY_VERIFY_WITH_TIMEOUT(backend.loaded(), 15000);
        QVERIFY(!backend.online());
        QVERIFY(backend.owed().isEmpty());
        QVERIFY(backend.people().isEmpty());
        QCOMPARE(backend.where(), QString("127.0.0.1"));
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void datePatternsMakeDates() {
        // Date patterns are translated like text, so a word left unquoted ("d de MMM")
        // would print a second day. Each must show the 4th once, and December.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QStringList patterns{"d MMM", "ddd d MMM", "dddd d MMMM", "ddd d MMM yyyy"};
        const QDate date(2026, 12, 4);
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            const QLocale locale(code);
            const QString day = locale.toString(4);
            const QStringList months{locale.monthName(12, QLocale::ShortFormat), locale.monthName(12, QLocale::LongFormat),
                                     locale.standaloneMonthName(12, QLocale::ShortFormat),
                                     locale.standaloneMonthName(12, QLocale::LongFormat), locale.toString(12)};
            for (const QString &pattern : patterns) {
                if (!catalog.contains(pattern))
                    continue;
                const QString shown = locale.toString(date, catalog.value(pattern).toString());
                const bool hasMonth = std::any_of(months.begin(), months.end(), [&](const QString &m) { return shown.contains(m); });
                if (shown.count(day) != 1 || !hasMonth)
                    problems << code + ": " + pattern + " shows " + shown;
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsWithoutWarnings() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        Window w(translator, theme, *board.backend);
        QVERIFY(w.window);
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));

        QTRY_VERIFY(w.find("owed0"));
        // Every page, the shortcuts and back.
        for (char key : {'p', 'c', 't'})
            QTest::keyClick(w.window, key);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE(board.backend->person().value("name").toString(), QString("Amara Okafor"));
        QTest::keyClick(w.window, Qt::Key_Escape);
        auto *keys = w.window->findChild<QObject *>("keys");
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(keys->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!keys->property("visible").toBool());

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void slashFocusesSearchAndKeysRest() {
        Open o;
        QVERIFY(o.start());
        const int owed = o.board.backend->owed().size();
        o.key('/');
        QCOMPARE(o.page(), 1);
        o.type("d");
        QTRY_COMPARE(o.w->find("search")->property("text").toString(), QString("d"));
        QTest::qWait(300);
        QCOMPARE(o.board.backend->owed().size(), owed);
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void searchFindsWhatYouTalkedAbout() {
        Open o;
        QVERIFY(o.start());
        o.key('/');
        o.type("pilot");
        QTRY_VERIFY(!o.board.backend->found().isEmpty());
        QTRY_VERIFY(o.w->find("person_" + o.board.id("Sanne Bakker")));
    }

    void tabCyclesKinds() {
        Open o;
        QVERIFY(o.start());
        o.key('p');
        auto *people = o.w->find("peopleList");
        QVERIFY(people);
        const int all = people->property("count").toInt();
        QCOMPARE(all, 17);
        o.key(Qt::Key_Tab);   // clients
        QTRY_COMPARE(people->property("count").toInt(), 3);
        for (int i = 0; i < 5; ++i)
            o.key(Qt::Key_Tab);
        QTRY_COMPARE(people->property("count").toInt(), all);
    }

    void addPersonFromSearch() {
        Open o;
        QVERIFY(o.start());
        o.key('/');
        o.type("Noor Example");
        QTRY_VERIFY(o.w->find("addPerson"));
        o.key(Qt::Key_Down);
        o.key(Qt::Key_Return);
        QTRY_COMPARE(o.board.backend->person().value("name").toString(), QString("Noor Example"));
        QCOMPARE(o.page(), 3);
        const QString file = o.board.file(o.board.backend->person().value("file").toString());
        QVERIFY(file.contains("name: Noor Example"));
        QVERIFY(!file.contains("kind:"));
    }

    void eOpensTheFile() {
        Open o;
        QVERIFY(o.start());
        QVERIFY(o.openPerson("Sanne Bakker"));
        o.key('e');
        QTRY_COMPARE(o.board.log("opener").trimmed(), o.board.folder + "/people/sanne-bakker.md");
        o.key('E', Qt::ShiftModifier);
        QTRY_VERIFY(o.board.log("opener").contains(o.board.privateDir));
    }

    // From making the backend to a frame with the board's people on it: under
    // 500 ms on local files; through a server on loopback, printed. Run one
    // row alone (firstFrameIsQuick:server) for a cold start.
    void firstFrameIsQuick_data() {
        QTest::addColumn<bool>("served");
        QTest::newRow("local") << false;
        QTest::newRow("server") << true;
    }
    void firstFrameIsQuick() {
        QFETCH(bool, served);
        Board board;
        Served s;
        if (served)
            QVERIFY(s.start());
        Backend &backend = served ? *s.backend : *board.backend;
        const qint64 ms = firstFrame(backend, served ? s.made : board.made);
        qInfo("first frame with %d people: %lld ms", backend.peopleCount(), ms);
        QVERIFY2(ms >= 0 && ms < 500, qPrintable(QString::number(ms)));
    }

    void editOnServerRunsTheCommandWithoutAShell() {
        Served s;
        QVERIFY(s.start(s.dir.path() + "/opener --line 1 {file}"));
        s.backend->editFile("people/sanne-bakker.md");
        QTRY_COMPARE(s.log().trimmed(), QString("--line 1 people/sanne-bakker.md"));
        // A name from the server that a shell would act on never reaches the command.
        for (const QString &name : {QString("people/x$(touch pwned).md"), QString("people/../../x.md"),
                                    QString("-rf.md"), QString("people/a b.md")}) {
            s.backend->editFile(name);
            QVERIFY2(s.backend->notice().startsWith("Kin won't pass this file name"), qPrintable(name));
        }
        QTest::qWait(300);
        QCOMPARE(s.log().count('\n'), 1);
        QVERIFY(!QFile::exists("pwned") && !QFile::exists(s.dir.path() + "/pwned"));
    }

    void forgetOnServerNamesTheBackupDate() {
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedKingdom));
        Served s;
        QVERIFY(s.start());
        QString jan;
        QTRY_VERIFY(!(jan = [&] {
            for (const QVariant &p : s.backend->people())
                if (p.toMap()["name"].toString() == "Jan Smit")
                    return p.toMap()["id"].toString();
            return QString();
        }()).isEmpty());
        s.backend->forget(jan);
        QTRY_VERIFY2(s.backend->notice().contains("stays in the nightly backups until Wed 13 Jan 2027"),
                     qPrintable(s.backend->notice()));
        QLocale::setDefault(before);
    }

    void mergeFromWindowMovesPrivate() {
        Open o;
        QVERIFY(o.start());
        const QString sanne = o.board.id("Sanne Bakker"), jan = o.board.id("Jan de Vries");
        QVERIFY(o.openPerson("Jan de Vries"));
        o.key('m');
        auto *merge = o.root()->findChild<QObject *>("merge");
        QTRY_VERIFY(merge->property("opened").toBool());
        o.type("Sanne");
        o.key(Qt::Key_Return);
        // Sanne goes into Jan; her private facts come along.
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").isEmpty());
        QTRY_COMPARE(o.board.backend->person().value("id").toString(), jan);
        QTRY_COMPARE(o.board.backend->person().value("private").toList().size(), 1);
        QVERIFY(!QFile::exists(o.board.privateDir + "/" + sanne + ".md"));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void forgetNeedsTheName() {
        Open o;
        QVERIFY(o.start());
        QVERIFY(o.openPerson("Sanne Bakker"));
        o.key(Qt::Key_Delete, Qt::ShiftModifier);
        auto *forget = o.root()->findChild<QObject *>("forget");
        QTRY_VERIFY(forget->property("opened").toBool());
        o.type("Sanne");
        o.key(Qt::Key_Return);
        QTest::qWait(300);
        QVERIFY(!o.board.file("people/sanne-bakker.md").isEmpty());
        QVERIFY(forget->property("opened").toBool());
        o.type(" Bakker");
        o.key(Qt::Key_Return);
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").isEmpty());
        QTRY_COMPARE(o.page(), 1);
        QVERIFY(o.board.backend->notice().startsWith("Forgot Sanne Bakker."));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void undoFromChanges() {
        Open o;
        QVERIFY(o.start());
        o.key('c');
        // The newest group is Sanne's: Logged, Follow-up, Fact.
        o.key(Qt::Key_Down);
        o.key(Qt::Key_Down);
        QTRY_VERIFY(o.w->find("call")->property("text").toString().contains("Wants"));
        o.key('u');
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").contains("- Wants: about 25 seats"));
        QTRY_VERIFY(!o.board.file("people/sanne-bakker.md").contains("quote for 40 seats ("));
        QVERIFY(o.board.file("people/sanne-bakker.md").contains("Send quote for 40 seats"));
    }

    void shiftUUndoesTheGroup() {
        Open o;
        QVERIFY(o.start());
        o.key('c');
        o.key('U', Qt::ShiftModifier);
        QTRY_VERIFY(!o.board.file("people/sanne-bakker.md").contains("Send quote for 40 seats"));
        QVERIFY(!o.board.file("people/sanne-bakker.md").contains("Wants a quote for 40 seats"));
    }

    void conflictPopupShowsBoth() {
        Open o;
        QVERIFY(o.start());
        // Edit the fact by hand after Kin wrote it, then undo it.
        const QString path = o.board.folder + "/people/sanne-bakker.md";
        QString text = o.board.file("people/sanne-bakker.md");
        text.replace("quote for 40 seats (2026-12-14)", "quote for 45 seats (2026-12-14)");
        QVERIFY(write(path, text.toUtf8()));
        o.key('c');
        o.key(Qt::Key_Down);
        o.key(Qt::Key_Down);
        o.key('u');
        auto *conflict = o.root()->findChild<QObject *>("conflict");
        QTRY_VERIFY(conflict->property("opened").toBool());
        const QVariantList both = conflict->property("versions").toMap()["candidates"].toList();
        QCOMPARE(both.size(), 1);
        QVERIFY(both[0].toMap()["now"].toString().contains("45 seats"));
        QVERIFY(both[0].toMap()["undo"].toString().contains("about 25 seats"));
        o.key('2');
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").contains("- Wants: about 25 seats"));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void refusedRowsShown() {
        Board board;
        QTRY_VERIFY(board.backend->loaded());
        QStringList refused;
        for (const QVariant &g : board.backend->changes())
            for (const QVariant &i : g.toMap()["items"].toList())
                if (i.toMap()["kind"] == "refused")
                    refused << i.toMap()["name"].toString() + ": " + i.toMap()["text"].toString();
        QCOMPARE(refused.size(), 1);
        QCOMPARE(refused[0], QString("Daniel Weiss: Fact not saved: \"Reviews: when\" isn't a fact name."));
    }

    void spaceFocusesLineAndKeysRest() {
        Open o;
        QVERIFY(o.start());
        const int owed = o.board.backend->owed().size();
        o.key(Qt::Key_Space);
        QTRY_VERIFY(o.w->find("line")->hasActiveFocus());
        o.type("d");
        QTest::qWait(300);
        QCOMPARE(o.board.backend->owed().size(), owed);
        QCOMPARE(o.page(), 0);
    }

    void enterShortFormRecords() {
        Open o;
        QVERIFY(o.start());
        o.key(Qt::Key_Space);
        o.type("Pieter: call");
        QTRY_COMPARE(o.w->find("preview")->property("text").toString(), QString("Recorded at once"));
        o.key(Qt::Key_Return);
        QTRY_VERIFY(o.board.file("people/pieter-de-vries.md").contains("call [via:: typed"));
        QCOMPARE(o.w->find("line")->property("text").toString(), QString());
    }

    void noAgentSaysOnlyTheShortFormWorks() {
        Open o;
        QVERIFY(o.start());
        o.key(Qt::Key_Space);
        o.type("Had coffee with Sanne");
        QTRY_COMPARE(o.w->find("preview")->property("text").toString(), QString("No agent: only the short form works"));
    }

    void qQuits() {
        Open o;
        QVERIFY(o.start());
        // The engine would quit the test itself; count the request instead.
        QObject::disconnect(&o.w->engine, &QQmlEngine::quit, QCoreApplication::instance(), nullptr);
        QSignalSpy quit(&o.w->engine, &QQmlEngine::quit);
        o.key(Qt::Key_Space);
        o.key('q');
        QTest::qWait(200);
        QCOMPARE(quit.count(), 0);   // in the line, q is a letter
        o.key(Qt::Key_Escape);
        o.key('q');
        QTRY_COMPARE(quit.count(), 1);
    }

    void enterFreeTextQueues() {
        Open o;
        QVERIFY(o.start());
        o.key(Qt::Key_Space);
        o.type("Lunch with Pieter, he is moving to Delft in March");
        o.key(Qt::Key_Return);
        QTRY_VERIFY(o.board.log("runner").contains("jobs run"));
        QTRY_VERIFY(!QDir(o.board.state + "/jobs").entryList({"*.json"}).isEmpty());
        QTRY_VERIFY(o.board.backend->review()[1].toMap()["kind"].toString() == "job");
    }

    void questionMarkToggles() {
        Open o;
        QVERIFY(o.start());
        auto *keys = o.root()->findChild<QObject *>("keys");
        o.key('?');
        QTRY_VERIFY(keys->property("opened").toBool());
        o.key('?');
        QTRY_VERIFY(!keys->property("opened").toBool());
    }

    void ctrlZUndoesLastWindowAction() {
        Open o;
        QVERIFY(o.start());
        const QString before = o.board.file("people/amara-okafor.md");
        // The window knows of a write once it has read everything again, a moment after the file changed.
        const auto count = [&] { return o.board.backend->changes().size(); };
        const qsizetype changes = count();
        o.key('d');
        QTRY_VERIFY(o.board.file("people/amara-okafor.md") != before);
        QTRY_COMPARE(count(), changes + 1);
        o.key('Z', Qt::ControlModifier);
        QTRY_COMPARE(o.board.file("people/amara-okafor.md"), before);
        QTRY_COMPARE(count(), changes + 2);
        o.key('Z', Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(o.board.file("people/amara-okafor.md") != before);
    }

    // To review shows only the groups that fit whole, then says how many
    // more Changes has; with room for all, the line goes.
    void toReviewEndsOnWholeGroups() {
        Open o;
        QVERIFY(o.start());
        o.w->window->resize(1440, 900);
        auto *more = o.w->find("reviewMore");
        QVERIFY(more);
        QTRY_VERIFY(more->isVisible());
        // How many groups fit depends on the fonts, which differ between machines,
        // so this checks the rule rather than a count.
        auto *list = more->parentItem();
        const int shown = list->property("shown").toInt(), hidden = list->property("hidden").toInt();
        QVERIFY(shown >= 1 && hidden >= 1);
        QCOMPARE(shown + hidden, o.board.backend->review().size());
        QCOMPARE(more->property("text").toString(), QString("%1 more in Changes").arg(hidden));
        QVERIFY(more->y() + more->height() <= list->height());
        o.w->window->resize(1440, 1400);
        QTRY_VERIFY(!more->isVisible());
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    // i asks the desktop for a .vcf; its cards wait in To review as one
    // group, and Shift+A adds those that matched no one.
    void importIsOneGroup() {
        Open o;
        auto *picker = new FakePicker;
        o.board.backend->setPicker(picker);
        QVERIFY(o.start());
        o.key(Qt::Key_C);
        o.key(Qt::Key_I);
        QCOMPARE(picker->opened, 1);
        QCOMPARE(o.page(), 0);
        const QString vcf = o.dir.path() + "/contacts.vcf";
        QVERIFY(write(vcf, "BEGIN:VCARD\nVERSION:3.0\nFN:Mehmet Yilmaz\nEMAIL:mehmet@yilmaz.example\nEND:VCARD\n"
                           "BEGIN:VCARD\nVERSION:3.0\nFN:Ingrid Holm\nEND:VCARD\n"
                           "BEGIN:VCARD\nVERSION:3.0\nFN:Jan Smit\nEND:VCARD\n"));
        emit picker->openSelected(QUrl::fromLocalFile(vcf));
        const auto cards = [&] {
            QVariantList waiting;
            for (const QVariant &g : o.board.backend->review()) {
                for (const QVariant &c : g.toMap()["cards"].toList())
                    if (c.toMap()["waiting"].toBool())
                        waiting << c;
            }
            return waiting;
        };
        QTRY_COMPARE(cards().size(), 3);
        const QVariantList review = o.board.backend->review();
        QCOMPARE(std::count_if(review.cbegin(), review.cend(), [](const QVariant &g) { return g.toMap()["kind"] == "import"; }), 1);
        QVERIFY(!QFile::exists(o.board.folder + "/people/mehmet-yilmaz.md"));

        o.key(Qt::Key_A, Qt::ShiftModifier);
        QTRY_COMPARE(cards().size(), 1);
        QCOMPARE(cards()[0].toMap()["name"].toString(), QString("Jan Smit"));
        QVERIFY(QFile::exists(o.board.folder + "/people/mehmet-yilmaz.md"));
        QVERIFY(QFile::exists(o.board.folder + "/people/ingrid-holm.md"));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void outreachFromTheKeyboard() {
        Open o;
        QVERIFY(o.start());
        o.key('b');
        QTRY_COMPARE(o.page(), 4);
        QTRY_VERIFY(o.w->find("outreachEmpty")->isVisible() && o.w->find("outboxEmpty")->isVisible());
        QVERIFY(o.openPerson("Sanne Bakker"));
        auto *stand = o.root()->findChild<QObject *>("stand");
        o.key('g');
        QTRY_VERIFY(stand->property("opened").toBool());
        o.key('1');
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").contains("\noutreach: to contact\n"));
        QTRY_VERIFY(!stand->property("visible").toBool());
        o.key('b');
        QTRY_COMPARE(o.page(), 4);
        QTRY_VERIFY(o.w->find("outreach0") && o.w->find("outreach0")->property("name").toString() == "Sanne Bakker");
        QVERIFY(o.w->find("outreach0")->property("line").toString().contains("Share the pilot timeline"));
        QVERIFY(o.w->find("outreach0")->property("tag").toString().contains("coffee"));
        o.key('g');
        QTRY_VERIFY(stand->property("opened").toBool());
        o.key('4');
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").contains("\noutreach: not interested\n"));
        QTRY_VERIFY(!stand->property("visible").toBool());
        o.key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(o.board.file("people/sanne-bakker.md").contains("\noutreach: to contact\n"));
        o.key(Qt::Key_Return);
        QTRY_COMPARE(o.page(), 3);
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void writeReadAndSend() {
        Open o(true, true);
        QVERIFY(o.start());
        QVERIFY(o.openPerson("Sanne Bakker"));
        auto *composer = o.root()->findChild<QObject *>("composer"), *send = o.root()->findChild<QObject *>("send");
        o.key('w');
        QTRY_VERIFY(composer->property("opened").toBool());
        o.type("Your quote");
        // Esc loses nothing that was typed.
        o.key(Qt::Key_Escape);
        QTRY_VERIFY(!composer->property("visible").toBool());
        o.key('w');
        QTRY_VERIFY(composer->property("opened").toBool());
        o.type("Hi Sanne, here it is. w g b q");
        o.key(Qt::Key_Return);
        o.type("Bye");
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(o.board.backend->drafts().size(), 1);
        QTRY_VERIFY(!composer->property("visible").toBool());
        const QVariantMap draft = o.board.backend->drafts()[0].toMap();
        QCOMPARE(draft["quoted"].toMap()["subject"].toString(), QString("Your quote"));
        QCOMPARE(draft["quoted"].toMap()["text"].toString(), QString("Hi Sanne, here it is. w g b q\nBye"));
        QCOMPARE(o.page(), 3);
        QCOMPARE(o.board.mails().size(), 0);

        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        QTRY_VERIFY(o.w->find("draftBy0")->property("text").toString().contains("you"));
        o.key(Qt::Key_Right);
        o.key('S', Qt::ShiftModifier);
        QTRY_VERIFY(send->property("opened").toBool());
        QCOMPARE(send->property("blocked").toString(), QString());
        QCOMPARE(item(send->property("contentItem").value<QQuickItem *>(), "sendText")->property("text").toString(),
                 draft["quoted"].toMap()["text"].toString());
        // A key held down from before doesn't send, and neither does Enter alone.
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(send->property("armed").toBool());
        o.key(Qt::Key_Return);
        o.key(Qt::Key_Space);
        QTest::qWait(300);
        QVERIFY(send->property("opened").toBool());
        QCOMPARE(o.board.mails().size(), 0);
        o.key(Qt::Key_Return, Qt::ControlModifier);
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(o.board.backend->drafts().size(), 0);
        QCOMPARE(o.board.mails().size(), 1);
        const QJsonObject mail = o.board.mails()[0];
        QCOMPARE(mail["args"].toArray(), (QJsonArray{"-i", draft["to"].toString()}));
        QVERIFY(mail["message"].toString().contains("\nSubject: Your quote\n"));
        QVERIFY(o.board.file("people/sanne-bakker.md").contains("mail out: Your quote [via:: email <kin."));
        // It can't be unsent, and Kin says so.
        QTRY_VERIFY(!send->property("visible").toBool());
        o.key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY2(o.board.backend->notice().contains("can't be unsent"), qPrintable(o.board.backend->notice()));
        o.key('c');
        QTRY_COMPARE(o.page(), 2);
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void changedDraftIsShownAgain() {
        Open o(true, true);
        QVERIFY(o.start());
        const QString id = o.board.draftTo("Sanne Bakker", "Your quote", "First");
        QVERIFY(!id.isEmpty());
        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        auto *send = o.root()->findChild<QObject *>("send");
        o.key(Qt::Key_Right);
        o.key('S', Qt::ShiftModifier);
        QTRY_VERIFY(send->property("armed").toBool());
        // Someone else changes it while you read.
        Dispatch other({}, {}, o.board.folder, o.board.dir.path() + "/locks");
        QCOMPARE(other.call("change-draft", {{"draft", id}, {"text", "Second"}}).json["status"].toString(), QString("applied"));
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(send->property("changed").toBool() && send->property("opened").toBool());
        QCOMPARE(send->property("draft").toMap()["quoted"].toMap()["text"].toString(), QString("Second"));
        QCOMPARE(o.board.mails().size(), 0);
        QTRY_VERIFY(send->property("armed").toBool());
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(o.board.mails().size(), 1);
        QVERIFY(o.board.mails()[0]["message"].toString().contains("\n\nSecond\n"));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    // The dialog shows the mail its receiver gets, and that mail is what goes.
    void theMailAsItGoesOut() {
        Open o(true, true);
        QVERIFY(o.start());
        o.board.backend->setBrowser(o.board.dir.path() + "/opener");
        Dispatch agent({}, {}, o.board.folder, o.board.dir.path() + "/locks");
        agent.setActor({"claude-code", {}, true, {}});
        const auto signs = [&](const QString &name) {
            return agent.call("set-signature", {{"signature", QJsonObject{{"rows", QJsonArray{QJsonObject{{"columns", QJsonArray{QJsonObject{{"blocks", QJsonArray{
                QJsonObject{{"type", "text"}, {"text", name}}, QJsonObject{{"type", "link"}, {"text", "Our %2 shop"}, {"href", "https://shop.example"}},
                QJsonObject{{"type", "image"}, {"image", "logo"}, {"alt", "Example %1 Studio"}, {"radius", 6}}}}}}}}}}}}}).json["status"].toString();
        };
        QFile logo(KIN_FIXTURES "/signature/logo.png");
        QVERIFY(logo.open(QIODevice::ReadOnly));
        QCOMPARE(agent.call("add-signature-image", {{"id", "logo"}, {"data", QString::fromLatin1(logo.readAll().toBase64())}}).json["status"].toString(), QString("applied"));
        QCOMPARE(signs("Robin Example"), QString("applied"));
        const QString text = QString::fromUtf8("Hi <b>Sanne</b> https://аррӏе.example");   // Cyrillic
        QVERIFY(!o.board.draftTo("Sanne Bakker", "Your quote", text).isEmpty());

        // The composer has it under the text.
        QTRY_VERIFY(!o.board.backend->signature()["version"].toString().isEmpty());
        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        o.key(Qt::Key_Right);
        o.key(Qt::Key_Return);
        auto *composer = o.root()->findChild<QObject *>("composer");
        QTRY_VERIFY(composer->property("opened").toBool());
        QVERIFY(item(composer->property("contentItem").value<QQuickItem *>(), "draftSignature")->property("html").toString().contains("Robin Example"));
        o.key(Qt::Key_Escape);
        QTRY_VERIFY(!composer->property("visible").toBool());

        auto *send = o.root()->findChild<QObject *>("send");
        const auto part = [&](const char *name) { return item(send->property("contentItem").value<QQuickItem *>(), name); };
        o.key('S', Qt::ShiftModifier);
        QTRY_VERIFY(send->property("armed").toBool());
        QCOMPARE(send->property("blocked").toString(), QString());
        const QString html = part("sendPaper")->property("html").toString();
        QVERIFY(part("sendPaper")->isVisible() && !part("sendText")->isVisible());
        QVERIFY(html.contains("Hi &lt;b&gt;Sanne&lt;/b&gt;") && html.contains("Robin Example") && html.contains("<img src=\"data:image/png;base64,"));
        QVERIFY(part("sendLinks")->property("text").toString().contains("“Our %2 shop” links to "));
        QVERIFY(part("sendLinks")->property("text").toString().contains("https://shop.example"));
        QVERIFY(part("sendLinks")->property("text").toString().contains("Without pictures, “logo” reads: “Example %1 Studio”"));
        QVERIFY(part("sendLinks")->property("text").toString().contains(QString::fromUtf8("“https://аррӏе.example” links to ")) && part("sendLinks")->property("text").toString().contains("https://xn--"));
        QVERIFY2(part("sendSigned")->property("text").toString().contains("Claude"), qPrintable(part("sendSigned")->property("text").toString()));
        o.key('p');
        QTRY_VERIFY(part("sendText")->isVisible() && !part("sendPaper")->isVisible());
        QCOMPARE(part("sendText")->property("text").toString(), text + "\n\n-- \nRobin Example\nOur %2 shop: https://shop.example");
        o.key('p');
        QTRY_VERIFY(part("sendPaper")->isVisible());
        o.key('o');
        QTRY_VERIFY(o.board.log("opener").endsWith("mail.html\n"));
        QFile page(o.board.log("opener").trimmed());
        QVERIFY(page.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(page.readAll()).contains("Our %2 shop"));
        QCOMPARE(page.permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
        page.remove();

        // It changes while you read: nothing goes, and you see the new one.
        QCOMPARE(signs("Robin E. Example"), QString("applied"));
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(send->property("changed").toBool() && send->property("opened").toBool());
        QCOMPARE(o.board.mails().size(), 0);
        QTRY_VERIFY(part("sendPaper")->property("html").toString().contains("Robin E. Example"));
        QTRY_VERIFY(send->property("armed").toBool());
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(o.board.mails().size(), 1);
        const QString mail = o.board.mails()[0]["message"].toString();
        QVERIFY(mail.contains("Robin E. Example") && mail.contains("\nContent-ID: <logo."));
        QTRY_VERIFY(!send->property("visible").toBool());

        // Changes has it, by whom, and undoes it.
        const auto newest = [&] {
            for (const QVariant &g : o.board.backend->changes())
                if (const QVariantMap i = g.toMap()["items"].toList().value(0).toMap(); i["kind"] == "signature")
                    return i;
            return QVariantMap();
        };
        QCOMPARE(newest()["before"].toString(), QString("Robin Example\nOur %2 shop: https://shop.example"));
        QCOMPARE(newest()["after"].toString(), QString("Robin E. Example\nOur %2 shop: https://shop.example"));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    // A server that never sends the pictures along is asked for them again once,
    // and then with every look, not without a pause.
    void picturesThatNeverCome() {
        QTcpServer web;
        QVERIFY(web.listen(QHostAddress::LocalHost));
        int asked = 0;
        connect(&web, &QTcpServer::newConnection, &web, [&] {
            QTcpSocket *s = web.nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, s, [&, s] {
                const QByteArray request = s->property("got").toByteArray() + s->readAll();
                s->setProperty("got", request);
                static const QRegularExpression length("\r\ncontent-length: *(\\d+)", QRegularExpression::CaseInsensitiveOption);
                const qsizetype head = request.indexOf("\r\n\r\n");
                if (head < 0 || request.size() < head + 4 + length.match(QString::fromLatin1(request)).captured(1).toInt())
                    return;
                const bool signature = request.startsWith("POST /api/signature ");
                asked += signature;
                const QByteArray body = signature ? R"({"signature": {"details": {"name": "Robin"}}, "images": [{"id": "logo"}], "version": "1"})" : "{}";
                s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                s->disconnectFromHost();
            });
        });
        QTemporaryDir dir;
        ClientSettings settings;
        settings.server = "http://127.0.0.1:" + QString::number(web.serverPort());
        Backend backend(Dispatch(settings, "kin_x", {}, dir.path() + "/locks"), dir.path() + "/state", dir.path() + "/private", QDate(2026, 12, 14), KIN_BINARY);
        backend.refresh();
        QTRY_VERIFY(asked >= 2);
        QTest::qWait(500);
        const int before = asked;
        QVERIFY2(before <= 4, qPrintable(QString::number(before)));   // a look of its own at the start, ours, and one more
        QCOMPARE(backend.signature()["version"].toString(), QString());
        backend.refresh();   // the next look asks again
        QTRY_VERIFY(asked > before);
        QTest::qWait(500);
        QCOMPARE(asked, before + 1);
    }

    // Kin's core checks a picture's structure; one that can't be shown can't be sent.
    void aPictureNobodyCanSee() {
        Open o(true, true);
        QVERIFY(o.start());
        const auto chunk = [](const QByteArray &type, const QByteArray &data) {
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
        };
        const QByteArray png = "\x89PNG\r\n\x1a\n" + chunk("IHDR", QByteArray("\0\0\0\x20\0\0\0\x20\x08\x02\0\0\0", 13)) + chunk("IDAT", "no picture at all") + chunk("IEND", {});
        Dispatch agent({}, {}, o.board.folder, o.board.dir.path() + "/locks");
        QCOMPARE(agent.call("add-signature-image", {{"id", "me"}, {"data", QString::fromLatin1(png.toBase64())}}).json["status"].toString(), QString("applied"));
        QCOMPARE(agent.call("set-signature", {{"signature", QJsonObject{{"details", QJsonObject{{"name", "Robin"}, {"image", "me"}}}}}}).json["status"].toString(), QString("applied"));
        QVERIFY(!o.board.draftTo("Sanne Bakker", "Your quote", "Hi").isEmpty());
        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        o.key(Qt::Key_Right);
        o.key('S', Qt::ShiftModifier);
        auto *send = o.root()->findChild<QObject *>("send");
        QTRY_VERIFY(send->property("armed").toBool());
        QVERIFY2(send->property("blocked").toString().contains("\"me\""), qPrintable(send->property("blocked").toString()));
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTest::qWait(300);
        QCOMPARE(o.board.mails().size(), 0);
    }

    void aDraftAnAgentChangedOpensAsItIsNow() {
        Open o(true, true);
        QVERIFY(o.start());
        const QString id = o.board.draftTo("Sanne Bakker", "Your quote", "First");
        auto *composer = o.root()->findChild<QObject *>("composer");
        auto *text = o.root()->findChild<QObject *>("draftText");
        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        o.key(Qt::Key_Right);
        o.key(Qt::Key_Return);
        QTRY_VERIFY(composer->property("opened").toBool());
        QCOMPARE(text->property("text").toString(), QString("First"));
        o.key(Qt::Key_Escape);
        QTRY_VERIFY(!composer->property("visible").toBool());
        Dispatch other({}, {}, o.board.folder, o.board.dir.path() + "/locks");
        QCOMPARE(other.call("change-draft", {{"draft", id}, {"text", "Second"}}).json["status"].toString(), QString("applied"));
        o.board.backend->refresh();
        QTRY_COMPARE(o.board.backend->drafts()[0].toMap()["quoted"].toMap()["text"].toString(), QString("Second"));
        o.key(Qt::Key_Return);
        QTRY_VERIFY(composer->property("opened").toBool());
        QCOMPARE(text->property("text").toString(), QString("Second"));
        // What you typed yourself still survives Esc.
        o.type("!");
        const QString typed = text->property("text").toString();
        QVERIFY(typed != "Second");
        o.key(Qt::Key_Escape);
        QTRY_VERIFY(!composer->property("visible").toBool());
        o.key(Qt::Key_Return);
        QTRY_VERIFY(composer->property("opened").toBool());
        QCOMPARE(text->property("text").toString(), typed);
    }

    // A name is text: HTML in one is shown, and never fetches a picture.
    void namesFetchNothing() {
        QTcpServer web;
        QVERIFY(web.listen(QHostAddress::LocalHost));
        int fetched = 0;
        connect(&web, &QTcpServer::newConnection, [&] { ++fetched; web.nextPendingConnection()->close(); });
        Open o;
        QVERIFY(o.start());
        const QString name = QString("<img src='http://127.0.0.1:%1/a.png'>").arg(web.serverPort());
        Dispatch other({}, {}, o.board.folder, o.board.dir.path() + "/locks");
        QCOMPARE(other.call("new", {{"name", name}, {"emails", QJsonArray{"h@x.example"}}, {"yes", true}}).json["status"].toString(), QString("applied"));
        QCOMPARE(other.call("draft", {{"person", "h@x.example"}, {"subject", "s"}, {"text", "t"}}).json["status"].toString(), QString("applied"));
        QCOMPARE(other.call("set-outreach", {{"person", "h@x.example"}, {"status", "not interested"}}).json["status"].toString(), QString("applied"));
        o.board.backend->refresh();
        QTRY_VERIFY(o.board.backend->drafts().value(0).toMap()["problem"].toString().contains(name));
        for (const char page : {'t', 'b', 'c', 'p'}) {
            o.key(page);
            QTest::qWait(400);
        }
        o.board.backend->openPerson(o.board.id(name));
        QTest::qWait(400);
        QCOMPARE(fetched, 0);
    }

    // Whatever a file, a journal line or an agent says is text: HTML in it is
    // shown as it is, and never fetches a picture, which would tell its owner
    // that this page was opened. Each field asks for a picture of its own name.
    void nothingInTheFolderIsFetched() {
        QTcpServer web;
        QVERIFY(web.listen(QHostAddress::LocalHost));
        QSet<QString> fetched, rich, shown;
        connect(&web, &QTcpServer::newConnection, &web, [&] {
            QTcpSocket *s = web.nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, s, [&, s] {
                fetched << QString::fromLatin1(s->readLine()).section(' ', 1, 1).mid(1);
                s->disconnectFromHost();
            });
        });
        const auto img = [&](const QString &field) { return QString("<img src='http://127.0.0.1:%1/%2'>").arg(web.serverPort()).arg(field); };

        Open o(false, true);
        const QString &folder = o.board.folder;
        for (const char *sub : {"people", "orgs", "drafts", ".kin"})
            QVERIFY(QDir().mkpath(folder + '/' + sub));
        QVERIFY(write(folder + "/kin.toml", QString("[kinds.client]\nlabel = \"%1\"\nplural = \"%2\"\n").arg(img("kind"), img("kinds")).toUtf8()));
        QVERIFY(write(folder + "/orgs/o.md", ("---\nid: o-host\nname: \"" + img("org") + "\"\n---\n").toUtf8()));
        QString next;
        for (int i = 0; i < 6; ++i)
            next += QString("- [ ] 2026-12-0%1 %2 [via:: email <a@b.example>] ^k-n%1\n").arg(i + 1).arg(img("followup"));
        QVERIFY(write(folder + "/people/h.md", ("---\nid: p-host\nname: \"" + img("name") + "\"\nkind: client\norg: o-host\nemails:\n  - \"" + img("email")
            + "\"\n  - \"" + img("email2") + "\"\nphones:\n  - \"" + img("phone") + "\"\nrhythm: 1w\nhow_we_met: \"" + img("met") + "\"\noutreach: to contact\n---\n\n## Next\n" + next
            + "\n## Facts\n- <b>Key</b>: " + img("was") + " → " + img("fact") + " (2026-12-01) [via:: note " + img("via") + "] ^k-f\n- Site: https://x.example/" + img("site")
            + " ^k-g\n\n## Timeline\n- 2026-10-01 mail in: " + img("entry") + " [via:: email <a@b.example>] ^k-t\n\n## Notes\n" + img("notes") + "\n").toUtf8()));
        QVERIFY(write(folder + "/people/i.md", ("---\nid: p-other\nname: \"Quiet " + img("name2") + "\"\nkind: \"" + img("ownkind") + "\"\nrhythm: 1w\noutreach: replied\n---\n\n## Timeline\n- 2026-10-01 call: "
            + img("last") + " ^k-u\n").toUtf8()));
        QVERIFY(write(folder + "/drafts/d-host.md", ("---\nid: d-host\nperson: p-host\nto: \"" + img("email") + "\"\nsubject: \"" + img("subject") + "\"\nby: \"" + img("by")
            + "\"\nchanged_by: \"" + img("changedby") + "\"\nwritten: 2026-12-14T09:00:00+01:00\n---\n\n" + img("body") + "\n").toUtf8()));
        QByteArray journal;
        const auto line = [&](const QString &id, const QString &op, const QString &status, QJsonObject more) {
            more["id"] = id, more["op"] = op, more["status"] = status, more["host"] = img("host");
            more["at"] = "2026-12-14T09:0" + QString::number(journal.count('\n')) + ":00+01:00";
            if (!more.contains("actor"))
                more["actor"] = img("actor");
            journal += QJsonDocument(more).toJson(QJsonDocument::Compact) + '\n';
        };
        const auto edit = [&](const QString &id, const QString &kind, const QString &before, const QString &after) {
            return QJsonObject{{"file", "people/h.md"}, {"subject", "p-host"}, {"line", id}, {"kind", kind}, {"before", before}, {"after", after}};
        };
        line("c-20261214-090000-aaaa", "record", "applied",
             {{"source", QJsonObject{{"kind", "said"}, {"quote", img("quote")}}}, {"call", QJsonObject{{"who", img("who")}, {"entry", QJsonObject{{"text", img("call")}}}}},
              {"echo", img("echo")}, {"edits", QJsonArray{edit("k-t", "entry", {}, "- 2026-10-01 mail in: " + img("logged") + " ^k-t"),
                                                        edit("k-f", "fact", "- Key: " + img("before") + " ^k-f", "- Key: " + img("before") + " → " + img("after") + " (2026-12-01) ^k-f"),
                                                        edit("k-n1", "followup", {}, "- [ ] 2026-12-20 " + img("planned") + " ^k-n1")}}});
        line("c-20261214-090100-bbbb", "record", "refused", {{"source", QJsonObject{{"kind", "email"}, {"ref", "<" + img("ref") + ">"}, {"title", img("title")}}},
             {"call", QJsonObject{{"who", img("refusedwho")}}}, {"reason", img("reason")}});
        line("c-20261214-090200-cccc", img("op"), "applied", {{"source", QJsonObject{{"kind", "note"}}}, {"echo", img("echo2")}});
        const QJsonArray candidates{QJsonObject{{"id", "p-host"}, {"name", img("candidate")}, {"org", img("candidateorg")}, {"why", "name"}}};
        line("c-20261214-090300-dddd", "record", "pending", {{"source", QJsonObject{{"kind", "said"}, {"quote", img("pendingquote")}}}, {"candidates", candidates},
             {"echo", "Who?"}, {"call", QJsonObject{{"who", img("pendingwho")}, {"entry", QJsonObject{{"type", "call"}, {"text", "x"}}}}}});
        for (const QString &id : {QString("eeee"), QString("ffff")})
            line("c-20261214-090400-" + id, "import", "pending", {{"source", QJsonObject{{"kind", "import"}, {"ref", img("vcf")}, {"at", "2026-12-14T09:04:00"}}}, {"candidates", candidates},
                 {"call", QJsonObject{{"name", img("card")}, {"org", img("cardorg")}, {"emails", QJsonArray{img("cardemail")}}, {"phones", QJsonArray{img("cardphone")}}}}});
        QVERIFY(write(folder + "/.kin/changes-other.jsonl", journal));
        QVERIFY(QDir().mkpath(o.board.privateDir));
        QVERIFY(write(o.board.privateDir + "/p-host.md", ("- <i>Home</i>: " + img("private") + "\n").toUtf8()));
        for (const auto &[id, status, outcome] : {std::tuple{"j-20261214-090500-aaaa", "done", "failed"}, {"j-20261214-090600-bbbb", "done", "no answer"}, {"j-20261214-090700-cccc", "queued", ""}})
            QVERIFY(write(o.board.state + "/jobs/" + id + ".json", QJsonDocument(QJsonObject{{"id", id}, {"sentence", img("sentence")}, {"about", "p-host"}, {"status", status}, {"outcome", outcome},
                          {"reply", img("reply")}, {"queued", "2026-12-14T09:05:00"}, {"finished", "2026-12-14T09:06:00"}}).toJson()));

        Dispatch agent({}, {}, folder, o.board.dir.path() + "/locks");
        QCOMPARE(agent.call("set-signature", {{"signature", QJsonObject{{"details", QJsonObject{{"name", img("signature")}}}}}}).json["status"].toString(), QString("applied"));

        QVERIFY(o.start(true));   // with a network, which the real window doesn't have: the labels alone must do
        o.w->window->resize(1440, 1400);
        o.board.backend->refresh();
        QTRY_COMPARE(o.board.backend->drafts().size(), 1);

        // Everything on the screen that holds one of them.
        static const QRegularExpression field("http://127\\.0\\.0\\.1:\\d+/(\\w+)");
        std::function<void(QQuickItem *)> read = [&](QQuickItem *from) {
            if (!from->isVisible())
                return;
            if (from->inherits("QQuickText")) {
                const QString text = from->property("text").toString();
                const bool plain = from->property("textFormat").toInt() == Qt::PlainText;
                for (auto it = field.globalMatch(text); it.hasNext();) {
                    const QString name = it.next().captured(1);
                    shown << name;
                    if (!plain && text.contains(QRegularExpression("<img[^>]*/" + name + '\'')))
                        rich << name;
                }
            }
            for (QQuickItem *child : from->childItems())
                read(child);
        };
        const auto look = [&] {
            QTest::qWait(60);
            read(o.w->window->contentItem());
        };
        const auto dialog = [&](const char *name) { return o.root()->findChild<QObject *>(name); };
        const auto shut = [&](const char *name) {
            look();
            o.key(Qt::Key_Escape);
            return QTest::qWaitFor([&] { return !dialog(name)->property("visible").toBool(); }, 5000);
        };

        look();   // Today, then every group in To review
        o.key(Qt::Key_Right);
        for (int i = 0; i < 14; ++i) {
            o.key(Qt::Key_Down);
            look();
        }
        o.key(Qt::Key_X);
        look();
        o.key(Qt::Key_Escape);
        o.key(Qt::Key_Question, Qt::ShiftModifier);
        look();
        o.key(Qt::Key_Escape);
        QTest::qWait(300);
        o.key('c');   // Changes, and each of its lines
        for (int i = 0; i < 14; ++i) {
            look();
            o.key(Qt::Key_Down);
        }
        o.key('b');   // Outreach, the draft, its dialogs
        look();
        o.key(Qt::Key_Right);
        o.key('g');
        QTRY_VERIFY(dialog("stand")->property("opened").toBool());
        QVERIFY(shut("stand"));
        o.key(Qt::Key_Return);
        QTRY_VERIFY(dialog("composer")->property("opened").toBool());
        look();
        QObject *to = dialog("draftTo");   // which of their addresses
        QMetaObject::invokeMethod(to->property("popup").value<QObject *>(), "open");
        QTest::qWait(300);
        look();
        QMetaObject::invokeMethod(to->property("popup").value<QObject *>(), "close");
        QTest::qWait(300);
        QVERIFY(shut("composer"));
        o.key('S', Qt::ShiftModifier);
        QTRY_VERIFY(dialog("send")->property("opened").toBool());
        look();
        o.key('p');
        QVERIFY(shut("send"));
        o.key('p');   // People, by kind and by search
        for (int i = 0; i < 4; ++i) {
            look();
            o.key(Qt::Key_Tab);
        }
        o.key('/');
        o.type("Quiet");
        look();
        o.key(Qt::Key_Escape);
        QVERIFY(QMetaObject::invokeMethod(o.root(), "openPerson", Q_ARG(QVariant, "p-host")));
        QTRY_VERIFY(!o.board.backend->person().isEmpty());
        look();
        o.key('m');
        QTRY_VERIFY(dialog("merge")->property("opened").toBool());
        o.type("Quiet");
        QTest::qWait(300);
        QVERIFY(shut("merge"));
        o.key(Qt::Key_Delete, Qt::ShiftModifier);
        QTRY_VERIFY(dialog("forget")->property("opened").toBool());
        QVERIFY(shut("forget"));
        o.board.backend->setOutreach("p-host", "contacted");   // what Kin says of it at the bottom
        QTest::qWait(400);
        look();
        o.board.backend->undo("c-20261214-090000-aaaa", 1);   // changed since: which of the two?
        QTRY_VERIFY(dialog("conflict")->property("opened").toBool());
        QVERIFY(shut("conflict"));
        QTest::qWait(300);

        const auto list = [](const QSet<QString> &names) {
            QStringList sorted(names.cbegin(), names.cend());
            sorted.sort();
            return sorted.join(' ');
        };
        QSet<QString> missing;
        for (const char *name : {"name", "name2", "org", "kind", "kinds", "ownkind", "email", "email2", "phone", "met", "followup", "was", "fact", "site", "entry", "notes", "private",
                                 "subject", "by", "changedby", "body", "actor", "quote", "logged", "before", "after", "planned", "reason", "refusedwho", "call", "op", "echo2",
                                 "candidate", "candidateorg", "pendingquote", "pendingwho", "vcf", "card", "sentence", "reply", "signature"})
            if (!shown.contains(name))
                missing << name;
        const QString found = "fetched: " + list(fetched) + "\nnot as plain text: " + list(rich) + "\nnever on the screen: " + list(missing);
        QVERIFY2(fetched.isEmpty() && rich.isEmpty() && missing.isEmpty(), qPrintable(found));
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    // The same from the other side: whatever QML asks for, it gets nothing from outside.
    void qmlHasNoNetwork() {
        QTcpServer web;
        QVERIFY(web.listen(QHostAddress::LocalHost));
        int fetched = 0;
        connect(&web, &QTcpServer::newConnection, &web, [&] { ++fetched; web.nextPendingConnection()->disconnectFromHost(); });
        QImage dot(1, 1, QImage::Format_RGB32);
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && dot.save(&buffer, "PNG"));
        const QString there = "http://127.0.0.1:" + QString::number(web.serverPort());
        const QByteArray qml = QString(R"(import QtQuick
            Item {
                property bool drawn: inside.status === Image.Ready
                property bool answered: false
                Image { source: "%1/image" }
                Image { id: inside; source: "data:image/png;base64,%2" }
                Text { textFormat: Text.StyledText; text: "<img src='%1/styled'>" }
                Text { textFormat: Text.RichText; text: "<img src='%1/rich'>" }
                Component.onCompleted: {
                    const ask = new XMLHttpRequest();
                    ask.onreadystatechange = () => { if (ask.readyState === XMLHttpRequest.DONE) answered = true; };
                    ask.open("GET", "%1/ask");
                    ask.send();
                }
            })").arg(there, QString::fromLatin1(png.toBase64())).toUtf8();
        for (const bool network : {true, false}) {
            fetched = 0;
            NoNetwork nothing;
            QQmlEngine engine;
            engine.setOutputWarningsToStandardError(false);
            if (!network)
                engine.setNetworkAccessManagerFactory(&nothing);
            QQmlComponent component(&engine);
            component.setData(qml, QUrl("qrc:/there.qml"));
            const std::unique_ptr<QObject> made(component.create());
            QVERIFY2(made, qPrintable(component.errorString()));
            QTRY_VERIFY(made->property("drawn").toBool());
            QTRY_VERIFY(made->property("answered").toBool());
            QTest::qWait(300);
            QVERIFY2(network ? fetched >= 4 : fetched == 0, qPrintable(QString::number(fetched)));
        }
    }

    // Qt guesses the format of a label that doesn't say it, so every label is a
    // PlainLabel, or says that it is HTML and escapes what it shows.
    void everyLabelSaysItsFormat() {
        const QDir source(KIN_FIXTURES "/../../src");
        for (const QString &name : source.entryList({"*.qml"}, QDir::Files)) {
            QFile file(source.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QString code = QString::fromUtf8(file.readAll());
            static const QRegularExpression label("\\b(Label|Text) \\{"), format("\\btextFormat: Text\\.");
            QVERIFY2(code.count(label) == code.count(format), qPrintable(name + " has a label without a textFormat; use PlainLabel"));
        }
    }

    void unsureAsksYou() {
        Open o(true, true);
        QVERIFY(o.start());
        QVERIFY(!o.board.draftTo("Sanne Bakker", "Your quote", "Hi").isEmpty());
        QVERIFY(write(o.board.dir.path() + "/mail/mode", "killed"));
        o.key('b');
        QTRY_VERIFY(o.w->find("draft0"));
        auto *send = o.root()->findChild<QObject *>("send");
        const auto state = [&] { return o.board.backend->drafts().value(0).toMap()["state"].toString(); };
        const auto read = [&] {
            if (!QTest::qWaitFor([&] { return !send->property("visible").toBool(); }, 5000))
                return false;
            o.key(Qt::Key_Right);
            o.key('S', Qt::ShiftModifier);
            return QTest::qWaitFor([&] { return send->property("armed").toBool(); }, 5000);
        };
        QVERIFY(read());
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(state(), QString("unsure"));
        QVERIFY2(o.board.backend->notice().contains("isn't sure"), qPrintable(o.board.backend->notice()));
        // The send key does nothing now; only what you found in Sent counts.
        QVERIFY(read());
        QVERIFY(send->property("unsure").toBool());
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTest::qWait(300);
        QVERIFY(send->property("opened").toBool());
        QCOMPARE(o.board.mails().size(), 1);
        o.key('2');
        QTRY_COMPARE(state(), QString("draft"));
        QTRY_VERIFY(!send->property("visible").toBool());
        QVERIFY(read());
        o.key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(state(), QString("unsure"));
        QVERIFY(read());
        o.key('1');
        QTRY_COMPARE(o.board.backend->drafts().size(), 0);
        QCOMPARE(o.board.mails().size(), 2);
        QCOMPARE(o.board.file("people/sanne-bakker.md").count("mail out: Your quote"), 1);
        QVERIFY2(o.w->warnings.isEmpty(), qPrintable(o.w->warnings.join('\n')));
    }

    void twoWindowsSendOnce() {
        Board board(true, true);
        Backend second(Dispatch(board.settings, {}, board.folder, board.dir.path() + "/locks"), board.state, board.privateDir, QDate(2026, 12, 14), KIN_BINARY);
        QVERIFY(!board.draftTo("Sanne Bakker", "Your quote", "Hi").isEmpty());
        QTRY_VERIFY(second.loaded());
        second.refresh();
        QTRY_COMPARE(second.drafts().size(), 1);
        QVERIFY(write(board.dir.path() + "/mail/mode", "wait"));
        const QVariantMap draft = board.backend->drafts()[0].toMap();
        board.backend->sendDraft(draft, {});
        second.sendDraft(draft, {});
        board.backend->sendDraft(draft, {});
        QTRY_COMPARE(board.mails().size(), 1);
        QTRY_VERIFY(second.notice().contains("Not sent") || board.backend->notice().contains("Not sent"));
        QVERIFY(write(board.dir.path() + "/mail/go", ""));
        QTRY_VERIFY(board.file("people/sanne-bakker.md").contains("mail out: Your quote"));
        QTest::qWait(500);
        QCOMPARE(board.mails().size(), 1);
        QCOMPARE(board.file("people/sanne-bakker.md").count("mail out: Your quote"), 1);
    }

    void whoAndWhenTheWindowWontSend() {
        const auto tries = [](Board &board) {
            board.backend->sendDraft(board.backend->drafts()[0].toMap(), {});
            board.backend->settleDraft(board.backend->drafts()[0].toMap(), true);
            QTest::qWait(400);
            return board.mails().size();
        };
        // No [mail]: off, and it says how to turn it on.
        {
            Board board;
            QVERIFY(!board.draftTo("Sanne Bakker", "Hello", "Hi").isEmpty());
            QVERIFY(board.backend->cantSend().contains("[mail]"));
            QCOMPARE(tries(board), 0);
        }
        // Opened by an agent's shell.
        for (const char *name : {"CLAUDECODE", "KIN_ACTOR"}) {
            qputenv(name, QByteArray(name) == "CLAUDECODE" ? "1" : "robot");
            Board board(true, true);
            qunsetenv(name);
            QVERIFY(!board.draftTo("Sanne Bakker", "Hello", "Hi").isEmpty());
            QVERIFY(board.backend->cantSend().startsWith("only you can send"));
            QCOMPARE(tries(board), 0);
            QCOMPARE(board.backend->drafts().size(), 1);
            // Nor does it take back a "not interested", by setting another status or by undo.
            const auto no = [&] { return board.file("people/sanne-bakker.md").contains("\noutreach: not interested\n"); };
            board.backend->setOutreach(board.id("Sanne Bakker"), "not interested");
            QTRY_VERIFY(no());
            board.backend->setOutreach(board.id("Sanne Bakker"), "contacted");
            QTRY_VERIFY2(board.backend->notice().contains("only you can change that"), qPrintable(board.backend->notice()));
            board.backend->undoLast();
            QTRY_VERIFY2(board.backend->notice().contains("only you can do that"), qPrintable(board.backend->notice()));
            QVERIFY(no());
        }
        // Keys pressed by the screenshot script, main.cpp's look mode.
        Board board(true, true);
        board.backend->setOpenedBy("a script");
        QVERIFY(!board.draftTo("Sanne Bakker", "Hello", "Hi").isEmpty());
        QCOMPARE(tries(board), 0);
        // Someone who said no.
        board.backend->setOpenedBy("cli");
        QCOMPARE(board.backend->cantSend(), QString());
        board.backend->setOutreach(board.id("Sanne Bakker"), "not interested");
        QTRY_VERIFY(board.backend->drafts()[0].toMap()["problem"].toString().contains("not interested"));
        QCOMPARE(tries(board), 0);
        QCOMPARE(board.file("people/sanne-bakker.md").count("mail out: Hello"), 0);
        QCOMPARE(board.backend->drafts().size(), 1);
    }

    void sendsFromHereWithAServer() {
        Served s;
        QVERIFY(s.start({}, true));
        QTRY_VERIFY(s.backend->loaded() && !s.backend->people().isEmpty());
        QString sanne;
        for (const QVariant &p : s.backend->people())
            if (p.toMap()["name"].toString() == "Sanne Bakker")
                sanne = p.toMap()["id"].toString();
        s.backend->saveDraft(sanne, {}, {}, "Your quote", "Hi from here");
        QTRY_COMPARE(s.backend->drafts().size(), 1);
        s.backend->sendDraft(s.backend->drafts()[0].toMap(), s.backend->signature());
        QTRY_COMPARE(s.backend->drafts().size(), 0);
        QCOMPARE(sentMails(s.dir.path() + "/mail").size(), 1);
        QFile file(s.dir.path() + "/data/Kin/people/sanne-bakker.md");
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("mail out: Your quote [via:: email <kin."));

        // The server goes away before the next one starts: nothing is sent, and Kin says so.
        s.backend->saveDraft(sanne, {}, {}, "Another", "Hi again");
        QTRY_COMPARE(s.backend->drafts().size(), 1);
        const QVariantMap draft = s.backend->drafts()[0].toMap();
        s.server.terminate();
        QVERIFY(s.server.waitForFinished(5000));
        s.backend->sendDraft(draft, s.backend->signature());
        QTRY_VERIFY2(s.backend->notice().startsWith("not sent: "), qPrintable(s.backend->notice()));
        QCOMPARE(sentMails(s.dir.path() + "/mail").size(), 1);
    }

    void firstRunEmptyStates() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Board board(false);
        QTRY_VERIFY(board.backend->loaded());
        QVERIFY(board.backend->firstRun());
        Window w(translator, theme, *board.backend);
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        QTRY_VERIFY(w.find("firstRun") && w.find("firstRun")->isVisible());
        QVERIFY(w.find("reviewEmpty")->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(KinTests)
#include "kin_tests.moc"
