#include "omplogins.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <unistd.h>
#include <utility>

namespace
{
const QString provider = QStringLiteral("anthropic");
// The variables omp's DirResolver takes its store's place from, and the ones its
// session folder names take the temp folder from, asked of the shell with its PATH.
const QStringList shellVariables{QStringLiteral("XDG_DATA_HOME"),
                                 QStringLiteral("PI_CONFIG_DIR"),
                                 QStringLiteral("TMPDIR"),
                                 QStringLiteral("TMP"),
                                 QStringLiteral("TEMP")};
constexpr int shellTimeoutMs = 5000;
constexpr int shellKillTimeoutMs = 500; // for one killed after that to end
constexpr int checkTimeoutMs = 15000;

QString lower(const QString &text)
{
    return text.trimmed().toLower();
}

// What omp's error output says went wrong, in one short line for the pane and the
// dialog: the line that names the error, which source lines and a stack may surround,
// else the last one. Without emails, which an error may name.
QString shortError(const QString &output)
{
    static const QRegularExpression escapes(QStringLiteral("\\x{1B}\\[[0-9;]*[A-Za-z]|[^\\P{C}\\n]"));
    static const QRegularExpression named(QStringLiteral("^(?:\\w*error|E[A-Z]+):.*$"), QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression email(QStringLiteral("[^\\s\"'<>()=:|]+@[^\\s\"'<>()|]+"));
    constexpr qsizetype most = 120;
    const QString text = QString(output).remove(escapes).trimmed();
    const QRegularExpressionMatch match = named.match(text);
    QString line = (match.hasMatch() ? match.captured() : text.section(QLatin1Char('\n'), -1)).trimmed();
    line.replace(email, QStringLiteral("…"));
    return line.size() > most ? line.left(most - 1) + QStringLiteral("…") : line;
}

// "email:<email>|org:<id>" or the same without "email:", as omp's identity key and an
// OmpLogin line write it. Anything else after the email (an organization's name) fails.
std::optional<Login> parseKey(const QString &text)
{
    QString rest = text.trimmed();
    if (rest.startsWith(QLatin1String("email:"), Qt::CaseInsensitive)) {
        rest = rest.mid(6);
    }
    const QStringList parts = rest.split(QLatin1Char('|'));
    Login login;
    login.email = lower(parts.first());
    if (!login.email.contains(QLatin1Char('@')) || login.email.contains(QLatin1Char(' '))) {
        return std::nullopt;
    }
    for (qsizetype i = 1; i < parts.size(); ++i) {
        const QString part = parts.at(i).trimmed();
        if (!part.startsWith(QLatin1String("org:"), Qt::CaseInsensitive) || !login.org.isEmpty()) {
            return std::nullopt;
        }
        login.org = lower(part.mid(4));
        if (login.org.isEmpty()) {
            return std::nullopt;
        }
    }
    return login;
}

// The login's email with its organization, to tell it from one of the same email in
// another: by name where that tells them apart, else by id.
QString withOrg(const Login &login, const Login &other)
{
    const bool names = !login.orgName.isEmpty() && !other.orgName.isEmpty() && login.orgName != other.orgName;
    return QStringLiteral("%1 (%2)").arg(login.email, names ? login.orgName : QStringLiteral("organization ") + login.org);
}

// .claude.json is big and Claude Code rewrites it often; it is parsed again only when
// it changed.
struct CachedLogin {
    QDateTime modified;
    qint64 size = -1;
    std::optional<Login> login;
};

std::optional<Login> loginFromFile(const QString &path)
{
    static QHash<QString, CachedLogin> cache;
    const QFileInfo info(path);
    if (!info.exists()) {
        cache.remove(path);
        return std::nullopt;
    }
    CachedLogin &entry = cache[path];
    if (entry.modified == info.lastModified() && entry.size == info.size()) {
        return entry.login;
    }
    entry.modified = info.lastModified();
    entry.size = info.size();
    entry.login.reset();
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject account = QJsonDocument::fromJson(f.readAll()).object().value(QLatin1String("oauthAccount")).toObject();
        Login login;
        login.email = lower(account.value(QLatin1String("emailAddress")).toString());
        login.org = lower(account.value(QLatin1String("organizationUuid")).toString());
        login.orgName = account.value(QLatin1String("organizationName")).toString();
        if (login.isValid() && !login.org.isEmpty()) {
            entry.login = login;
        }
    }
    return entry.login;
}

// ------------------------------------------------------------------ shell PATH

struct ShellPath {
    QString shell;
    QProcess *process = nullptr; // the shell asked for its PATH
    // The shell is asked for its variables only: omp is in Konvoy's own PATH, which
    // stays the one omp is found and run in.
    bool variablesOnly = false;
    // path and omp are found. A lookup again keeps them until the shell answers.
    bool known = false;
    // The shell has answered once, or failed to: variables holds all it will tell.
    bool answered = false;
    QStringList path;
    QString omp;
    QHash<QString, QString> variables; // of shellVariables, once the shell told them
};

ShellPath &shellPath()
{
    static ShellPath state;
    return state;
}

QStringList ownPath()
{
    return qEnvironmentVariable("PATH").split(QLatin1Char(':'), Qt::SkipEmptyParts);
}

// In the shell's answer each value follows its marker, on a line of its own.
QString marker(const QString &name)
{
    return QStringLiteral("@@konvoy-%1@@").arg(name);
}

// Lines from the shell's start files may come first; the last marked line counts.
std::optional<QString> markedValue(const QString &out, const QString &name)
{
    const QString mark = marker(name);
    const qsizetype at = out.lastIndexOf(mark);
    if (at < 0) {
        return std::nullopt;
    }
    return out.mid(at + mark.size()).section(QLatin1Char('\n'), 0, 0);
}

// The shell has answered, or ended or was given up without an answer: the PATH and omp
// are known. Asked for its variables only, it changes neither.
void takeShell(QProcess *process)
{
    ShellPath &s = shellPath();
    if (s.process != process) {
        return; // taken already
    }
    s.process = nullptr;
    s.answered = true;
    const QString out = QString::fromLocal8Bit(process->readAllStandardOutput());
    const std::optional<QString> pathValue = markedValue(out, QStringLiteral("PATH"));
    for (const QString &name : shellVariables) {
        if (const std::optional<QString> value = markedValue(out, name)) {
            s.variables.insert(name, *value);
        }
    }
    if (s.variablesOnly) {
        if (!pathValue) {
            qWarning("konvoy: could not read the variables of %s; omp's store is looked for with Konvoy's own", qPrintable(s.shell));
        }
        Q_EMIT Omp::Notifier::instance()->shellAnswered();
        return;
    }
    const QStringList path = pathValue.value_or(QString()).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (!path.isEmpty()) {
        s.path = path;
    } else if (s.known) {
        qWarning("konvoy: could not read the PATH of %s again; keeping the one read before", qPrintable(s.shell));
    } else {
        qWarning("konvoy: could not read the PATH of %s; looking for omp in Konvoy's own PATH only", qPrintable(s.shell));
        s.path = ownPath();
    }
    s.omp = QStandardPaths::findExecutable(QStringLiteral("omp"), s.path);
    s.known = true;
    Q_EMIT Omp::Notifier::instance()->shellAnswered();
}

// Asks the shell in the background. A full ask while one for the variables only runs
// joins it, and its answer is taken whole.
void startShell(bool variablesOnly = false)
{
    ShellPath &s = shellPath();
    if (s.process) {
        s.variablesOnly = s.variablesOnly && variablesOnly;
        return;
    }
    s.variablesOnly = variablesOnly;
    if (s.shell.isEmpty()) {
        s.shell = qEnvironmentVariable("SHELL", QStringLiteral("/bin/sh"));
    }
    // Deleting a QProcess waits for the shell to end, and one hung in a start file, on a
    // dead mount for one, may not end even when killed. So it has no parent and goes by
    // itself once the shell has ended, also long after it was given up. One that still
    // runs when Konvoy quits is only killed, as the Notifier goes with the application.
    Omp::Notifier *notifier = Omp::Notifier::instance();
    auto *process = new QProcess;
    s.process = process;
    QObject::connect(process, &QProcess::stateChanged, process, [process](QProcess::ProcessState state) {
        if (state == QProcess::NotRunning) {
            process->deleteLater();
        }
    });
    QObject::connect(notifier, &QObject::destroyed, process, &QProcess::kill);
    process->setProgram(s.shell);
    // As the panes start it: interactive, so it reads the files that set PATH. omp sees
    // only the variables the shell exports, which printenv prints (nothing when unset).
    QString command = QStringLiteral("printf '\\n%1%s\\n' \"$PATH\"").arg(marker(QStringLiteral("PATH")));
    for (const QString &name : shellVariables) {
        command += QStringLiteral("; printf '%1'; printenv %2; printf '\\n'").arg(marker(name), name);
    }
    process->setArguments({QStringLiteral("-i"), QStringLiteral("-c"), command});
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    // In a session of its own: an interactive shell takes over the terminal Konvoy was
    // started from, if any, for its own process group, and one killed for taking too
    // long would leave the terminal to it.
    process->setChildProcessModifier([] {
        ::setsid();
    });
    QObject::connect(process, &QProcess::finished, notifier, [process] {
        takeShell(process);
    });
    QObject::connect(process, &QProcess::errorOccurred, notifier, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            takeShell(process);
        }
    });
    // A shell that does not answer in time is given up, whether the kill ends it or not.
    QTimer::singleShot(shellTimeoutMs, process, [process] {
        process->kill();
        QTimer::singleShot(shellKillTimeoutMs, process, [process] {
            takeShell(process);
        });
    });
    process->start();
}

// omp where Konvoy finds it itself is known at once. The shell is still asked, in the
// background, for the variables the panes' omp runs with.
bool takeOwnOmp()
{
    ShellPath &s = shellPath();
    s.omp = QStandardPaths::findExecutable(QStringLiteral("omp"));
    if (s.omp.isEmpty()) {
        return false;
    }
    s.path = ownPath();
    s.known = true;
    startShell(true);
    return true;
}

// Waits for a shell ask under way, giving it up after its time.
void waitForShell()
{
    if (QProcess *process = shellPath().process) {
        if (!process->waitForFinished(shellTimeoutMs)) {
            process->kill();
            process->waitForFinished(shellKillTimeoutMs);
        }
        takeShell(process); // when it has not ended even so
    }
}

const ShellPath &resolved()
{
    ShellPath &s = shellPath();
    if (s.known || takeOwnOmp()) {
        return s;
    }
    // The first lookup only: a caller that needs the answer before the shell gave it
    // waits for it.
    startShell();
    waitForShell();
    return s;
}
}

// ---------------------------------------------------------------- Login

QString Login::key() const
{
    return QStringLiteral("email:") + ompLoginText();
}

QString Login::ompLoginText() const
{
    return org.isEmpty() ? email : email + QStringLiteral("|org:") + org;
}

bool Login::matches(const Login &other) const
{
    return email == other.email && (org.isEmpty() || other.org.isEmpty() || org == other.org);
}

namespace Logins
{
std::optional<Login> claude(const Account &account)
{
    if (account.program || account.configDir.isEmpty()) {
        return std::nullopt;
    }
    // Claude Code keeps it in the config dir, or next to it for the default ~/.claude.
    // Compared as written, symlinks not followed, as Konvoy's omp extension does.
    QStringList files{account.configDir + QStringLiteral("/.claude.json")};
    if (QDir::cleanPath(account.configDir) == QDir::cleanPath(QDir::homePath() + QStringLiteral("/.claude"))) {
        files.append(QDir::homePath() + QStringLiteral("/.claude.json"));
    }
    for (const QString &file : std::as_const(files)) {
        if (const std::optional<Login> login = loginFromFile(file)) {
            return login;
        }
    }
    return std::nullopt;
}

std::optional<Login> parse(const QString &ompLogin)
{
    return ompLogin.trimmed().isEmpty() ? std::nullopt : parseKey(ompLogin);
}

std::optional<Login> named(const Account &account)
{
    if (const std::optional<Login> login = claude(account)) {
        return login;
    }
    return parse(account.ompLogin);
}

bool ompLoginIgnored(const Account &account)
{
    if (account.program || account.ompLogin.trimmed().isEmpty()) {
        return false;
    }
    const std::optional<Login> login = claude(account);
    if (!login) {
        return false;
    }
    const std::optional<Login> set = parse(account.ompLogin);
    return !set || !set->matches(*login);
}

QList<Login> matching(const Login &wanted, const QList<Login> &logins)
{
    QList<Login> found;
    QList<Login> exact; // of wanted's organization
    for (const Login &login : logins) {
        if (wanted.matches(login)) {
            found.append(login);
            if (!wanted.org.isEmpty() && login.org == wanted.org) {
                exact.append(login);
            }
        }
    }
    return exact.isEmpty() ? found : exact;
}
}

// ---------------------------------------------------------------- Omp

namespace Omp
{
Notifier::Notifier(QObject *parent)
    : QObject(parent)
{
}

Notifier *Notifier::instance()
{
    static Notifier *notifier = new Notifier(QCoreApplication::instance());
    return notifier;
}

void prefetch(const QString &shell)
{
    ShellPath &s = shellPath();
    if (s.known || s.process) {
        return;
    }
    s.shell = shell;
    if (!takeOwnOmp()) {
        startShell();
    }
}

QString executable()
{
    return resolved().omp;
}

bool installed()
{
    return !executable().isEmpty();
}

bool known()
{
    return shellPath().known;
}

bool lookAgain(bool askShell)
{
    ShellPath &s = shellPath();
    if (s.process && !s.variablesOnly) {
        return true; // the shell is being asked
    }
    if (!s.known) {
        return false; // not looked for yet
    }
    if (!s.omp.isEmpty()) {
        if (QFileInfo(s.omp).isExecutable()) {
            return false; // found
        }
        s.omp.clear(); // gone since it was found: looked for as if never found
    }
    const QString own = QStandardPaths::findExecutable(QStringLiteral("omp"));
    if (!own.isEmpty()) {
        s.omp = own;
        s.path = ownPath();
        return false;
    }
    s.omp = QStandardPaths::findExecutable(QStringLiteral("omp"), s.path);
    if (s.omp.isEmpty() && askShell) {
        startShell();
        return s.process != nullptr;
    }
    return false;
}

QString variable(const QString &name)
{
    const ShellPath &s = shellPath();
    const auto it = s.variables.constFind(name);
    return it != s.variables.constEnd() ? it.value() : qEnvironmentVariable(name.toLocal8Bit().constData());
}

bool variablesKnown()
{
    return shellPath().answered;
}

void waitForVariables()
{
    resolved();
    waitForShell();
}

QProcessEnvironment environment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const ShellPath &s = resolved();
    env.insert(QStringLiteral("PATH"), s.path.join(QLatin1Char(':')));
    for (auto it = s.variables.cbegin(); it != s.variables.cend(); ++it) {
        if (it.value().isEmpty()) {
            env.remove(it.key());
        } else {
            env.insert(it.key(), it.value());
        }
    }
    return env;
}

QStringList loginArguments()
{
    return {QStringLiteral("login"), provider};
}

QString extension()
{
    return QStringLiteral(KONVOY_LIBEXECDIR "/konvoy-omp.ts");
}
}

// ---------------------------------------------------------------- OmpLoginCheck

OmpLoginCheck::OmpLoginCheck(QObject *parent)
    : QObject(parent)
{
    // Held checks start once the shell has told the variables omp's store goes by.
    connect(Omp::Notifier::instance(), &Omp::Notifier::shellAnswered, this, [this] {
        const QSet<QString> held = std::exchange(m_held, {});
        for (const QString &ompDir : held) {
            if (!m_running.contains(ompDir)) {
                start(ompDir);
            }
        }
    });
}

OmpLoginCheck *OmpLoginCheck::instance()
{
    static OmpLoginCheck *check = new OmpLoginCheck(QCoreApplication::instance());
    return check;
}

const OmpLogins *OmpLoginCheck::result(const QString &ompDir) const
{
    const auto it = m_results.constFind(ompDir);
    return it == m_results.constEnd() ? nullptr : &it.value();
}

const OmpLogins *OmpLoginCheck::request(const QString &ompDir, qint64 maxAgeMs)
{
    const OmpLogins *last = result(ompDir);
    if (last && QDateTime::currentMSecsSinceEpoch() - last->at < maxAgeMs) {
        return last;
    }
    if (!Omp::installed()) {
        OmpLogins none;
        none.error = QStringLiteral("omp not found");
        none.at = QDateTime::currentMSecsSinceEpoch();
        m_results.insert(ompDir, none);
        return result(ompDir);
    }
    if (m_running.contains(ompDir) || m_held.contains(ompDir)) {
        return nullptr;
    }
    if (Omp::variablesKnown()) {
        start(ompDir);
    } else {
        m_held.insert(ompDir);
    }
    return nullptr;
}

const OmpLogins *OmpLoginCheck::wait(const QString &ompDir, qint64 maxAgeMs)
{
    if (const OmpLogins *done = request(ompDir, maxAgeMs)) {
        return done;
    }
    // finished() comes out of waitForFinished, and take() stores the result. A held
    // check starts from the shell's answer.
    if (m_held.contains(ompDir)) {
        Omp::waitForVariables();
    }
    if (QProcess *process = m_running.value(ompDir)) {
        process->waitForFinished(checkTimeoutMs);
        if (m_running.value(ompDir) == process) {
            process->kill();
            process->waitForFinished(500);
        }
    }
    return result(ompDir);
}

void OmpLoginCheck::start(const QString &ompDir)
{
    auto *process = new QProcess(this);
    QProcessEnvironment env = Omp::environment();
    env.insert(QStringLiteral("PI_CODING_AGENT_DIR"), ompDir);
    process->setProcessEnvironment(env);
    process->setProgram(Omp::executable());
    process->setArguments({QStringLiteral("usage"), QStringLiteral("accounts"), QStringLiteral("--json")});
    process->setStandardInputFile(QProcess::nullDevice());
    m_running.insert(ompDir, process);
    connect(process, &QProcess::finished, this, [this, ompDir, process] {
        take(ompDir, process);
    });
    connect(process, &QProcess::errorOccurred, this, [this, ompDir, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            take(ompDir, process);
        }
    });
    // A hanging omp must not keep the dialog waiting.
    QTimer::singleShot(checkTimeoutMs, process, [process] {
        if (process->state() != QProcess::NotRunning) {
            process->kill();
        }
    });
    process->start();
}

void OmpLoginCheck::take(const QString &ompDir, QProcess *process)
{
    if (m_running.value(ompDir) != process) {
        return; // reported already
    }
    m_running.remove(ompDir);
    process->deleteLater();

    OmpLogins out;
    out.at = QDateTime::currentMSecsSinceEpoch();
    const QJsonObject doc = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
    const QString err = QString::fromLocal8Bit(process->readAllStandardError());
    if (process->error() == QProcess::FailedToStart) {
        out.error = QStringLiteral("omp could not be started: %1").arg(process->errorString());
    } else if (process->exitStatus() != QProcess::NormalExit) {
        out.error = QStringLiteral("omp usage accounts did not finish");
    } else if (process->exitCode() != 0 && !err.contains(QLatin1String("usage --help"))) {
        const QString said = shortError(err);
        out.error = said.isEmpty() ? QStringLiteral("omp usage accounts ended with exit code %1").arg(process->exitCode()) : said;
    } else if (process->exitCode() != 0 || !doc.value(QLatin1String("accounts")).isArray()) {
        // It ran but does not know the command, and then points to its help, or lists
        // something else: an older omp, which lacks what the extension needs too.
        out.error = QStringLiteral("omp gave no list of them. Konvoy needs omp 19.0.0 or newer.");
    } else {
        out.ok = true;
        for (const QJsonValue &value : doc.value(QLatin1String("accounts")).toArray()) {
            const QJsonObject row = value.toObject();
            if (row.value(QLatin1String("provider")).toString() != provider) {
                continue;
            }
            if (std::optional<Login> login = parseKey(row.value(QLatin1String("identityKey")).toString())) {
                login->orgName = row.value(QLatin1String("orgName")).toString();
                out.logins.append(*login);
            }
        }
    }
    m_results.insert(ompDir, out);
    // Queued: a start that fails at once ends here inside request(), before its caller
    // returned and connected. The result is stored now, so wait() needs no event loop.
    QMetaObject::invokeMethod(this, [this, ompDir] { Q_EMIT finished(ompDir); }, Qt::QueuedConnection);
}

// ---------------------------------------------------------------- Harnesses

namespace Harnesses
{
bool offered(const Account &account, Harness harness)
{
    if (account.program) {
        return false;
    }
    if (harness == Harness::Claude) {
        return !account.ompOnly();
    }
    return account.ompOnly() || !Omp::known() || Omp::installed();
}

QList<Harness> offered(const Account &account)
{
    QList<Harness> out;
    for (const Harness harness : {Harness::Claude, Harness::Omp}) {
        if (offered(account, harness)) {
            out.append(harness);
        }
    }
    return out;
}

QList<Harness> order(const Config &config, const Account &account)
{
    QList<Harness> out;
    for (const std::optional<Harness> &harness : {account.harness, std::optional<Harness>(config.defaultHarness())}) {
        if (harness && !out.contains(*harness)) {
            out.append(*harness);
        }
    }
    for (const Harness harness : {Harness::Claude, Harness::Omp}) {
        if (!out.contains(harness)) {
            out.append(harness);
        }
    }
    return out;
}

HarnessCheck check(const Account &account, Harness harness, const OmpLogins *ompLogins)
{
    HarnessCheck out;
    if (account.program) {
        return out;
    }
    const auto refuse = [&out](const QString &reason, const QString &detail = QString()) {
        out.state = HarnessCheck::State::Refused;
        out.reason = reason;
        out.detail = detail;
        return out;
    };
    if (harness == Harness::Claude) {
        return account.ompOnly() ? refuse(QStringLiteral("%1 runs omp only: it has an OmpLogin but no ConfigDir or Command.").arg(account.name)) : out;
    }
    if (!Omp::known()) {
        out.state = HarnessCheck::State::Pending;
        out.reason = QStringLiteral("Looking for omp…");
        return out;
    }
    if (!Omp::installed()) {
        return refuse(QStringLiteral("omp not found."),
                      QStringLiteral("Konvoy looks for omp in the PATH of your shell, %1, as the panes run it.").arg(Config::collapseHome(shellPath().shell)));
    }
    if (!QFileInfo(Omp::extension()).isReadable()) {
        return refuse(QStringLiteral("Konvoy's omp extension cannot be read: %1.").arg(Config::collapseHome(Omp::extension())),
                      QStringLiteral("Without it omp could use any of its logins. Installing Konvoy puts it there."));
    }
    const std::optional<Login> claude = Logins::claude(account);
    std::optional<Login> wanted = claude;
    if (!wanted && !account.ompLogin.trimmed().isEmpty()) {
        wanted = Logins::parse(account.ompLogin);
        if (!wanted) {
            return refuse(QStringLiteral("OmpLogin is neither an email nor <email>|org:<id>."),
                          QStringLiteral("konvoy --omp-logins prints a ready OmpLogin line for each of omp's logins."));
        }
    }
    if (!wanted) {
        return refuse(QStringLiteral("No login to bind omp to. Log in with this account's Claude Code, or set OmpLogin."),
                      QStringLiteral("konvoy --omp-logins prints a ready OmpLogin line for each of omp's logins."));
    }
    if (!ompLogins) {
        out.state = HarnessCheck::State::Pending;
        out.reason = QStringLiteral("Checking omp's logins…");
        return out;
    }
    const QString where = Config::collapseHome(account.ompDir);
    if (!ompLogins->ok) {
        return refuse(QStringLiteral("omp's logins could not be read: %1").arg(ompLogins->error), QStringLiteral("omp usage accounts --json, for %1.").arg(where));
    }
    const QList<Login> found = Logins::matching(*wanted, ompLogins->logins);
    const QString source = claude ? QStringLiteral("the Claude login of %1").arg(account.name) : QStringLiteral("OmpLogin");
    if (found.isEmpty()) {
        // A login of another email or organization in omp leaves this one refused all
        // the same: the account is only ever bound to its own.
        refuse(QStringLiteral("omp has no login for %1.").arg(source), QStringLiteral("Looked for %1 in %2.").arg(wanted->key(), where));
        out.loginHelps = true;
        out.wanted = *wanted;
        out.logins = ompLogins->logins;
        return out;
    }
    if (found.size() > 1) {
        QStringList orgs;
        for (const Login &login : found) {
            orgs.append(QStringLiteral("%1: %2").arg(login.orgName.isEmpty() ? QStringLiteral("(no name)") : login.orgName, login.ompLoginText()));
        }
        // Only an email alone matches several organizations; a Claude login always
        // names its own.
        const QString fix = wanted->org.isEmpty() ? QStringLiteral(" Add |org:<id> to OmpLogin.") : QString();
        return refuse(QStringLiteral("omp has several logins for %1.%2").arg(source, fix),
                      QStringLiteral("In %1:\n%2\nkonvoy --omp-logins prints the lines.").arg(where, orgs.join(QLatin1Char('\n'))));
    }
    out.detail = QStringLiteral("Bound to %1%2").arg(found.first().key(), found.first().orgName.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(found.first().orgName));
    return out;
}

QStringList loginOutcome(const Account &account, const QList<Login> &before, const HarnessCheck &check)
{
    if (check.logins.isEmpty()) {
        return {QStringLiteral("The login did not finish: omp still has no login for %1.").arg(account.name),
                QStringLiteral("Restart in the header tries again.")};
    }
    QList<Login> gained;
    Login other; // what the wanted login is told apart from: the new one, else one of its email
    for (const Login &login : check.logins) {
        if (std::none_of(before.cbegin(), before.cend(), [&login](const Login &old) {
                return old.key() == login.key();
            })) {
            gained.append(login);
        }
        if (login.email == check.wanted.email) {
            other = login;
        }
    }
    const bool one = gained.size() == 1;
    if (one) {
        other = gained.first();
    }
    const bool sameEmail = other.email == check.wanted.email;
    const QString wanted = sameEmail ? withOrg(check.wanted, other) : check.wanted.email;
    const QString what = sameEmail ? QStringLiteral("organization") : QStringLiteral("account");
    if (one) {
        return {QStringLiteral("You signed in as %1, but %2 needs %3.")
                    .arg(sameEmail ? withOrg(other, check.wanted) : other.email, account.name, wanted),
                QStringLiteral("Restart in the header logs in again; switch %1s in the browser first.").arg(what)};
    }
    // Cancelled, failed, or a login omp had already was renewed: the list is the same.
    return {QStringLiteral("omp still does not have the login %1 needs: %2.").arg(account.name, wanted),
            QStringLiteral("Restart in the header logs in again; if the browser signed in another %1, switch there first.").arg(what)};
}

Harness preferred(const Config &config, const Account &account, const OmpLogins *ompLogins)
{
    for (const Harness harness : order(config, account)) {
        if (check(account, harness, ompLogins).state != HarnessCheck::State::Refused) {
            return harness;
        }
    }
    const QList<Harness> list = offered(account);
    return list.isEmpty() ? Harness::Claude : list.first();
}
}
