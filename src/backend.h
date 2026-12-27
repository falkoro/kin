#pragma once

#include <QDate>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QObject>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>
#include <memory>

#include "dispatch.h"

class FilePicker;

// The window's state and actions. Every command goes through Dispatch, on the
// local folder or the server, on one worker thread so the window never waits;
// after each action the lists are fetched again.
class Backend : public QObject {
    Q_OBJECT
    // ponytail: lists rebuilt from each command's JSON; a list model if a few hundred rows ever stutter.
    Q_PROPERTY(QVariantList owed READ owed NOTIFY changed)
    Q_PROPERTY(QVariantList quiet READ quiet NOTIFY changed)
    Q_PROPERTY(QVariantList review READ review NOTIFY changed)        // groups: waiting, job, changes
    Q_PROPERTY(QVariantMap counts READ counts NOTIFY changed)
    Q_PROPERTY(bool clearDeck READ clearDeck NOTIFY changed)
    Q_PROPERTY(QVariantList people READ people NOTIFY changed)
    Q_PROPERTY(QVariantList kinds READ kinds NOTIFY changed)
    Q_PROPERTY(QVariantList found READ found NOTIFY changed)          // People's search
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY changed)
    Q_PROPERTY(QVariantMap person READ person NOTIFY changed)         // the open person, with local private facts
    Q_PROPERTY(QVariantList changes READ changes NOTIFY changed)      // groups for Changes, newest first
    Q_PROPERTY(QVariantList outreach READ outreach NOTIFY changed)    // a list of people per status
    Q_PROPERTY(QVariantList drafts READ drafts NOTIFY changed)        // the outbox
    Q_PROPERTY(QVariantMap signature READ signature NOTIFY changed)   // with its pictures, as `signature` answers
    Q_PROPERTY(QString mailFrom READ mailFrom CONSTANT)
    Q_PROPERTY(QString cantSend READ cantSend CONSTANT)               // why this window can't send, or ""
    Q_PROPERTY(QString today READ today CONSTANT)
    Q_PROPERTY(QString where READ where CONSTANT)                     // "~/Kin" or the server's host
    Q_PROPERTY(bool remote READ remote CONSTANT)
    Q_PROPERTY(int peopleCount READ peopleCount NOTIFY changed)
    Q_PROPERTY(int changeCount READ changeCount NOTIFY changed)
    Q_PROPERTY(bool loaded READ loaded NOTIFY changed)
    Q_PROPERTY(bool online READ online NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)           // why the last read failed, when not offline
    Q_PROPERTY(QString agentName READ agentName CONSTANT)
    Q_PROPERTY(bool agentReady READ agentReady CONSTANT)
    Q_PROPERTY(QString seenAt READ seenAt NOTIFY changed)
    Q_PROPERTY(bool firstRun READ firstRun NOTIFY changed)
    Q_PROPERTY(QString notice READ notice NOTIFY changed)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY changed)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed)

public:
    Backend(Dispatch dispatch, const QString &stateDir, const QString &privateDir, QDate today, const QString &kin,
            QObject *parent = nullptr);
    ~Backend() override;
    void setPicker(FilePicker *picker);   // tests swap the portal for a fake
    void setOpener(const QString &command) { m_opener = command; }   // tests; default omarchy-launch-editor, else xdg-open
    void setBrowser(const QString &command) { m_browser = command; }   // tests; default xdg-open
    // Tests: the job runner inherits this process's environment, so a test
    // swaps it for a fake rather than reach the real queue.
    void setRunner(const QString &program) { m_runner = program; }

    // Who opened this window: only its owner may send from it, not an agent
    // that started it or a script that presses its keys.
    void setOpenedBy(const QString &client) { m_openedBy = client; }

    QVariantList owed() const { return m_owed; }
    QVariantList quiet() const { return m_quiet; }
    QVariantList review() const { return m_review; }
    QVariantMap counts() const { return m_counts; }
    bool clearDeck() const { return m_clearDeck; }
    QVariantList people() const { return m_people; }
    QVariantList kinds() const { return m_kinds; }
    QVariantList found() const { return m_found; }
    QString query() const { return m_query; }
    void setQuery(const QString &query);
    QVariantMap person() const { return m_person; }
    QVariantList changes() const { return m_changes; }
    QVariantList outreach() const { return m_outreach; }
    QVariantList drafts() const { return m_drafts; }
    QVariantMap signature() const { return m_signature.toVariantMap(); }
    QString mailFrom() const { return m_dispatch->settings().mailFrom.trimmed(); }
    QString cantSend() const;
    QString today() const { return m_today.toString(Qt::ISODate); }
    QString where() const;
    bool remote() const { return m_dispatch->remote(); }
    int peopleCount() const { return int(m_people.size()); }
    int changeCount() const { return m_changeCount; }
    bool loaded() const { return m_loaded; }
    bool online() const { return m_online; }
    QString problem() const { return m_problem; }
    QString agentName() const;
    bool agentReady() const;
    QString seenAt() const { return m_seenAt; }
    bool firstRun() const { return m_loaded && m_online && m_people.isEmpty(); }
    QString notice() const { return m_notice; }
    bool active() const { return m_active; }
    void setActive(bool active);
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void openPerson(const QString &id);
    Q_INVOKABLE void closePerson();
    Q_INVOKABLE QVariantMap preview(const QString &text) const;   // {shortForm, why}
    Q_INVOKABLE void submit(const QString &text);                  // about the open person, if one is open
    Q_INVOKABLE void done(const QString &person, const QString &line);
    Q_INVOKABLE void snooze(const QString &person, const QString &line);
    Q_INVOKABLE void notNow(const QString &person);
    Q_INVOKABLE void dropRhythm(const QString &person);
    Q_INVOKABLE void clearTheDeck(bool drop);
    Q_INVOKABLE void choose(const QString &pending, int index);   // a candidate, or past them a new person
    Q_INVOKABLE void dropPending(const QString &pending);
    Q_INVOKABLE void importContacts();                // asks the desktop for a .vcf
    Q_INVOKABLE void importFile(const QString &path);
    Q_INVOKABLE void addAllNew();                     // every imported card that matched no one
    Q_INVOKABLE void undo(const QString &change, int edit = -1);
    Q_INVOKABLE void undoAll(const QStringList &changes);
    Q_INVOKABLE void undoLast();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void resolveConflict(bool restore);
    Q_INVOKABLE void markAllSeen();
    Q_INVOKABLE void openSource(const QVariantMap &source);
    Q_INVOKABLE void editFile(const QString &file);   // relative to the folder, as show and edits give it
    Q_INVOKABLE void editPrivate(const QString &person);
    Q_INVOKABLE void merge(const QString &keep, const QString &gone);
    Q_INVOKABLE void forget(const QString &person);
    Q_INVOKABLE void addPerson(const QString &name);
    Q_INVOKABLE void setOutreach(const QString &person, const QString &status);
    Q_INVOKABLE void saveDraft(const QString &person, const QString &draft, const QString &to, const QString &subject, const QString &text);   // draft "" writes a new one
    Q_INVOKABLE void dropDraft(const QString &draft);
    // A mail with a signature as it goes out: html, text, the links whose words
    // don't say where they go, and the problem when a picture can't be shown.
    Q_INVOKABLE QVariantMap mailLooks(const QString &text, const QVariantMap &signature) const;
    Q_INVOKABLE void openMail(const QString &text, const QVariantMap &signature);   // its HTML in your browser
    Q_INVOKABLE void sendDraft(const QVariantMap &draft, const QVariantMap &signature);   // as the dialog showed them, after you confirmed
    Q_INVOKABLE void settleDraft(const QVariantMap &draft, bool sent);   // you looked in your Sent folder
    Q_INVOKABLE void retryJob(const QString &job);
    Q_INVOKABLE void dismissNotice() { m_notice.clear(); emit changed(); }

    // Changes grouped by the sentence or source that caused them, newest first;
    // public for the tests.
    static QVariantList group(const QJsonArray &changes, const QHash<QString, QString> &names,
                              const QHash<QString, QJsonArray> &candidates);

signals:
    void changed();
    void conflict(const QVariantMap &versions);   // undo found the line edited since
    void added(const QString &id);   // someone added from the window, now in the list
    void forgotten(const QString &message);
    void drafted(const QString &problem);       // a draft was saved, or why not
    void draftChanged(const QString &draft);    // it changed after you read it, so it wasn't sent

private:
    struct Snapshot { CommandResult action, today, people, changes, show, outreach, outbox, signature; };
    // Runs a command (or none) and then reads everything again, on the worker;
    // after() and apply() run back on the window's thread.
    void run(const QString &name, const QJsonObject &args, std::function<void(const CommandResult &)> after = {});
    void act(std::function<CommandResult()> action, std::function<void(const CommandResult &)> after);
    void apply(const Snapshot &s);
    void mine(const CommandResult &r);   // the window's own change, for Ctrl+Z
    void readJobs();
    void loadPrivate();
    void open(const QString &program, const QStringList &args);
    void copy(const QString &text, const QString &notice);
    QString name(const QString &id) const { return m_names.value(id, id); }

    std::unique_ptr<Dispatch> m_dispatch;
    QThreadPool m_pool;
    FilePicker *m_picker = nullptr;
    QString m_stateDir, m_privateDir, m_kin, m_runner, m_opener, m_openId, m_openName, m_query, m_seenAt, m_notice, m_problem, m_newest, m_openedBy, m_browser = "xdg-open";
    QDate m_today;
    QVariantList m_owed, m_quiet, m_review, m_people, m_kinds, m_found, m_changes, m_agentGroups, m_outreach, m_drafts;
    QVariantMap m_counts, m_person, m_personJson;
    QHash<QString, QString> m_names;
    QHash<QString, QJsonArray> m_candidates;
    QJsonArray m_waiting;
    QStringList m_undo, m_redo;
    QJsonObject m_conflictUndo, m_signature;
    int m_changeCount = 0, m_busy = 0;
    bool m_clearDeck = false, m_loaded = false, m_online = true, m_active = false, m_askedAgain = false;
    QTimer m_poll;
    QFileSystemWatcher m_watcher;
};
