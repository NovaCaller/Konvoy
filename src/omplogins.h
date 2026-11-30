#pragma once

#include "config.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QProcessEnvironment>
#include <QString>

#include <optional>

class QProcess;

// A Claude login: an email in an organization. omp names it by its identity key,
// "email:<email>|org:<organization id>".
struct Login {
    QString email;   // lower case
    QString org;     // the organization's id, lower case; may be missing in an OmpLogin
    QString orgName; // as omp lists it; only in omp's list

    bool isValid() const { return !email.isEmpty(); }
    // omp's identity key.
    QString key() const;
    // The same, as an OmpLogin line takes it: "<email>|org:<id>".
    QString ompLoginText() const;
    // Same email, and the same organization where both name one.
    bool matches(const Login &other) const;
};

namespace Logins
{
// The account's Claude Code login, from ConfigDir/.claude.json (~/.claude.json for
// ~/.claude). None when the account has no config dir or has never logged in.
std::optional<Login> claude(const Account &account);
// An OmpLogin value: an email, or "<email>|org:<id>", with or without omp's "email:" in
// front. Organization names are not taken. None when it is empty or holds no email.
std::optional<Login> parse(const QString &ompLogin);
// The login an omp pane of the account is bound to: the Claude login decides, OmpLogin
// counts only without one. Konvoy's omp extension takes the same order.
std::optional<Login> named(const Account &account);
// A set OmpLogin that differs from the Claude login, which wins. The usage block shows
// it; every other login problem shows in the new pane dialog only.
bool ompLoginIgnored(const Account &account);
}

namespace Omp
{
// The PATH of the user's interactive shell, which the panes run in. Konvoy's own PATH
// often lacks the folder omp is installed in, ~/.bun/bin set in ~/.zshrc for one.
// prefetch() asks the shell in the background. Until its first answer, a call that
// needs it waits for it, up to five seconds; later lookups never wait.
void prefetch(const QString &shell);
// omp's absolute path, empty when neither Konvoy's PATH nor the shell's finds it.
QString executable();
bool installed();
// omp may have been installed since it was not found. Looks again in the PATH found
// before; with askShell also asks the shell for its PATH anew, in the background, as
// installing bun changes it and a slow shell may not have answered the first time.
// The PATH and omp found before stay until the shell answers. True while the shell is
// asked: Notifier's shellAnswered() follows.
bool lookAgain(bool askShell = false);
// Konvoy's environment with the shell's PATH, for running omp: omp is a bun script and
// needs to find bun too.
QProcessEnvironment environment();

class Notifier : public QObject
{
    Q_OBJECT
public:
    static Notifier *instance();

Q_SIGNALS:
    // The shell has told its PATH, or has failed to: executable() is up to date.
    void shellAnswered();

private:
    explicit Notifier(QObject *parent = nullptr);
};
}

// The Claude logins omp keeps in one agent dir, as `omp usage accounts --json` lists them.
struct OmpLogins {
    bool ok = false;
    QString error; // why the list could not be read
    QList<Login> logins;
    qint64 at = 0; // when it was read, ms since the epoch
};

// Runs `omp usage accounts --json` for an omp agent dir (OmpDir). omp answers from its
// own store and sends no request; it takes about half a second. One check per agent
// dir runs at a time, and every caller of that dir shares it.
class OmpLoginCheck : public QObject
{
    Q_OBJECT
public:
    static OmpLoginCheck *instance();

    // The last result when it is younger than maxAgeMs. Else starts a check (or joins
    // the one that runs) and returns null; finished(ompDir) follows.
    const OmpLogins *request(const QString &ompDir, qint64 maxAgeMs = 0);
    // The same, but waits for the check (for --open and --omp-logins).
    const OmpLogins *wait(const QString &ompDir, qint64 maxAgeMs = 0);
    // The last result, null before the first one.
    const OmpLogins *result(const QString &ompDir) const;

Q_SIGNALS:
    void finished(const QString &ompDir);

private:
    explicit OmpLoginCheck(QObject *parent = nullptr);
    void start(const QString &ompDir);
    void take(const QString &ompDir, QProcess *process);

    QHash<QString, OmpLogins> m_results;
    QHash<QString, QProcess *> m_running;
};

// Whether a pane of the account can run the harness.
struct HarnessCheck {
    enum class State {
        Works,
        Pending, // omp's logins are not read yet
        Refused,
    };
    State state = State::Works;
    QString reason; // one line for the dialog and the pane's terminal, without emails
    QString detail; // more for a tooltip; may name the logins

    bool works() const { return state == State::Works; }
};

namespace Harnesses
{
// Claude Code unless the account runs omp only. omp when it is installed, and on an
// omp-only account always, where the dialog shows why it cannot start.
bool offered(const Account &account, Harness harness);
QList<Harness> offered(const Account &account);
// The account's Harness, [General] Harness, then the other one.
QList<Harness> order(const Config &config, const Account &account);
// Claude Code works whenever it is offered: it logs in by itself. omp works when the
// account's login can be named and omp keeps it. ompLogins: the check's result for
// the account's OmpDir, null while there is none (omp then is pending).
HarnessCheck check(const Account &account, Harness harness, const OmpLogins *ompLogins);
// The first harness in order() that works, a pending one counting as working; the
// first offered one when none does.
Harness preferred(const Config &config, const Account &account, const OmpLogins *ompLogins);
}
