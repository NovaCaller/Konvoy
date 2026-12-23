#pragma once

#include <QHash>
#include <QPointer>
#include <QWidget>

#include "config.h"
#include "theme.h"

class Pane;
class PaneGrid;
class Sidebar;
class UsageModel;
class KNotification;
class QKeyEvent;
class QSplitter;
class QTimer;

class MainWindow : public QWidget
{
    Q_OBJECT
public:
    explicit MainWindow(Config *config, QWidget *parent = nullptr);
    ~MainWindow() override;

    // Opens a pane without the dialog (command line --open, restore). With a session id
    // the pane continues that chat. Without a harness it takes the first one that works
    // for the account, in the order of the account's Harness and [General] Harness.
    // logIn (the dialog): an omp pane whose login omp lacks logs in to it at once; else
    // it says so, and its Restart logs in.
    Pane *openPane(const QString &accountKey, const QString &folder, const QString &resumeSession = QString(),
                   std::optional<Harness> harness = std::nullopt, bool logIn = false);
    // Reopens the panes of the last run with their layout and continues their chats.
    void restoreSession();

public Q_SLOTS:
    void newPane();
    void closeCurrentPane();
    void closePane(Pane *pane);
    void minimizePane(Pane *pane);
    void jumpTo(int number);

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void setupShortcuts();
    void scheduleSave();
    void saveSession();
    void setSidebarCollapsed(bool collapsed);
    Pane *paneById(const QString &id) const;
    Pane *selectedPane() const;
    void adoptPane(Pane *pane);
    void makeCurrent(Pane *pane);
    void stepPane(int steps);
    void updateSelection();
    void onFocusChanged(QWidget *old, QWidget *now);
    void onShortcutCheck(QKeyEvent *event, bool &override);
    void panesChanged();
    void onPaneState(Pane *pane, PaneState previous);
    void notify(Pane *pane);
    void setSound(bool on);
    void playSound();
    void updateBadge();
    void sendBadge(int count);
    void showPane(Pane *pane);
    void tickSpinner();

    Config *m_config;
    QSplitter *m_split;
    UsageModel *m_usage;
    Sidebar *m_sidebar;
    PaneGrid *m_grid;
    QTimer *m_spinner;
    QHash<Pane *, QPointer<KNotification>> m_notifications;
    QTimer *m_saveTimer;
    bool m_restoring = false;
    bool m_closing = false;
    int m_badgeCount = -1; // last number sent to the taskbar; -1 = none yet
    bool m_sound = false;  // a sound when a pane stops working
    qint64 m_soundAt = 0;  // when the last one played
    KNotification *m_soundEvent = nullptr;
    int m_sidebarWidth = 290;
};
