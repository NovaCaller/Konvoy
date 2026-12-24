#pragma once

#include "config.h"
#include "omplogins.h"
#include "theme.h"

#include <functional>

#include <QPointer>
#include <QWidget>

namespace KParts
{
class ReadOnlyPart;
}
class TerminalInterface;
class QKeyEvent;
class QLabel;
class Pane;

// Slim bar above each terminal: account badge, folder, chat title, state icon and
// a minimize button. Dragging it onto another pane swaps the two.
class PaneHeader : public QWidget
{
    Q_OBJECT
public:
    explicit PaneHeader(Pane *pane);
    QSize sizeHint() const override;

Q_SIGNALS:
    void clicked();
    void middleClicked();
    void restartClicked();
    void minimizeClicked();

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QRectF minimizeRect() const;

    Pane *m_pane;
    QRectF m_restartRect;
    QPoint m_pressPos;
    bool m_pressed = false;
    bool m_minimizeHover = false;
};

// One coding agent session (Claude Code or omp) or program: a real Konsole terminal
// running the account's command for that harness inside the user's interactive shell,
// so shell functions and wrappers keep working.
class Pane : public QWidget
{
    Q_OBJECT
public:
    // With a session id the pane continues that chat instead of starting a new one.
    // logIn: an omp pane whose login omp lacks logs in to it at once (see loginCommand);
    // without, it says so like any refused pane, and Restart logs in.
    Pane(const Config *config, const Account &account, Harness harness, const QString &folder, const QString &resumeSession = QString(),
         bool logIn = false, QWidget *parent = nullptr);

    // Drag and drop of a header carries the pane id in this format.
    static const QString mimeType;
    static bool isSessionId(const QString &id);
    ~Pane() override;

    QString id() const { return m_id; }
    const Account &account() const { return m_account; }
    QString folder() const { return m_folder; }
    // A program pane (not Claude Code): no folder, chats or hooks.
    bool isProgram() const { return m_account.program; }
    Harness harness() const { return m_harness; }
    // An omp session: its state comes from omp's title and Konvoy's omp extension.
    bool isOmp() const { return m_harness == Harness::Omp && !isProgram(); }
    // What the header and the card name the pane by: the folder, or the program's name.
    QString place() const;
    QString title() const { return m_title; }
    // The title as the header and the card show it: marked "omp · " in an omp pane.
    QString shownTitle() const;
    PaneState state() const { return m_state; }
    qint64 stateSince() const { return m_stateSince; }
    QString sessionId() const { return m_sessionId; }
    // Kinds of the tasks still running after the turn ("shell", "subagent", ...).
    QStringList backgroundTasks() const { return m_backgroundTasks; }
    // When a pause (omp waiting before a retry, see PaneState::Paused) ends, in ms since
    // the epoch; only meaningful while the state is paused.
    qint64 pausedUntil() const { return m_pausedUntil; }

    // Working, waiting for an answer or running background tasks: closing such a
    // pane asks first.
    bool isBusy() const;
    // The user has looked at the pane: done becomes idle.
    void markSeen();
    // Starts Claude (or omp) again in the pane's shell, continuing the last chat. The
    // harness is checked again first: omp may have the login by now. When omp lacks
    // only the account's login, the shell logs in to it first.
    void restartClaude();
    bool canRestart() const;

    bool isCurrent() const { return m_current; }
    void setCurrent(bool current);
    // Minimized panes keep running and keep their card, but the grid leaves them out.
    bool isMinimized() const { return m_minimized; }
    void setMinimized(bool minimized);
    void focusTerminal();
    void refreshHeader();

    // True while the harness's process runs somewhere below the pane's shell.
    bool claudeRunning() const;

Q_SIGNALS:
    void changed(Pane *pane);
    // Account or chat changed: what a restart needs to continue this pane.
    void sessionChanged();
    // Another pane's header was dropped here.
    void paneDropped(const QString &draggedId);
    void stateChanged(Pane *pane, PaneState previous);
    void terminalClosed(Pane *pane);
    void closeRequested(Pane *pane);
    void minimizeRequested(Pane *pane);
    void shortcutCheck(QKeyEvent *event, bool &override);

private Q_SLOTS:
    void onOverrideShortcut(QKeyEvent *event, bool &override);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void start(const QString &shell, const QString &resumeSession);
    // Makes the Konsole part, in the pane's start: false when it cannot be loaded.
    bool createTerminal();
    // Starts the pane's shell with the command; for a refused harness with the reason
    // printed in its place, and the pane shows exited.
    void launch(const QString &shell, const QString &resumeSession, const HarnessCheck &check);
    // The check of the pane's harness for its account: at once, or for omp once the shell
    // has told where it is (at Konvoy's start) and omp's logins are read, when the last
    // read is older than maxAgeMs. Never waits: next comes later then.
    void checkHarness(qint64 maxAgeMs, const std::function<void(const HarnessCheck &)> &next);
    // What the pane's shell runs: the account's command for the harness, with omp's
    // extension and the chat to continue. resumes: whether it continues that chat.
    QString launchCommand(const QString &resumeSession, bool *resumes = nullptr) const;
    // Prints why the harness cannot start, in place of it.
    QString refusalCommand(const HarnessCheck &check) const;
    // For omp lacking the account's login (HarnessCheck::loginHelps): says so and runs
    // omp's login in OmpDir, as the login check reads it, then a fresh shell. Its end,
    // logged in, failed or cancelled, comes back as a LoginEnded event, and the pane
    // checks again (see restart).
    QString loginCommand(const HarnessCheck &check) const;
    // Prints what came of omp's login when omp still lacks the account's.
    QString loginOutcomeCommand(const HarnessCheck &check) const;
    // Restart's work: checks the harness again and starts it, or logs in to omp first
    // when logIn and only that login is missing, or prints why it cannot start. Without
    // logIn (after a login) it waits for the shell to be free, see whenShellFree.
    void restart(bool logIn);
    // Calls next(true) once nothing runs in the foreground of the pane's shell, polling
    // until `until` (ms since the epoch), else next(false).
    void whenShellFree(qint64 until, const std::function<void(bool)> &next);
    // Types what restart() decided into the shell, unless it was not free.
    void restartWith(const HarnessCheck &check, bool logIn, bool shellFree, const QPointer<QWidget> &focus);
    void setAccount(const Account &account);
    void releaseReservedShortcuts();
    void adoptSession();
    void setCaption(const QString &caption);
    void takeTitle(const QString &title);
    void stopSpinning();
    void setState(PaneState state);
    void watchClaude();
    void watchProgram();
    void openEventFile();
    void readEvents();
    void applyEvent(const QStringList &fields);
    void recompute();
    void checkAnswered();
    void checkBackground();
    // Forgets the last omp's extension and takes its notice away: at a start, a session
    // start and the end of omp.
    void awaitExtension();
    // omp's title shows: its extension's SessionStart follows, or checkExtension() says
    // in the pane that omp runs without it.
    void expectExtension();
    void checkExtension();
    void showNotice(bool shown);

    const Config *m_config;
    QString m_id;
    Account m_account;
    Harness m_harness;
    QString m_folder;
    QString m_title;
    PaneState m_state = PaneState::Starting;
    qint64 m_stateSince = 0;
    bool m_current = false;
    bool m_minimized = false;

    PaneHeader *m_header = nullptr;
    QLabel *m_waiting = nullptr; // in the terminal's place until the pane starts
    QLabel *m_notice = nullptr;  // above the terminal while omp runs without the extension
    QWidget *m_dropOverlay = nullptr;
    QPointer<KParts::ReadOnlyPart> m_part;
    TerminalInterface *m_terminal = nullptr;
    bool m_launched = false; // the shell runs; an omp pane starts it once its login is checked
    bool m_restarting = false; // a restart waits for the shell's PATH or omp's logins
    bool m_refused = false;    // the harness was refused: the shell only printed why, or logs in
    bool m_logIn = false;      // logs in at the start when omp lacks only the login
    bool m_loggingIn = false;  // the shell runs omp's login: that omp is not the pane's
    QList<Login> m_loginsBefore; // omp's logins when that login began
    QString m_sessionPath; // D-Bus path of the Konsole session inside this process
    qint64 m_claudePid = 0; // the harness's process (claude or omp) last seen in this pane
    QString m_sessionId;

    // State tracking. The hooks say what Claude is waiting for, the animated
    // symbol in Claude's terminal title says whether it is working.
    QString m_eventFile;
    qint64 m_eventOffset = 0;
    QByteArray m_eventBuffer;
    PaneState m_hookState = PaneState::Starting;
    bool m_titleSeen = false;    // titles with a status symbol arrived (omp: and no plain one since)
    bool m_animating = false;    // the symbol spins: Claude is working
    qint64 m_workingSince = 0;   // when it last started spinning
    qint64 m_promptAt = 0;       // last UserPromptSubmit
    bool m_seen = true;          // false from a new turn until the user looks
    // A spin that began outside a turn (omp compacting, or a handoff by Konvoy's
    // extension): the state before it, which comes back when it stops unless an
    // event came in meanwhile.
    bool m_quietSpin = false;
    PaneState m_quietState = PaneState::Idle;
    bool m_quietSeen = true;
    bool m_exited = false;
    qint64 m_lastEventAt = 0;
    qint64 m_dialogAt = 0;       // when the last permission or question hook ran
    PaneState m_dialogState = PaneState::Question; // what that hook said the dialog wants
    qint64 m_answerKeyAt = 0;
    QStringList m_backgroundTasks;
    qint64 m_pausedUntil = 0;    // omp's extension: the end of a wait before a retry
    int m_quietChecks = 0;       // checks in a row without a background shell
    bool m_extensionSeen = false; // this omp's extension has sent its SessionStart
    QTimer *m_extensionWait = nullptr; // runs from omp's first title until then
    bool m_programSeen = false;  // a program pane's program has run
};
