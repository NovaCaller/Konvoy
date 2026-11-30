#include "config.h"

#include <KConfigGroup>
#include <QDir>
#include <QFileInfo>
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

const QString ompDefaultCommand = QStringLiteral("omp");
const QString ompDefaultDir = QStringLiteral("~/.omp/agent");
}

namespace Harnesses
{
QString key(Harness harness)
{
    return harness == Harness::Omp ? QStringLiteral("omp") : QStringLiteral("claude");
}

QString name(Harness harness)
{
    return harness == Harness::Omp ? QStringLiteral("omp") : QStringLiteral("Claude Code");
}

std::optional<Harness> fromKey(const QString &key)
{
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("claude")) {
        return Harness::Claude;
    }
    if (k == QLatin1String("omp")) {
        return Harness::Omp;
    }
    return std::nullopt;
}

QString process(Harness harness)
{
    // omp renames its process (prctl PR_SET_NAME) from bun to omp at start.
    return harness == Harness::Omp ? QStringLiteral("omp") : QStringLiteral("claude");
}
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
}

void Config::loadAccounts()
{
    // Read once, so a wrong word is reported once.
    const QString defaultHarness = m_config->group(QStringLiteral("General")).readEntry("Harness", QString());
    if (!defaultHarness.isEmpty()) {
        const std::optional<Harness> harness = Harnesses::fromKey(defaultHarness);
        if (!harness) {
            qWarning("konvoy: [General] Harness is claude or omp, not %s; using claude", qPrintable(defaultHarness));
        }
        m_defaultHarness = harness.value_or(Harness::Claude);
    }
    const QStringList keys = m_config->group(QStringLiteral("General")).readEntry("Accounts", QStringList());
    // A palette colour follows the entry's place in the list, so giving one entry its
    // own colour changes no other entry's.
    int paletteIndex = 0;
    for (const QString &key : keys) {
        const KConfigGroup g = m_config->group(QStringLiteral("Account ") + key);
        Account a;
        a.key = key;
        a.name = g.readEntry("Name", key);
        a.ompLogin = g.readEntry("OmpLogin", QString()).trimmed();
        // Neither ConfigDir nor Command, but an OmpLogin: the account runs omp only.
        const QString configDir = g.readEntry("ConfigDir", QString()).trimmed();
        const QString command = g.readEntry("Command", QString()).trimmed();
        if (a.ompLogin.isEmpty() || !configDir.isEmpty() || !command.isEmpty()) {
            a.command = command.isEmpty() ? QStringLiteral("claude") : command;
            a.configDir = QDir::cleanPath(expandHome(configDir.isEmpty() ? QStringLiteral("~/.claude") : configDir));
        }
        const QString ompCommand = g.readEntry("OmpCommand", QString()).trimmed();
        a.ompCommand = ompCommand.isEmpty() ? ompDefaultCommand : ompCommand;
        const QString ompDir = g.readEntry("OmpDir", QString()).trimmed();
        a.ompDir = QDir::cleanPath(expandHome(ompDir.isEmpty() ? ompDefaultDir : ompDir));
        const QString harness = g.readEntry("Harness", QString());
        if (!harness.isEmpty()) {
            a.harness = Harnesses::fromKey(harness);
            if (!a.harness) {
                qWarning("konvoy: Harness of account %s is claude or omp, not %s; ignored", qPrintable(key), qPrintable(harness));
            }
        }
        a.color = QColor::fromString(g.readEntry("Color", QString()));
        if (!a.color.isValid()) {
            a.color = palette().at(paletteIndex % palette().size());
        }
        ++paletteIndex;
        m_accounts.append(a);
    }
    if (m_accounts.isEmpty()) {
        Account a;
        a.key = QStringLiteral("A");
        a.name = QStringLiteral("claude");
        a.command = QStringLiteral("claude");
        a.configDir = QDir::cleanPath(expandHome(QStringLiteral("~/.claude")));
        a.ompCommand = ompDefaultCommand;
        a.ompDir = QDir::cleanPath(expandHome(ompDefaultDir));
        a.color = palette().first();
        m_accounts.append(a);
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
        if (!a.configDir.isEmpty() && a.configDir == wanted) {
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

int Config::ompHandoffAt5h() const
{
    return qBound(0, m_config->group(QStringLiteral("Omp")).readEntry("HandoffAt5h", 95), 100);
}

int Config::ompHandoffAt7d() const
{
    return qBound(0, m_config->group(QStringLiteral("Omp")).readEntry("HandoffAt7d", 99), 100);
}

int Config::ompHandoffMinTokens() const
{
    return qMax(0, m_config->group(QStringLiteral("Omp")).readEntry("HandoffMinTokens", 100000));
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
