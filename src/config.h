#pragma once

#include <KSharedConfig>
#include <QColor>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

// The coding agent a pane runs for an account. An account runs both, or omp only (see
// Account::ompOnly); the new pane dialog picks one, starting from the account's Harness,
// then [General] Harness.
enum class Harness {
    Claude, // Claude Code: hooks in the account's settings.json, chats in ConfigDir/projects
    Omp,    // omp: Konvoy's extension passed on its command line, chats in OmpDir/sessions
};

namespace Harnesses
{
// "claude" or "omp": the config's and the state file's word for it.
QString key(Harness harness);
// "Claude Code" or "omp": what the dialog shows.
QString name(Harness harness);
std::optional<Harness> fromKey(const QString &key);
// The name the harness's process has in /proc/<pid>/comm.
QString process(Harness harness);
}

struct Account {
    QString key;       // also the letter on the badge
    QString name;
    QString command;   // run by the pane's shell to start Claude Code (or the program)
    QString configDir; // absolute, the account's CLAUDE_CONFIG_DIR; empty for a program and an omp-only account
    QString ompCommand; // run by the pane's shell to start omp for this account
    QString ompDir;     // absolute, the omp agent folder whose sessions/ holds its chats
    // OmpLogin as written: the login omp binds to when ConfigDir has no Claude login.
    QString ompLogin;
    std::optional<Harness> harness; // Harness: the one the dialog picks first for this account
    QColor color;
    // Another program instead of Claude Code, such as a chat with a local assistant.
    // Its pane has no folder, chats, hooks or usage; the state comes from its title.
    bool program = false;
    // A program's optional block in the sidebar: a command that prints its state as JSON,
    // run every statusEvery seconds (see ProgramStatusBlock), and a symbol for its badge.
    QString status;
    int statusEvery = 10;
    QString badge;

    QString commandFor(Harness harness) const { return harness == Harness::Omp && !program ? ompCommand : command; }
    // An account with an OmpLogin and neither ConfigDir nor Command runs omp only. Every
    // other one offers Claude Code too, also an old one that relies on ~/.claude.
    bool ompOnly() const { return !program && configDir.isEmpty(); }
};

// Konvoy's settings, ~/.config/konvoyrc unless another file is given.
class Config
{
public:
    explicit Config(const QString &file = QString());

    const QList<Account> &accounts() const { return m_accounts; }
    const QList<Account> &programs() const { return m_programs; }
    // An account or a program.
    const Account *account(const QString &key) const;
    const Account *accountForConfigDir(const QString &dir) const;

    QString shell() const;
    // The harness the new pane dialog picks first: [General] Harness, Claude Code by default.
    Harness defaultHarness() const { return m_defaultHarness; }

    QStringList pinnedFolders() const;
    void setPinnedFolders(const QStringList &folders);
    QStringList recentFolders() const;
    void addRecentFolder(const QString &folder);
    QString lastFolder() const;

    int columns() const; // 0 = automatic
    void setColumns(int columns);

    // [Omp]: an omp pane hands its chat off (omp's handoff compaction) once its login has
    // used this many percent of its 5 hour or of its 7 day window, if the chat holds at
    // least this many tokens. 0 percent never hands off for that window.
    int ompHandoffAt5h() const;
    int ompHandoffAt7d() const;
    int ompHandoffMinTokens() const;

    // [Usage]
    QString usageExtraCommand() const;  // optional, adds fields such as resets
    int usageExtraInterval() const;
    // The usage helper's copy on disk: konvoy-usage.json in the XDG state folder,
    // or "<file>.usage.json" next to a config given with --config.
    QString usageKeepFile() const { return m_usageKeep; }

    // Window layout and panes of the last run: konvoystaterc in the XDG state folder,
    // or "<file>.state" next to a config given with --config.
    KSharedConfigPtr state() const { return m_state; }

    static QString expandHome(const QString &path);
    static QString collapseHome(const QString &path);

private:
    void loadAccounts();
    QStringList readFolders(const char *key) const;
    void writeFolders(const char *key, const QStringList &folders);

    KSharedConfigPtr m_config;
    KSharedConfigPtr m_state;
    QString m_usageKeep;
    QList<Account> m_accounts;
    QList<Account> m_programs;
    Harness m_defaultHarness = Harness::Claude;
};
