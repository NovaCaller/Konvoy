#pragma once

#include "config.h"

#include <QHash>
#include <QSet>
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
// The logins in omp's list that a named login matches. A login with an organization
// takes the ones of exactly that organization where omp keeps any, over one omp keeps
// with its email alone. Konvoy's omp extension takes the same rule.
QList<Login> matching(const Login &wanted, const QList<Login> &logins);
}

namespace Omp
{
// The PATH of the user's interactive shell, which the panes run in. Konvoy's own PATH
// often lacks the folder omp is installed in, ~/.bun/bin set in ~/.zshrc for one.
// prefetch() asks the shell in the background, unless it has or is being asked, and
// Notifier's shellAnswered() follows. Until this first answer, executable(),
// installed() and environment() wait for it, up to five seconds, which only --open and
// --omp-logins may do; the panes and the dialog ask known() and wait for the signal
// instead. Later lookups never wait. omp in Konvoy's own PATH is found there at once,
// and the shell is asked for its variable()s only: only omp's login check waits for
// them.
void prefetch(const QString &shell);
// Whether the PATH and omp are known, so executable() and installed() answer at once.
// False while the shell is asked for the first time for omp not in Konvoy's own PATH.
bool known();
// omp's absolute path, empty when neither Konvoy's PATH nor the shell's finds it.
QString executable();
bool installed();
// omp may have been installed since it was not found, or removed or moved (an update)
// since it was. Looks again in the PATH found before; with askShell also asks the
// shell for its PATH anew, in the background, as installing bun changes it and a slow
// shell may not have answered the first time. The PATH and omp found before stay
// until the shell answers. True while the shell is asked for its PATH: Notifier's
// shellAnswered() follows.
bool lookAgain(bool askShell = false);
// A variable that tells omp where its store is (XDG_DATA_HOME, PI_CONFIG_DIR) or its
// temp folder (TMPDIR, TMP, TEMP) as the shell sets it, the panes' omp reading it
// there; Konvoy's own value while the shell has not told it (not answered yet). Never
// waits. Empty when unset.
QString variable(const QString &name);
// Whether the shell has told its variable()s, or failed to. False while it is asked
// for the first time.
bool variablesKnown();
// Waits for the shell's first answer, PATH and variables, up to five seconds (for
// --open and --omp-logins).
void waitForVariables();
// Konvoy's environment with the PATH omp is found in (the shell's, or Konvoy's own
// when omp is there) and the shell's variable()s, for running omp: omp is a bun script
// and needs to find bun too, and reads its logins where the panes' omp does.
QProcessEnvironment environment();
// What omp is run with to log in to the provider whose logins Konvoy binds (Claude's):
// login anthropic. omp's terminal counterpart of /login, which opens the browser.
QStringList loginArguments();
// Konvoy's extension for omp, which every omp pane runs with: it alone keeps the
// session on the account's login.
QString extension();

class Notifier : public QObject
{
    Q_OBJECT
public:
    static Notifier *instance();

Q_SIGNALS:
    // The shell has told its PATH and variables, or has failed to: executable() is up
    // to date.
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
// own store, which it reads anew; with an auth broker set up, it first fetches the
// broker's list of logins. It usually takes about half a second. One check per agent
// dir runs at a time, and every caller of that dir shares it.
class OmpLoginCheck : public QObject
{
    Q_OBJECT
public:
    static OmpLoginCheck *instance();

    // The last result when it is younger than maxAgeMs. Else starts a check (or joins
    // the one that runs) and returns null; finished(ompDir) follows. omp reads its
    // store where the shell's variables say, so until the shell has told them the
    // check is held, and starts from its answer.
    const OmpLogins *request(const QString &ompDir, qint64 maxAgeMs = 0);
    // The same, but waits for the shell's variables and the check (for --open and
    // --omp-logins).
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
    QSet<QString> m_held; // agent dirs whose check waits for the shell's variables
};

// Whether a pane of the account can run the harness.
struct HarnessCheck {
    enum class State {
        Works,
        Pending, // where omp is, or omp's logins, are not known yet
        Refused,
    };
    State state = State::Works;
    QString reason; // one line for the dialog and the pane's terminal, without emails
    QString detail; // more for a tooltip; may name the logins
    // Refused only because omp lacks the account's login: logging in to it in omp
    // mends that. Every other refusal stays until its cause is fixed by hand.
    bool loginHelps = false;
    // With loginHelps: the login omp lacks, and the ones it keeps instead.
    Login wanted;
    QList<Login> logins;

    bool works() const { return state == State::Works; }
    // Works, or would after that login: a pane opens, and its shell logs in first.
    bool opens() const { return works() || loginHelps; }
};

namespace Harnesses
{
// Claude Code unless the account runs omp only. omp when it is installed, and on an
// omp-only account always, where the dialog shows why it cannot start. While Konvoy
// does not know yet whether omp is installed (Omp::known), omp counts as offered.
bool offered(const Account &account, Harness harness);
QList<Harness> offered(const Account &account);
// The account's Harness, [General] Harness, then the other one.
QList<Harness> order(const Config &config, const Account &account);
// Claude Code works whenever it is offered: it logs in by itself. omp works when the
// account's login can be named and omp keeps it; omp lacking it is the one refusal a
// login mends (HarnessCheck::loginHelps). ompLogins: the check's result for
// the account's OmpDir, null while there is none (omp then is pending). omp is
// pending too while Konvoy does not know where it is: offered() and check() never
// wait for the shell; a caller that must know waits for Notifier's shellAnswered(), as
// a pane does, or in OmpLoginCheck::wait().
HarnessCheck check(const Account &account, Harness harness, const OmpLogins *ompLogins);
// What came of a login in omp that left loginHelps set, in two lines for the pane's
// terminal: another login came in, the login did not finish, or omp's list does not
// tell which. before: the logins omp kept until then. Names emails.
QStringList loginOutcome(const Account &account, const QList<Login> &before, const HarnessCheck &check);
// The first harness in order() that works, a pending one counting as working; the
// first offered one when none does.
Harness preferred(const Config &config, const Account &account, const OmpLogins *ompLogins);
}
