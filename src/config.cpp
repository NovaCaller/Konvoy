#include "config.h"

#include <KConfigGroup>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

namespace
{
// Bright violet, magenta and cyan first. Account colours stay clear of the state colours
// (orange, yellow, green, grey, red); the cyan is lighter than the working blue.
const QList<QColor> &palette()
{
    static const QList<QColor> colors{QColor(177, 77, 255), QColor(255, 61, 200), QColor(24, 224, 255), QColor(201, 162, 107),
                                      QColor(121, 134, 203), QColor(156, 204, 101), QColor(240, 98, 146),  QColor(77, 182, 172)};
    return colors;
}

constexpr int maxRecentFolders = 12;
}

bool Harness::isChatId(const QString &id)
{
    static const QRegularExpression word(QStringLiteral("^[0-9A-Za-z][0-9A-Za-z_-]{0,127}\\z"));
    return word.match(id).hasMatch();
}

QList<QPair<QByteArray, QString>> Account::harnessVariables() const
{
    if (!harness) {
        return {};
    }
    return {{QByteArrayLiteral("KONVOY_ACCOUNT"), key}, {QByteArrayLiteral("KONVOY_ACCOUNT_VALUE"), harness->values.value(key)}};
}

Config::Config(const QString &file)
{
    m_config = file.isEmpty() ? KSharedConfig::openConfig(QStringLiteral("konvoyrc"))
                              : KSharedConfig::openConfig(QFileInfo(file).absoluteFilePath(), KConfig::SimpleConfig);
    // A test config keeps its own state, so it never reopens the real panes.
    m_state = file.isEmpty() ? KSharedConfig::openStateConfig(QStringLiteral("konvoystaterc"))
                             : KSharedConfig::openConfig(QFileInfo(file).absoluteFilePath() + QStringLiteral(".state"), KConfig::SimpleConfig);
    m_usageKeep = file.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + QStringLiteral("/konvoy-usage.json")
                                 : QFileInfo(file).absoluteFilePath() + QStringLiteral(".usage.json");
    loadAccounts();
    loadHarnesses();
}

void Config::loadAccounts()
{
    const QStringList keys = m_config->group(QStringLiteral("General")).readEntry("Accounts", QStringList());
    // A palette colour follows the entry's place in the list, so giving one entry its
    // own colour changes no other entry's.
    int paletteIndex = 0;
    for (const QString &key : keys) {
        const KConfigGroup g = m_config->group(QStringLiteral("Account ") + key);
        Account a;
        a.key = key;
        a.name = g.readEntry("Name", key);
        a.command = g.readEntry("Command", QStringLiteral("claude"));
        a.configDir = QDir::cleanPath(expandHome(g.readEntry("ConfigDir", QStringLiteral("~/.claude"))));
        a.color = QColor::fromString(g.readEntry("Color", QString()));
        if (!a.color.isValid()) {
            a.color = palette().at(paletteIndex % palette().size());
        }
        ++paletteIndex;
        a.defaultHarness = g.readEntry("Harness", QString());
        m_accounts.append(a);
    }
    if (m_accounts.isEmpty()) {
        m_accounts.append(Account{QStringLiteral("A"), QStringLiteral("claude"), QStringLiteral("claude"),
                                  QDir::cleanPath(expandHome(QStringLiteral("~/.claude"))), palette().first()});
    }
    const QStringList programs = m_config->group(QStringLiteral("General")).readEntry("Programs", QStringList());
    for (const QString &key : programs) {
        const KConfigGroup g = m_config->group(QStringLiteral("Program ") + key);
        Account a;
        a.key = key;
        a.name = g.readEntry("Name", key);
        a.command = g.readEntry("Command", QString());
        a.program = true;
        a.status = g.readEntry("Status", QString());
        a.statusEvery = qBound(2, g.readEntry("StatusEvery", 10), 3600);
        a.badge = g.readEntry("Badge", QString());
        a.color = QColor::fromString(g.readEntry("Color", QString()));
        if (!a.color.isValid()) {
            a.color = palette().at(paletteIndex % palette().size());
        }
        ++paletteIndex;
        if (account(key) || a.command.isEmpty()) {
            qWarning("konvoy: program %s needs a Command and a letter no account uses", qPrintable(key));
            continue;
        }
        m_programs.append(a);
    }
}

void Config::loadHarnesses()
{
    const KConfigGroup general = m_config->group(QStringLiteral("General"));
    for (const QString &key : general.readEntry("Harnesses", QStringList())) {
        const KConfigGroup g = m_config->group(QStringLiteral("Harness ") + key);
        Harness h;
        h.key = key;
        h.name = g.readEntry("Name", key);
        h.command = g.readEntry("Command", QString());
        h.resume = g.readEntry("Resume", QString());
        if (!h.resume.isEmpty() && !h.resume.contains(QLatin1String("{id}"))) {
            qWarning("konvoy: Resume of harness %s has no {id}, its chats start anew", qPrintable(key));
            h.resume.clear();
        }
        for (const Account &a : std::as_const(m_accounts)) {
            h.values.insert(a.key, g.readEntry(QStringLiteral("Value.") + a.key, QString()));
        }
        if (h.command.isEmpty() || harness(key) || key.compare(claudeKey(), Qt::CaseInsensitive) == 0) {
            qWarning("konvoy: harness %s needs a Command and a name that no other one uses", qPrintable(key));
            continue;
        }
        m_harnesses.append(h);
    }
    m_defaultHarness = general.readEntry("Harness", QString());
    QStringList chosen{m_defaultHarness};
    for (const Account &a : std::as_const(m_accounts)) {
        chosen.append(a.defaultHarness);
    }
    chosen.removeDuplicates();
    for (const QString &key : std::as_const(chosen)) {
        if (!key.isEmpty() && !harness(key) && key.compare(claudeKey(), Qt::CaseInsensitive) != 0) {
            qWarning("konvoy: no harness %s, Claude Code runs instead", qPrintable(key));
        }
    }
}

const Harness *Config::harness(const QString &key) const
{
    for (const Harness &h : m_harnesses) {
        if (h.key.compare(key, Qt::CaseInsensitive) == 0) {
            return &h;
        }
    }
    return nullptr;
}

const Harness *Config::defaultHarness(const Account &account) const
{
    return account.program ? nullptr : harness(account.defaultHarness.isEmpty() ? m_defaultHarness : account.defaultHarness);
}

Account Config::runWith(const Account &account, const Harness &harness)
{
    Account a;
    a.key = account.key;
    a.name = account.name;
    a.color = account.color;
    a.program = true;
    a.command = harness.command;
    a.harness = harness;
    return a;
}

const Account *Config::account(const QString &key) const
{
    for (const QList<Account> *list : {&m_accounts, &m_programs}) {
        for (const Account &a : *list) {
            if (a.key == key) {
                return &a;
            }
        }
    }
    return nullptr;
}

const Account *Config::accountForConfigDir(const QString &dir) const
{
    // An unset CLAUDE_CONFIG_DIR means the default ~/.claude.
    const QString wanted = QDir::cleanPath(expandHome(dir.isEmpty() ? QStringLiteral("~/.claude") : dir));
    for (const Account &a : m_accounts) {
        if (a.configDir == wanted) {
            return &a;
        }
    }
    return nullptr;
}

QString Config::shell() const
{
    QString s = m_config->group(QStringLiteral("General")).readEntry("Shell", QString());
    if (s.isEmpty()) {
        s = qEnvironmentVariable("SHELL", QStringLiteral("/bin/sh"));
    }
    return s;
}

QStringList Config::readFolders(const char *key) const
{
    QStringList out;
    for (const QString &f : m_config->group(QStringLiteral("Folders")).readEntry(key, QStringList())) {
        const QString path = QDir::cleanPath(expandHome(f));
        if (!path.isEmpty() && !out.contains(path)) {
            out.append(path);
        }
    }
    return out;
}

void Config::writeFolders(const char *key, const QStringList &folders)
{
    QStringList stored;
    for (const QString &f : folders) {
        stored.append(collapseHome(f));
    }
    KConfigGroup g = m_config->group(QStringLiteral("Folders"));
    g.writeEntry(key, stored);
    g.sync();
}

QStringList Config::pinnedFolders() const
{
    return readFolders("Pinned");
}

void Config::setPinnedFolders(const QStringList &folders)
{
    writeFolders("Pinned", folders);
}

QStringList Config::recentFolders() const
{
    return readFolders("Recent");
}

void Config::addRecentFolder(const QString &folder)
{
    QStringList recent = recentFolders();
    recent.removeAll(folder);
    recent.prepend(folder);
    while (recent.size() > maxRecentFolders) {
        recent.removeLast();
    }
    writeFolders("Recent", recent);
    KConfigGroup g = m_config->group(QStringLiteral("Folders"));
    g.writeEntry("Last", collapseHome(folder));
    g.sync();
}

QString Config::lastFolder() const
{
    const QString last = m_config->group(QStringLiteral("Folders")).readEntry("Last", QString());
    return last.isEmpty() ? QString() : QDir::cleanPath(expandHome(last));
}

int Config::columns() const
{
    return m_config->group(QStringLiteral("Layout")).readEntry("Columns", 0);
}

void Config::setColumns(int columns)
{
    KConfigGroup g = m_config->group(QStringLiteral("Layout"));
    g.writeEntry("Columns", columns);
    g.sync();
}

QString Config::usageExtraCommand() const
{
    return m_config->group(QStringLiteral("Usage")).readEntry("ExtraCommand", QString());
}

int Config::usageExtraInterval() const
{
    return m_config->group(QStringLiteral("Usage")).readEntry("ExtraInterval", 900);
}

QString Config::expandHome(const QString &path)
{
    if (path == QLatin1String("~")) {
        return QDir::homePath();
    }
    if (path.startsWith(QLatin1String("~/"))) {
        return QDir::homePath() + path.mid(1);
    }
    return path;
}

QString Config::collapseHome(const QString &path)
{
    const QString home = QDir::homePath();
    if (path == home) {
        return QStringLiteral("~");
    }
    if (path.startsWith(home + QLatin1Char('/'))) {
        return QLatin1Char('~') + path.mid(home.size());
    }
    return path;
}
