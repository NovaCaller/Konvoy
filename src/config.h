#pragma once

#include <KSharedConfig>
#include <QColor>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

// Another coding agent that a pane can run in place of Claude Code. It has a login of
// its own; see docs/design.md, "Harnesses".
struct Harness {
    QString key; // its name in the config and in the saved layout
    QString name;
    QString command;                // run by the pane's shell
    QString resume;                 // the same, but continues the chat "{id}"; empty: it cannot
    QHash<QString, QString> values; // what it gets to know about an account, by account key
    // Ids end up in a shell command line, so only letters, digits, _ and - pass.
    static bool isChatId(const QString &id);
};

struct Account {
    QString key;       // also the letter on the badge
    QString name;
    QString command;   // run by the pane's shell
    QString configDir; // absolute, the account's CLAUDE_CONFIG_DIR; empty for a program
    QColor color;
    // Another program instead of Claude Code, such as a chat with a local assistant.
    // Its pane has no folder, chats, hooks or usage; the state comes from its title.
    bool program = false;
    // A program's optional block in the sidebar: a command that prints its state as JSON,
    // run every statusEvery seconds (see ProgramStatusBlock), and a symbol for its badge.
    QString status;
    int statusEvery = 10;
    QString badge;
    QString defaultHarness = QString(); // the account's own, empty for the general one
    // Set in a pane that runs a harness, see Config::runWith().
    std::optional<Harness> harness = std::nullopt;
    // What Konvoy tells the harness about the account, as environment variables.
    QList<QPair<QByteArray, QString>> harnessVariables() const;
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

    const QList<Harness> &harnesses() const { return m_harnesses; }
    // None for Claude Code, whose key is "claude", and for an unknown key.
    const Harness *harness(const QString &key) const;
    static QString claudeKey() { return QStringLiteral("claude"); }
    // What a new pane of the account runs, none for Claude Code.
    const Harness *defaultHarness(const Account &account) const;
    // The account as a pane with a harness shows it: a program with the account's badge
    // and name. Nothing of the account's Claude Code goes along.
    static Account runWith(const Account &account, const Harness &harness);

    QString shell() const;

    QStringList pinnedFolders() const;
    void setPinnedFolders(const QStringList &folders);
    QStringList recentFolders() const;
    void addRecentFolder(const QString &folder);
    QString lastFolder() const;

    int columns() const; // 0 = automatic
    void setColumns(int columns);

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
    void loadHarnesses();
    QStringList readFolders(const char *key) const;
    void writeFolders(const char *key, const QStringList &folders);

    KSharedConfigPtr m_config;
    KSharedConfigPtr m_state;
    QString m_usageKeep;
    QList<Account> m_accounts;
    QList<Account> m_programs;
    QList<Harness> m_harnesses;
    QString m_defaultHarness;
};
