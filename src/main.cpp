#include "config.h"
#include "mainwindow.h"
#include "omplogins.h"
#include "pane.h"

#include <KAboutData>
#include <KDBusService>

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QIcon>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTextStream>
#include <QTimer>

#include <algorithm>

namespace
{
// A Konvoy started from inside a Claude Code session (or any shell that ran one)
// inherits CLAUDECODE, CLAUDE_CONFIG_DIR and friends. The panes must start clean.
// An omp profile inherited from an omp session (OMP_PROFILE, PI_PROFILE) makes omp
// ignore PI_CODING_AGENT_DIR, so the login check and the panes would use the profile's
// store instead of the account's OmpDir.
void clearClaudeEnvironment()
{
    const QStringList env = QProcessEnvironment::systemEnvironment().keys();
    for (const QString &name : env) {
        if (name.startsWith(QLatin1String("CLAUDE"))) {
            qunsetenv(name.toLocal8Bit().constData());
        }
    }
    qunsetenv("OMP_PROFILE");
    qunsetenv("PI_PROFILE");
}

// konvoy --omp-logins: one ready OmpLogin line for each Claude login omp keeps, per omp
// agent dir the accounts use, with the organization and the accounts bound to it.
int printOmpLogins(const Config &config)
{
    QTextStream out(stdout);
    QTextStream err(stderr);
    if (!Omp::installed()) {
        err << "konvoy: omp not found, neither in Konvoy's PATH nor in your shell's.\n";
        return 1;
    }
    // They say where omp keeps its logins; and the shell must not outlive Konvoy.
    Omp::waitForVariables();
    QStringList dirs;
    for (const Account &account : config.accounts()) {
        if (!dirs.contains(account.ompDir)) {
            dirs.append(account.ompDir);
        }
    }
    bool failed = false;
    for (const QString &dir : std::as_const(dirs)) {
        if (dir != dirs.first()) {
            out << "\n";
        }
        out << "# omp's Claude logins in " << Config::collapseHome(dir) << "\n";
        const OmpLogins *logins = OmpLoginCheck::instance()->wait(dir);
        if (!logins || !logins->ok) {
            out << "#   not read: " << (logins ? logins->error : QStringLiteral("no answer")) << "\n";
            failed = true;
            continue;
        }
        if (logins->logins.isEmpty()) {
            out << "#   none yet; an omp pane logs in to its account's login (the new pane dialog, or Restart)\n";
        }
        for (const Login &login : logins->logins) {
            QStringList users;
            QStringList ambiguous;
            for (const Account &account : config.accounts()) {
                const std::optional<Login> named = Logins::named(account);
                if (account.ompDir != dir || !named) {
                    continue;
                }
                // The same rule as Harnesses::check, which refuses a login matching more
                // than one (an email alone with several organizations).
                const QList<Login> found = Logins::matching(*named, logins->logins);
                const bool uses = std::any_of(found.cbegin(), found.cend(), [&login](const Login &other) {
                    return other.key() == login.key();
                });
                if (!uses) {
                    continue;
                }
                const QString who = QStringLiteral("%1 (%2)").arg(account.key, account.name);
                (found.size() > 1 ? ambiguous : users).append(who);
            }
            QStringList notes;
            if (!users.isEmpty()) {
                notes.append(QStringLiteral("used by ") + users.join(QStringLiteral(", ")));
            }
            for (const QString &who : std::as_const(ambiguous)) {
                notes.append(QStringLiteral("OmpLogin of %1 matches several: add |org:<id>").arg(who));
            }
            out << "\n# " << (login.orgName.isEmpty() ? QStringLiteral("organization without a name") : login.orgName) << ", "
                << (notes.isEmpty() ? QStringLiteral("no account uses it") : notes.join(QStringLiteral("; "))) << "\n";
            out << "OmpLogin=" << login.ompLoginText() << "\n";
        }
    }
    return failed ? 1 : 0;
}
}

int main(int argc, char **argv)
{
    clearClaudeEnvironment();

    QApplication app(argc, argv);
    QCoreApplication::setOrganizationDomain(QStringLiteral("tobias2909.github.io"));

    KAboutData about(QStringLiteral("konvoy"),
                     QStringLiteral("Konvoy"),
                     QStringLiteral(PROJECT_VERSION_STRING),
                     QStringLiteral("Several Claude Code sessions side by side in one window"),
                     KAboutLicense::MIT);
    about.setDesktopFileName(QStringLiteral("io.github.tobias2909.konvoy"));
    KAboutData::setApplicationData(about);
    // An icon theme may bring its own version; the built-in one is the fallback.
    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("io.github.tobias2909.konvoy"),
                                                 QIcon(QStringLiteral(":/icons/io.github.tobias2909.konvoy.svg"))));

    QCommandLineParser parser;
    about.setupCommandLine(&parser);
    const QCommandLineOption configOption(QStringLiteral("config"), QStringLiteral("Use this config file instead of konvoyrc."), QStringLiteral("file"));
    const QCommandLineOption openOption(QStringLiteral("open"),
                                        QStringLiteral("Open a pane right away, e.g. --open B:~/project. Can be repeated."),
                                        QStringLiteral("account:folder"));
    const QCommandLineOption screenshotOption(QStringLiteral("screenshot"),
                                              QStringLiteral("Save a picture of the window after a few seconds and quit (for testing)."),
                                              QStringLiteral("file"));
    const QCommandLineOption delayOption(QStringLiteral("screenshot-delay"), QStringLiteral("Milliseconds before the test picture."), QStringLiteral("ms"), QStringLiteral("4000"));
    const QCommandLineOption installHooksOption(QStringLiteral("install-hooks"),
                                                QStringLiteral("Add Konvoy's hooks to every account's Claude Code settings. Other hooks stay."));
    const QCommandLineOption removeHooksOption(QStringLiteral("remove-hooks"), QStringLiteral("Remove Konvoy's hooks again."));
    const QCommandLineOption hooksStatusOption(QStringLiteral("hooks-status"), QStringLiteral("Show whether Konvoy's hooks are installed."));
    const QCommandLineOption yesOption(QStringLiteral("yes"), QStringLiteral("With --install-hooks or --remove-hooks: do not ask."));
    const QCommandLineOption ompLoginsOption(QStringLiteral("omp-logins"),
                                             QStringLiteral("Print a ready OmpLogin line for each Claude login omp keeps, and the accounts using it."));
    parser.addOption(configOption);
    parser.addOption(delayOption);
    parser.addOption(installHooksOption);
    parser.addOption(removeHooksOption);
    parser.addOption(hooksStatusOption);
    parser.addOption(yesOption);
    parser.addOption(ompLoginsOption);
    parser.addOption(openOption);
    parser.addOption(screenshotOption);
    parser.process(app);
    about.processCommandLine(&parser);

    if (parser.isSet(ompLoginsOption)) {
        const Config config(parser.value(configOption));
        Omp::prefetch(config.shell());
        return printOmpLogins(config);
    }

    if (parser.isSet(installHooksOption) || parser.isSet(removeHooksOption) || parser.isSet(hooksStatusOption)) {
        const Config config(parser.value(configOption));
        const QString libexec = QStringLiteral(KONVOY_LIBEXECDIR);
        QStringList args{parser.isSet(installHooksOption)  ? QStringLiteral("install")
                             : parser.isSet(removeHooksOption) ? QStringLiteral("remove")
                                                               : QStringLiteral("status"),
                         QStringLiteral("--hook"),
                         libexec + QStringLiteral("/konvoy-hook")};
        if (parser.isSet(yesOption)) {
            args.append(QStringLiteral("--yes"));
        }
        // The hooks are Claude Code's; an omp-only account has no Claude Code to hook.
        QTextStream out(stdout);
        int claudeAccounts = 0;
        for (const Account &account : config.accounts()) {
            if (account.ompOnly()) {
                out << QStringLiteral("%1 (%2) runs omp only and needs no hooks; skipped.\n").arg(account.key, account.name);
                continue;
            }
            args.append(account.configDir + QStringLiteral("/settings.json"));
            ++claudeAccounts;
        }
        out.flush();
        if (claudeAccounts == 0) {
            out << "No account runs Claude Code: nothing to do.\n";
            return 0;
        }
        QProcess helper;
        helper.setProcessChannelMode(QProcess::ForwardedChannels);
        helper.setInputChannelMode(QProcess::ForwardedInputChannel);
        helper.start(libexec + QStringLiteral("/konvoy-hooks"), args);
        if (!helper.waitForStarted()) {
            qWarning("konvoy: cannot run %s/konvoy-hooks; is Konvoy installed?", qPrintable(libexec));
            return 1;
        }
        helper.waitForFinished(-1);
        return helper.exitCode();
    }

    const bool screenshot = parser.isSet(screenshotOption);
    // One window for everything: a second start raises the first one. Test runs
    // with --screenshot stay separate so they never touch a running Konvoy.
    std::unique_ptr<KDBusService> service;
    if (!screenshot) {
        service = std::make_unique<KDBusService>(KDBusService::Unique);
    }

    Config config(parser.value(configOption));
    // Where omp is: asked of the user's shell while the window builds.
    Omp::prefetch(config.shell());
    MainWindow window(&config);
    if (service) {
        QObject::connect(service.get(), &KDBusService::activateRequested, &window, [&window] {
            window.show();
            window.raise();
            window.activateWindow();
        });
    }

    // Without --open the panes of the last run come back.
    if (parser.values(openOption).isEmpty()) {
        window.restoreSession();
    }
    for (const QString &spec : parser.values(openOption)) {
        const qsizetype colon = spec.indexOf(QLatin1Char(':'));
        if (colon <= 0) {
            qWarning("konvoy: --open expects account:folder, got %s", qPrintable(spec));
            continue;
        }
        window.openPane(spec.left(colon), spec.mid(colon + 1));
    }

    window.show();

    if (screenshot) {
        const QString file = parser.value(screenshotOption);
        QTimer::singleShot(parser.value(delayOption).toInt(), &window, [&window, file] {
            window.grab().save(file);
            QCoreApplication::exit(0);
        });
    }
    return app.exec();
}
