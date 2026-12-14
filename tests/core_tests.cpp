// The core without a window: files, writes, undo, the server's parts.
#include <QtTest>

class Smoke : public QObject {
    Q_OBJECT
private slots:
    void builds() { QVERIFY(true); }
};

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    int failed = 0;
    { Smoke t; failed |= QTest::qExec(&t, argc, argv); }
    return failed;
}

#include "core_tests.moc"
