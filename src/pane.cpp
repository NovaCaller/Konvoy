#include "pane.h"
#include "chats.h"
#include "shortcuts.h"
#include "usage.h"

#include <KActionCollection>
#include <KPluginFactory>
#include <KPluginMetaData>
#include <KParts/ReadOnlyPart>
#include <kde_terminal_interface.h>

#include <QAction>
#include <QApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDateTime>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QRegularExpression>
#include <QFileSystemWatcher>
#include <QHelpEvent>
#include <QStandardPaths>
#include <QTimer>
#include <QToolTip>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>

namespace
{
constexpr int headerHeight = 28;
// How long the check after omp's login waits for the pane's shell: the fresh shell's
// start files may still run their programs.
constexpr qint64 shellFreeWaitMs = 10000;
// How long omp's title may show before Konvoy's extension sends its SessionStart. omp
// sets the title once it has loaded its extensions, and starts the session right after.
constexpr int extensionWaitMs = 15000;

// Claude Code puts a status glyph in front of its terminal title ("◐ Fix the banner").
QString stripStatusGlyph(const QString &caption)
{
    static const QRegularExpression glyph(QStringLiteral("^[^\\p{L}\\p{N}~/]\\s+"));
    return caption.trimmed().remove(glyph);
}

// omp's tui.titlePrefix (omp 19.4.3 on), optional, trimmed and joined with one space:
// "🔵 π > label". The first π is the brand, so the prefix holds none. A title that
// starts with one of Claude Code's status symbols is Claude's ("✳ π ≈ 3"), never a
// prefixed one of omp's.
QString ompTitlePrefix()
{
    return QStringLiteral("^(?:(?![\\x{25D0}\\x{25D1}\\x{2733}]\\s)[^\\x{03C0}]*[^\\s\\x{03C0}] )?");
}

// omp writes "π <separator> <label>": a spinner frame (or ":" when it does not animate)
// while it works, ">" on the user's turn and "!" while it waits for the user. The label
// is the session's title or the folder, and may be missing. Its prefix may come first.
const QRegularExpression &ompTitlePattern()
{
    static const QRegularExpression title(ompTitlePrefix() + QStringLiteral("\\x{03C0} (\\S)(?: +(.*))?$"));
    return title;
}

// With its tui.titleState setting off omp writes "π: <label>", or "π", which says
// nothing about its state; its prefix may come first.
const QRegularExpression &ompPlainTitlePattern()
{
    static const QRegularExpression title(ompTitlePrefix() + QStringLiteral("\\x{03C0}(?:: +(.*))?$"));
    return title;
}

// Quoted for the shell, which runs the pane's command line. A ' becomes '"'"', not
// '\'': fish reads a backslash within quotes too, so only the former can be quoted
// twice (see restartWith).
QString shellQuote(const QString &text)
{
    return QLatin1Char('\'') + QString(text).replace(QLatin1Char('\''), QStringLiteral("'\"'\"'")) + QLatin1Char('\'');
}

// Written at every start, so it always matches this Konvoy.
QString paneHelperPath()
{
    static QString path;
    if (!path.isEmpty()) {
        return path;
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/konvoy");
    QDir().mkpath(dir);
    path = dir + QStringLiteral("/run-pane");
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(R"(#!/bin/sh
# Started by Konvoy in every pane. The settings come in as environment variables.
cd -- "$KONVOY_DIR" 2>/dev/null || printf 'konvoy: cannot enter %s\n' "$KONVOY_DIR"
command=$KONVOY_COMMAND
unset KONVOY_COMMAND
exec "$KONVOY_SHELL" -i -c "$command"'; exec "$KONVOY_SHELL" -i'
)");
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    return path;
}

QString readEnvironmentVariable(qint64 pid, const QByteArray &name)
{
    QFile f(QStringLiteral("/proc/%1/environ").arg(pid));
    if (!f.open(QIODevice::ReadOnly)) {
        return QString();
    }
    const QByteArray prefix = name + '=';
    for (const QByteArray &entry : f.readAll().split('\0')) {
        if (entry.startsWith(prefix)) {
            return QString::fromLocal8Bit(entry.mid(prefix.size()));
        }
    }
    return QString();
}

// Tasks Claude runs for itself, not for the user, do not keep a pane busy.
QStringList userTasks(const QString &field)
{
    static const QStringList housekeeping{QStringLiteral("dream"), QStringLiteral("auto-mode scan"), QStringLiteral("memory import")};
    QStringList kinds = field.split(QLatin1Char(','), Qt::SkipEmptyParts);
    kinds.removeIf([](const QString &kind) {
        return housekeeping.contains(kind);
    });
    return kinds;
}

// True while a shell runs directly below the process: Claude's Bash tool and
// command monitors run as "<shell> -c ...".
bool hasShellChild(qint64 pid)
{
    static const QList<QByteArray> shells{"bash", "zsh", "sh", "dash"};
    const QStringList threads = QDir(QStringLiteral("/proc/%1/task").arg(pid)).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &thread : threads) {
        QFile f(QStringLiteral("/proc/%1/task/%2/children").arg(pid).arg(thread));
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        for (const QByteArray &child : f.readAll().split(' ')) {
            QFile comm(QStringLiteral("/proc/%1/comm").arg(QString::fromLatin1(child.trimmed())));
            if (!child.trimmed().isEmpty() && comm.open(QIODevice::ReadOnly) && shells.contains(comm.readAll().trimmed())) {
                return true;
            }
        }
    }
    return false;
}

// Parent pid and process name of every process, read from /proc/<pid>/stat.
QList<qint64> descendants(qint64 root, QHash<qint64, QString> *names)
{
    QMultiHash<qint64, qint64> children;
    const QStringList entries = QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool ok = false;
        const qint64 pid = entry.toLongLong(&ok);
        if (!ok) {
            continue;
        }
        QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QByteArray stat = f.readAll();
        const qsizetype open = stat.indexOf('(');
        const qsizetype close = stat.lastIndexOf(')');
        if (open < 0 || close < open) {
            continue;
        }
        names->insert(pid, QString::fromLocal8Bit(stat.mid(open + 1, close - open - 1)));
        const QList<QByteArray> rest = stat.mid(close + 2).split(' ');
        if (rest.size() > 1) {
            children.insert(rest.at(1).toLongLong(), pid);
        }
    }
    QList<qint64> out;
    QList<qint64> queue{root};
    while (!queue.isEmpty()) {
        const qint64 pid = queue.takeFirst();
        const QList<qint64> kids = children.values(pid);
        out.append(kids);
        queue.append(kids);
    }
    return out;
}
}

// Shown over a pane while another pane's header is dragged onto it.
class DropOverlay : public QWidget
{
public:
    explicit DropOverlay(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), Theme::withAlpha(Theme::accent(), 0.28));
        p.setPen(QPen(Theme::accent(), 3));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5));
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() + 3);
        f.setWeight(QFont::DemiBold);
        p.setFont(f);
        const QString label = QStringLiteral("Swap with this pane");
        const QFontMetrics fm(f);
        const QRectF pill = QRectF(0, 0, fm.horizontalAdvance(label) + 36, fm.height() + 18).translated(QRectF(rect()).center() - QPointF((fm.horizontalAdvance(label) + 36) / 2.0, (fm.height() + 18) / 2.0));
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::accent());
        p.drawRoundedRect(pill, pill.height() / 2, pill.height() / 2);
        p.setPen(Qt::white);
        p.drawText(pill, Qt::AlignCenter, label);
    }
};

const QString Pane::mimeType = QStringLiteral("application/x-konvoy-pane");

bool Pane::isSessionId(const QString &id)
{
    // Ids end up in a shell command line, so only the uuid characters pass.
    static const QRegularExpression uuid(QStringLiteral("^[0-9a-fA-F-]{8,64}$"));
    return uuid.match(id).hasMatch();
}

// ---------------------------------------------------------------- PaneHeader

PaneHeader::PaneHeader(Pane *pane)
    : QWidget(pane)
    , m_pane(pane)
{
    setFixedHeight(headerHeight);
    setCursor(Qt::PointingHandCursor);
    setMouseTracking(true);
}

QRectF PaneHeader::minimizeRect() const
{
    return QRectF(width() - 28, 3, 22, headerHeight - 8);
}

QSize PaneHeader::sizeHint() const
{
    return QSize(200, headerHeight);
}

void PaneHeader::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::TextAntialiasing);
    const QPalette pal = palette();
    const QRectF r = rect();
    const PaneState state = m_pane->state();

    p.fillRect(r, pal.color(QPalette::Window).lighter(118));
    if (Theme::needsYou(state)) {
        p.fillRect(r, Theme::withAlpha(Theme::stateColor(state), 0.18));
    }
    p.fillRect(QRectF(0, r.height() - 2, r.width(), 2), m_pane->isCurrent() ? Theme::accent() : pal.color(QPalette::Mid));

    Theme::paintBadge(p, QRectF(8, 5, 18, 18), m_pane->account());

    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    const QString folder = m_pane->place();
    const int folderWidth = QFontMetrics(bold).horizontalAdvance(folder);
    p.setFont(bold);
    p.setPen(pal.color(QPalette::WindowText));
    p.drawText(QRectF(32, 0, folderWidth + 2, r.height() - 2), Qt::AlignVCenter | Qt::AlignLeft, folder);

    QFont small = font();
    small.setPointSizeF(font().pointSizeF() - 1);
    p.setFont(small);

    // The minimize button at the right end, a bar that lights up under the pointer.
    const QRectF minimize = minimizeRect();
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    if (m_minimizeHover) {
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::withAlpha(pal.color(QPalette::WindowText), 0.12));
        p.drawRoundedRect(minimize, 4, 4);
    }
    p.setPen(QPen(pal.color(m_minimizeHover ? QPalette::WindowText : QPalette::PlaceholderText), 1.6, Qt::SolidLine, Qt::RoundCap));
    const QPointF bar(minimize.center().x(), minimize.center().y() + 3);
    p.drawLine(bar - QPointF(5, 0), bar + QPointF(5, 0));
    p.restore();
    const qreal iconX = minimize.left() - 14;

    // An exited pane offers to start Claude again.
    qreal right = iconX - 18;
    m_restartRect = QRectF();
    if (state == PaneState::Exited && m_pane->canRestart()) {
        const QString label = QStringLiteral("Restart");
        const qreal w = QFontMetrics(small).horizontalAdvance(label) + 20;
        m_restartRect = QRectF(right - w, 4, w, r.height() - 10);
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Theme::stateColor(state), 1));
        p.setBrush(Theme::withAlpha(Theme::stateColor(state), 0.15));
        p.drawRoundedRect(m_restartRect, 4, 4);
        p.setPen(pal.color(QPalette::WindowText));
        p.drawText(m_restartRect, Qt::AlignCenter, label);
        p.restore();
        right = m_restartRect.left() - 6;
    }

    p.setPen(pal.color(QPalette::PlaceholderText));
    const qreal titleX = 32 + folderWidth + 8;
    const qreal titleWidth = right - titleX;
    p.drawText(QRectF(titleX, 0, titleWidth, r.height() - 2), Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(small).elidedText(m_pane->shownTitle(), Qt::ElideRight, int(titleWidth)));

    Theme::paintStateIcon(p, QPointF(iconX, (r.height() - 2) / 2), state);
}

void PaneHeader::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::MiddleButton) {
        Q_EMIT middleClicked();
    } else if (event->button() == Qt::LeftButton && minimizeRect().contains(event->position())) {
        m_minimizeHover = false; // the header hides before the pointer leaves it
        Q_EMIT minimizeClicked();
    } else if (m_restartRect.contains(event->position())) {
        Q_EMIT restartClicked();
    } else {
        m_pressed = event->button() == Qt::LeftButton;
        m_pressPos = event->position().toPoint();
        Q_EMIT clicked();
    }
}

void PaneHeader::mouseMoveEvent(QMouseEvent *event)
{
    const bool hover = !m_pressed && minimizeRect().contains(event->position());
    if (hover != m_minimizeHover) {
        m_minimizeHover = hover;
        update();
    }
    if (!m_pressed || (event->position().toPoint() - m_pressPos).manhattanLength() < QApplication::startDragDistance()) {
        return;
    }
    m_pressed = false;
    auto *mime = new QMimeData;
    mime->setData(Pane::mimeType, m_pane->id().toUtf8());
    auto *drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->setPixmap(grab());
    drag->setHotSpot(m_pressPos);
    setCursor(Qt::ClosedHandCursor);
    drag->exec(Qt::MoveAction);
    setCursor(Qt::PointingHandCursor);
}

void PaneHeader::mouseReleaseEvent(QMouseEvent *)
{
    m_pressed = false;
}

void PaneHeader::leaveEvent(QEvent *)
{
    if (m_minimizeHover) {
        m_minimizeHover = false;
        update();
    }
}

bool PaneHeader::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        if (minimizeRect().contains(help->pos())) {
            QToolTip::showText(help->globalPos(), QStringLiteral("Minimize (Ctrl+Shift+M): the card stays, a click on it brings the pane back"), this);
        } else {
            QToolTip::hideText();
        }
        return true;
    }
    return QWidget::event(event);
}

// ---------------------------------------------------------------- Pane

Pane::Pane(const Config *config, const Account &account, Harness harness, const QString &folder, const QString &resumeSession, bool logIn,
           QWidget *parent)
    : QWidget(parent)
    , m_config(config)
    , m_id(QUuid::createUuid().toString(QUuid::WithoutBraces))
    , m_account(account)
    , m_harness(harness)
    , m_folder(folder)
    , m_stateSince(QDateTime::currentMSecsSinceEpoch())
    , m_logIn(logIn)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_header = new PaneHeader(this);
    layout->addWidget(m_header);
    connect(m_header, &PaneHeader::clicked, this, &Pane::focusTerminal);
    connect(m_header, &PaneHeader::middleClicked, this, [this] {
        Q_EMIT closeRequested(this);
    });
    connect(m_header, &PaneHeader::restartClicked, this, &Pane::restartClaude);
    connect(m_header, &PaneHeader::minimizeClicked, this, [this] {
        Q_EMIT minimizeRequested(this);
    });

    if (isOmp()) {
        m_notice = new QLabel(QStringLiteral("Konvoy's omp extension is not running in this omp, so it may use any of omp's logins. "
                                             "End omp and press Restart; if this stays, omp says at its start why the extension failed."),
                              this);
        m_notice->setWordWrap(true);
        m_notice->setMargin(6);
        m_notice->setAutoFillBackground(true);
        QPalette colors = m_notice->palette();
        colors.setColor(QPalette::Window, Theme::stateColor(PaneState::Exited));
        colors.setColor(QPalette::WindowText, Qt::white);
        m_notice->setPalette(colors);
        m_notice->hide();
        layout->addWidget(m_notice);
        m_extensionWait = new QTimer(this);
        m_extensionWait->setSingleShot(true);
        m_extensionWait->setInterval(extensionWaitMs);
        connect(m_extensionWait, &QTimer::timeout, this, &Pane::checkExtension);
    }

    // The terminal comes when the pane starts (see createTerminal). An omp pane waits
    // for omp's logins first, about half a second, and before that for the shell to say
    // where omp is, if it has not yet; it says so meanwhile (see checkHarness).
    m_waiting = new QLabel(QStringLiteral("Checking omp's logins…"), this);
    m_waiting->setAlignment(Qt::AlignCenter);
    m_waiting->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(m_waiting, 1);

    setAcceptDrops(true);
    m_dropOverlay = new DropOverlay(this);
    start(config->shell(), isSessionId(resumeSession) ? resumeSession : QString());

    // /switch replaces the claude process with one for another account. Checking the
    // running claude's CLAUDE_CONFIG_DIR keeps the badge right, hooks or not.
    auto *watch = new QTimer(this);
    watch->setInterval(2000);
    connect(watch, &QTimer::timeout, this, &Pane::watchClaude);
    watch->start();
}

Pane::~Pane()
{
    if (!m_eventFile.isEmpty()) {
        QFile::remove(m_eventFile);
    }
    // The status line of this pane's Claude reports its plan usage here.
    QFile::remove(UsageModel::reportFolder() + QLatin1Char('/') + m_id + QStringLiteral(".json"));
    if (m_part) {
        disconnect(m_part, nullptr, this, nullptr);
        delete m_part;
    }
}

void Pane::releaseReservedShortcuts()
{
    // The part's own actions must not hold Konvoy's keys, or Qt sees two owners and
    // runs neither. Konsole's per-session actions ("close session" on Ctrl+Shift+W)
    // live in child GUI clients and on the terminal widgets, not in the part's own
    // collection, so all three places are searched.
    if (!m_part) {
        return;
    }
    QList<QAction *> actions = m_part->actionCollection()->actions();
    QList<KXMLGUIClient *> clients = m_part->childClients();
    while (!clients.isEmpty()) {
        KXMLGUIClient *client = clients.takeFirst();
        actions += client->actionCollection()->actions();
        clients += client->childClients();
    }
    actions += m_part->widget()->actions();
    for (QWidget *w : m_part->widget()->findChildren<QWidget *>()) {
        actions += w->actions();
    }
    const QList<QKeySequence> reserved = Shortcuts::all();
    for (QAction *action : std::as_const(actions)) {
        QList<QKeySequence> keys = action->shortcuts();
        const qsizetype before = keys.size();
        keys.removeIf([&reserved](const QKeySequence &k) {
            return reserved.contains(k);
        });
        if (keys.size() != before) {
            if (qEnvironmentVariableIsSet("KONVOY_DEBUG")) {
                fprintf(stderr, "konvoy: took %s from part action %s\n", qPrintable(action->shortcut().toString()), qPrintable(action->objectName()));
            }
            action->setShortcuts(keys);
        }
    }
}

QString Pane::launchCommand(const QString &resumeSession, bool *resumes) const
{
    QString command = m_account.commandFor(m_harness);
    if (isProgram()) {
        return command;
    }
    if (isOmp()) {
        // An omp profile or another agent dir set in the shell's start files would move
        // omp to another store than OmpDir, whose logins were checked. omp takes an
        // empty profile as none, and sh, bash, zsh and fish all know export, also before
        // a function or an alias.
        command.prepend(QStringLiteral("export OMP_PROFILE= PI_PROFILE= PI_CODING_AGENT_DIR=%1; ").arg(shellQuote(m_account.ompDir)));
        // omp runs no Claude Code hooks; Konvoy's extension writes the same events.
        command += QStringLiteral(" --extension ") + shellQuote(Omp::extension());
        // omp moves a session started in the home folder to a temp folder unless told.
        if (QDir(m_folder) == QDir::home()) {
            command += QStringLiteral(" --allow-home");
        }
    }
    // Both take the session id: Claude Code the whole id, omp also a prefix. omp fails
    // on a session it never wrote (closed before its first answer) or has removed
    // since, so an omp pane only continues one that is there and else starts fresh.
    const bool resume = !resumeSession.isEmpty() && (!isOmp() || Chats::ompSessionExists(m_account.ompDir, m_folder, resumeSession));
    if (resume) {
        command += QStringLiteral(" --resume ") + resumeSession;
    }
    if (resumes) {
        *resumes = resume;
    }
    return command;
}

void Pane::checkHarness(qint64 maxAgeMs, const std::function<void(const HarnessCheck &)> &next)
{
    // Where omp is may only come with the shell's first answer, which takes as long as
    // its start files do, so the pane waits for it and not the window. It comes also
    // when the shell fails, or is given up after its time; omp may be found by then or
    // not, but its place is known, so no check below waits for the shell or finds omp
    // pending for want of its place (Harnesses::check), only for want of its logins.
    if (isOmp()) {
        Omp::prefetch(m_config->shell()); // does nothing once the shell is asked
    }
    if (isOmp() && !Omp::known()) {
        m_waiting->setText(QStringLiteral("Looking for omp…"));
        const auto recheck = [this, maxAgeMs, next] {
            m_waiting->setText(QStringLiteral("Checking omp's logins…"));
            checkHarness(maxAgeMs, next);
        };
        connect(Omp::Notifier::instance(), &Omp::Notifier::shellAnswered, this, recheck, Qt::SingleShotConnection);
        return;
    }
    // Only omp needs its logins read; everything else is known at once.
    OmpLoginCheck *check = OmpLoginCheck::instance();
    if (!isOmp() || !Harnesses::offered(m_account, Harness::Omp) || !Omp::installed()) {
        next(Harnesses::check(m_account, m_harness, nullptr));
        return;
    }
    if (const OmpLogins *logins = check->request(m_account.ompDir, maxAgeMs)) {
        next(Harnesses::check(m_account, m_harness, logins));
        return;
    }
    const QString dir = m_account.ompDir;
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(check, &OmpLoginCheck::finished, this, [this, dir, connection, next](const QString &done) {
        if (done != dir) {
            return;
        }
        disconnect(*connection);
        next(Harnesses::check(m_account, m_harness, OmpLoginCheck::instance()->result(dir)));
    });
}

void Pane::start(const QString &shell, const QString &resumeSession)
{
    // Kept while the pane waits for omp's place and logins, so a save meanwhile keeps
    // the chat.
    m_sessionId = resumeSession;
    // Panes restored together share one read, and a pane from the dialog takes the
    // dialog's.
    checkHarness(10000, [this, shell, resumeSession](const HarnessCheck &check) {
        launch(shell, resumeSession, check);
    });
}

bool Pane::createTerminal()
{
    // Konsole's part runs its profile's default shell, not the program it is given,
    // when startProgram comes after the part has been shown. So the part is made here,
    // right before startProgram, never earlier.
    auto *layout = static_cast<QVBoxLayout *>(this->layout());
    delete m_waiting;
    m_waiting = nullptr;
    const auto factory = KPluginFactory::loadFactory(KPluginMetaData(QStringLiteral("kf6/parts/konsolepart")));
    if (factory) {
        m_part = factory.plugin->create<KParts::ReadOnlyPart>(this, this);
    }
    m_terminal = m_part ? qobject_cast<TerminalInterface *>(m_part) : nullptr;
    if (!m_terminal) {
        auto *error = new QLabel(QStringLiteral("Konsole's terminal component could not be loaded.\n%1").arg(factory.errorString), this);
        error->setAlignment(Qt::AlignCenter);
        layout->addWidget(error, 1);
        setState(PaneState::Exited);
        return false;
    }

    layout->addWidget(m_part->widget(), 1);
    setFocusProxy(m_part->widget());
    m_dropOverlay->raise();

    releaseReservedShortcuts();

    connect(m_part, &KParts::Part::setWindowCaption, this, &Pane::setCaption);
    connect(m_part, SIGNAL(overrideShortcut(QKeyEvent *, bool &)), this, SLOT(onOverrideShortcut(QKeyEvent *, bool &)));
    connect(m_part, &QObject::destroyed, this, [this] {
        m_terminal = nullptr;
        Q_EMIT terminalClosed(this);
    });
    // Once more after the first event loop turn, for actions Konsole adds late.
    // Key presses in the terminal tell when the user answers a dialog.
    QTimer::singleShot(0, this, [this] {
        releaseReservedShortcuts();
        if (m_part && m_part->widget()) {
            for (QWidget *w : m_part->widget()->findChildren<QWidget *>()) {
                w->installEventFilter(this);
            }
        }
    });
    return true;
}

void Pane::launch(const QString &shell, const QString &resumeSession, const HarnessCheck &check)
{
    if (m_launched) {
        return;
    }
    // Until now the pane held the keys itself, if it was given them (see focusTerminal).
    const bool focused = window()->focusWidget() == this;
    if (!createTerminal()) {
        return;
    }
    // Before the command, which may name it: omp's login tells its end there.
    openEventFile();
    // A harness that cannot start (no login omp keeps, omp gone, an account that runs
    // omp only now) does not start: its shell prints why, and the pane shows exited.
    // The chat stays for a restart. A pane from the dialog whose omp lacks only the
    // account's login logs in to it instead, and starts omp once omp has it. Restored
    // panes and --open do not: several at once would each open the browser.
    const bool refused = !isProgram() && check.state != HarnessCheck::State::Works;
    m_loggingIn = refused && m_logIn && check.loginHelps;
    m_loginsBefore = check.logins;
    m_logIn = false;
    bool resumes = false;
    const QString command = m_loggingIn ? loginCommand(check) : refused ? refusalCommand(check) : launchCommand(resumeSession, &resumes);
    if (!refused && !resumes && !m_sessionId.isEmpty()) {
        // The chat to continue is gone: the saved layout forgets it too.
        m_sessionId.clear();
        Q_EMIT sessionChanged();
    }
    // Konsole expands $VARIABLES in a program's arguments with Konvoy's own
    // environment, so the pane's settings travel as environment variables to a
    // helper that takes no arguments. The helper starts the account command in an
    // interactive shell, so shell functions work, and leaves an interactive shell
    // in the pane when Claude ends.
    // KONVOY_HARNESS tells Konvoy's Claude Code hook which harness the pane runs, so it
    // leaves out a claude in an omp pane. Every pane sets it, so a Konvoy started from
    // an omp pane does not pass "omp" on to its own panes.
    QList<QPair<QByteArray, QString>> vars{
        {QByteArrayLiteral("KONVOY_PANE"), m_id},
        {QByteArrayLiteral("KONVOY_DIR"), m_folder},
        {QByteArrayLiteral("KONVOY_SHELL"), shell},
        {QByteArrayLiteral("KONVOY_COMMAND"), command},
        {QByteArrayLiteral("KONVOY_HARNESS"), isProgram() ? QStringLiteral("program") : Harnesses::key(m_harness)},
    };
    // Konvoy's omp extension binds the session to the account's login (the Claude login
    // in its config dir, else OmpLogin), reports that login's usage under the account's
    // key, and hands long chats off before the login runs out. omp itself runs in
    // OmpDir, where Konvoy looked for its logins and chats. Also set for a refused omp
    // pane: its shell keeps them for a restart.
    if (isOmp()) {
        vars.append({QByteArrayLiteral("PI_CODING_AGENT_DIR"), m_account.ompDir});
        vars.append({QByteArrayLiteral("KONVOY_ACCOUNT_DIR"), m_account.configDir});
        vars.append({QByteArrayLiteral("KONVOY_ACCOUNT_NAME"), m_account.name});
        vars.append({QByteArrayLiteral("KONVOY_ACCOUNT_KEY"), m_account.key});
        vars.append({QByteArrayLiteral("KONVOY_OMP_LOGIN"), m_account.ompLogin});
        vars.append({QByteArrayLiteral("KONVOY_OMP_HANDOFF_AT_5H"), QString::number(m_config->ompHandoffAt5h())});
        vars.append({QByteArrayLiteral("KONVOY_OMP_HANDOFF_AT_7D"), QString::number(m_config->ompHandoffAt7d())});
        vars.append({QByteArrayLiteral("KONVOY_OMP_HANDOFF_MIN_TOKENS"), QString::number(m_config->ompHandoffMinTokens())});
    }
    // Konvoy's own values (one it was started with, PI_CODING_AGENT_DIR for one) come
    // back right after, for the next pane and for what Konvoy runs itself.
    QList<std::optional<QByteArray>> previous;
    for (const auto &[name, value] : vars) {
        previous.append(qEnvironmentVariableIsSet(name.constData()) ? std::optional<QByteArray>(qgetenv(name.constData())) : std::nullopt);
        qputenv(name.constData(), value.toLocal8Bit());
    }
    const QString helper = paneHelperPath();
    m_terminal->startProgram(helper, {helper});
    for (qsizetype i = 0; i < vars.size(); ++i) {
        const QByteArray &name = vars.at(i).first;
        if (const std::optional<QByteArray> &value = previous.at(i)) {
            qputenv(name.constData(), *value);
        } else {
            qunsetenv(name.constData());
        }
    }
    m_launched = true;
    m_refused = refused;
    awaitExtension();
    adoptSession();
    if (refused) {
        m_exited = true;
        recompute();
    }
    if (focused) {
        focusTerminal();
    }
}

QString Pane::refusalCommand(const HarnessCheck &check) const
{
    const QStringList lines{QStringLiteral("konvoy: %1 cannot run %2 in this pane.").arg(m_account.name, Harnesses::name(m_harness)),
                            QStringLiteral("konvoy: ") + check.reason,
                            check.loginHelps ? QStringLiteral("konvoy: Restart in the header logs in to it here.")
                                             : QStringLiteral("konvoy: Restart in the header tries again.")};
    // A space first keeps a restart's line out of the shell's history.
    QString command = QStringLiteral(" printf '%s\\n'");
    for (const QString &line : lines) {
        command += QLatin1Char(' ') + shellQuote(line);
    }
    return command;
}

QString Pane::loginCommand(const HarnessCheck &check) const
{
    const QStringList lines{QStringLiteral("konvoy: ") + check.reason,
                            QStringLiteral("konvoy: Logging in to it in omp. Sign in with that login in the browser; omp starts here once it has it.")};
    QString command = QStringLiteral(" printf '%s\\n'");
    for (const QString &line : lines) {
        command += QLatin1Char(' ') + shellQuote(line);
    }
    // The login runs in sh, in place of the pane's shell. A Ctrl-C that cancels it stops
    // the rest of the user's shell's command line, or the whole shell when it runs the
    // pane's first command; sh waits it out (the trap), so the pane hears of the end,
    // logged in, failed or cancelled, through its event file and goes on in a fresh
    // shell. Its words come as arguments, and the script holds no double backslash,
    // which fish reads otherwise than a POSIX shell in quotes.
    // The omp, PATH and agent dir the login check runs with, not OmpCommand, and no omp
    // profile, which Konvoy unsets for itself: the login must land where the check
    // looks for it, also from a shell older than omp's install. The check decides
    // afterwards, so a login of another email or organization starts nothing.
    command += QStringLiteral("; exec /bin/sh -c ")
        + shellQuote(QStringLiteral("trap : INT; search=$1 agent=$2 events=$3; shift 3; "
                                    "env -u OMP_PROFILE -u PI_PROFILE PATH=\"$search\" PI_CODING_AGENT_DIR=\"$agent\" \"$0\" \"$@\"; "
                                    "printf \"%s\\t%s\\n\" 0 LoginEnded >> \"$events\"; exec \"$KONVOY_SHELL\" -i"));
    for (const QString &word : QStringList{Omp::executable(), Omp::environment().value(QStringLiteral("PATH")), m_account.ompDir, m_eventFile}
                                   + Omp::loginArguments()) {
        command += QLatin1Char(' ') + shellQuote(word);
    }
    return command;
}

QString Pane::loginOutcomeCommand(const HarnessCheck &check) const
{
    // The lines name emails, so they go through a file, not the command line: a shell
    // may put that in the window title, which KONVOY_DEBUG logs, and in its history.
    const QString path = m_eventFile + QStringLiteral(".login");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return refusalCommand(check);
    }
    for (const QString &line : Harnesses::loginOutcome(m_account, m_loginsBefore, check)) {
        f.write("konvoy: " + line.toUtf8() + '\n');
    }
    return QStringLiteral(" /bin/sh -c ") + shellQuote(QStringLiteral("cat \"$0\"; rm -f \"$0\"")) + QLatin1Char(' ') + shellQuote(path);
}

void Pane::adoptSession()
{
    // Each embedded Konsole session is a D-Bus object of this process. Its path is in
    // the shell's environment. Through it the tab title follows the title the program
    // sets (Claude's chat title) instead of Konsole's "folder : process" format.
    const int pid = m_terminal->terminalProcessId();
    m_sessionPath = readEnvironmentVariable(pid, "KONSOLE_DBUS_SESSION");
    if (m_sessionPath.isEmpty()) {
        qWarning("konvoy: no Konsole session found for pid %d", pid);
        return;
    }
    QDBusInterface session(QDBusConnection::sessionBus().baseService(), m_sessionPath, QStringLiteral("org.kde.konsole.Session"));
    session.call(QStringLiteral("setTabTitleFormat"), 0, QStringLiteral("%w"));
    session.call(QStringLiteral("setTabTitleFormat"), 1, QStringLiteral("%w"));
}

void Pane::setCaption(const QString &caption)
{
    // Only the harness's own titles count. Claude Code puts its status symbol in front:
    // ◐ and ◑ in turn while it works, ✳ otherwise, including after Esc. omp puts π and a
    // separator (see ompTitlePattern). Shell or profile titles ("Profile 1", "zsh") are
    // ignored.
    const QString trimmed = caption.trimmed();
    if (qEnvironmentVariableIsSet("KONVOY_DEBUG")) {
        fprintf(stderr, "konvoy: %lld caption [%s]\n", QDateTime::currentMSecsSinceEpoch() % 100000, qPrintable(trimmed));
    }
    QString symbol;
    QString title;
    if (isOmp()) {
        // Text before π counts only while omp runs below the pane's shell: a shell title
        // (a command line such as "cat π > notes") would match too.
        if (!trimmed.startsWith(QChar(0x03C0)) && m_claudePid <= 0 && !claudeRunning()) {
            return;
        }
        const QRegularExpressionMatch match = ompTitlePattern().match(trimmed);
        if (!match.hasMatch()) {
            // The label only. Without the symbols the state comes from the extension's
            // events alone, as for a Claude pane without titles. Konvoy's extension
            // shows omp's working form while omp compacts, also with titleState off,
            // so a spin it showed ends here, and its symbol told nothing: the symbols
            // are off.
            const QRegularExpressionMatch plain = ompPlainTitlePattern().match(trimmed);
            if (plain.hasMatch()) {
                expectExtension();
                m_titleSeen = false;
                takeTitle(plain.captured(1).trimmed());
                if (m_animating) {
                    stopSpinning();
                }
                recompute();
            }
            return;
        }
        expectExtension();
        symbol = match.captured(1);
        title = match.captured(2).trimmed();
    } else {
        title = stripStatusGlyph(trimmed);
        if (title == trimmed || title.isEmpty()) {
            return;
        }
        symbol = trimmed.left(1);
    }
    const QChar first = symbol.at(0);
    const bool animating = isOmp() ? symbol != QLatin1String(">") && symbol != QLatin1String("!")
                                   : first == QChar(0x25D0) || first == QChar(0x25D1);
    m_titleSeen = true;
    if (isProgram()) {
        // A program has no hooks; its title says it all. Besides Claude's symbols it may
        // show "?": it waits for you, like a question. A still symbol after that means
        // you answered.
        if (first == QLatin1Char('?') && m_hookState != PaneState::Question) {
            m_hookState = PaneState::Question;
            m_seen = false;
        } else if (first != QLatin1Char('?') && m_hookState == PaneState::Question) {
            m_hookState = PaneState::Idle;
            m_seen = true;
        }
    } else if (isOmp()) {
        // omp shows "!" while a dialog waits. Its extension says whether for a permission
        // or an answer; the title also catches dialogs the extension does not hear of. Any
        // other symbol means the dialog is closed, answered or declined, unless the report
        // is older than the dialog: Konsole reports titles up to about 2 s late. A late
        // report that slipped through is undone by the "!" that follows, which takes the
        // extension's word for the dialog again.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (first == QLatin1Char('!') && !Theme::needsYou(m_hookState)) {
            if (now - m_dialogAt < 5000) {
                m_hookState = m_dialogState;
            } else {
                m_hookState = PaneState::Question;
                m_dialogAt = now;
            }
            m_seen = false;
            m_quietSpin = false; // a dialog is no compaction
        } else if (first != QLatin1Char('!') && Theme::needsYou(m_hookState) && now - m_dialogAt >= 1500) {
            m_hookState = PaneState::Idle;
            m_seen = true;
        }
    }
    if (animating && !m_animating) {
        // Konsole reports titles up to about 2 s late. A dialog hook from just before
        // this report belongs to a dialog that opened after the reported spin, so it
        // stays; the next still symbol brings it back.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_workingSince = now;
        const bool lateDialog = Theme::needsYou(m_hookState) && now - m_dialogAt < 1500;
        // Background stays too. Every turn starts with UserPromptSubmit, so a spin
        // without one is a /compact or the late report of the turn that just ended,
        // and the tasks still run when it stops. Out of a turn the state before it
        // comes back when it stops: a compaction nobody asked for is no turn done.
        const bool quiet = isOmp() && (m_hookState == PaneState::Idle || m_hookState == PaneState::Done || m_hookState == PaneState::Starting);
        if (quiet && !m_quietSpin) {
            m_quietSpin = true;
            m_quietState = m_hookState;
            m_quietSeen = m_seen;
        }
        if (!lateDialog && m_hookState != PaneState::Background) {
            m_hookState = PaneState::Working;
        }
        m_seen = false;
    }
    if (animating) {
        m_animating = true;
    } else if (m_animating) {
        stopSpinning();
    }
    takeTitle(title);
    recompute();
}

void Pane::stopSpinning()
{
    m_animating = false;
    if (m_quietSpin) {
        m_quietSpin = false;
        m_hookState = m_quietState;
        // A look meanwhile counts: the spin cleared m_seen, and only markSeen sets it.
        m_seen = m_quietSeen || m_seen;
    }
}

void Pane::takeTitle(const QString &title)
{
    // omp leaves the label out before a session has a title or folder; the last stays.
    if (!title.isEmpty() && title != m_title) {
        m_title = title;
        m_header->update();
        Q_EMIT changed(this);
    }
}

void Pane::openEventFile()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/konvoy/events");
    QDir().mkpath(dir);
    m_eventFile = dir + QLatin1Char('/') + m_id;
    QFile f(m_eventFile);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning("konvoy: cannot create %s", qPrintable(m_eventFile));
        return;
    }
    f.close();
    auto *watcher = new QFileSystemWatcher({m_eventFile}, this);
    connect(watcher, &QFileSystemWatcher::fileChanged, this, &Pane::readEvents);
}

void Pane::readEvents()
{
    QFile f(m_eventFile);
    if (!f.open(QIODevice::ReadOnly) || !f.seek(m_eventOffset)) {
        return;
    }
    const QByteArray data = f.readAll();
    m_eventOffset += data.size();
    m_eventBuffer += data;
    qsizetype newline;
    while ((newline = m_eventBuffer.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(m_eventBuffer.left(newline));
        m_eventBuffer.remove(0, newline + 1);
        applyEvent(line.split(QLatin1Char('\t')));
    }
}

void Pane::applyEvent(const QStringList &fields)
{
    // time  event  session_id  tool_name  notification_type  config_dir
    if (fields.size() < 2) {
        return;
    }
    bool ok = false;
    const qint64 at = qint64(QString(fields.at(0)).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok) * 1000);
    const QString event = fields.at(1);
    // The pane's shell ran omp's login (see loginCommand), and it is over, whatever came
    // of it: the pane checks again as Restart does, without logging in again. It is no
    // event of the harness's.
    if (event == QLatin1String("LoginEnded")) {
        if (m_loggingIn) {
            m_loggingIn = false;
            restart(false);
        }
        return;
    }
    const QString session = fields.value(2);
    const QString tool = fields.value(3);
    const QString type = fields.value(4);
    m_quietSpin = false; // the event says what the pane does now
    // omp's extension sends the id only once omp has written the chat, and a
    // SessionStart without one means a new chat with nothing to continue yet (/new).
    const bool clears = isOmp() && event == QLatin1String("SessionStart") && session.isEmpty();
    if ((!session.isEmpty() || clears) && session != m_sessionId) {
        m_sessionId = session;
        Q_EMIT sessionChanged();
    }
    // Claude Code's hook passes the session's config dir; omp's extension leaves it empty.
    // A program that runs a Claude Code stays the program.
    if (fields.size() > 5 && !isOmp() && !isProgram()) {
        const Account *account = m_config->accountForConfigDir(fields.at(5));
        if (account && account->key != m_account.key) {
            setAccount(*account);
        }
    }

    // A dialog event from before Claude last started working again was answered already.
    const bool fresh = !ok || at >= m_workingSince;
    const bool asks = tool == QLatin1String("AskUserQuestion") || tool == QLatin1String("ExitPlanMode");
    if (event == QLatin1String("SessionStart") || event == QLatin1String("UserPromptSubmit") || event == QLatin1String("Stop")
        || event == QLatin1String("StopFailure") || event == QLatin1String("SessionEnd") || event == QLatin1String("Resumed")) {
        m_pausedUntil = 0; // the wait is over, or the run it held up is
    }
    if (event == QLatin1String("SessionStart")) {
        awaitExtension();
        m_extensionSeen = isOmp();
        m_exited = false;
        m_hookState = PaneState::Idle;
        m_backgroundTasks.clear();
        m_seen = true;
    } else if (event == QLatin1String("UserPromptSubmit")) {
        m_hookState = PaneState::Working;
        m_promptAt = QDateTime::currentMSecsSinceEpoch();
        m_seen = false;
    } else if (event == QLatin1String("PreToolUse")) {
        if (asks && fresh) {
            m_hookState = PaneState::Question;
            m_dialogState = m_hookState;
            m_dialogAt = at;
        }
    } else if (event == QLatin1String("PermissionRequest")) {
        if (fresh) {
            m_hookState = asks ? PaneState::Question : PaneState::Permission;
            m_dialogState = m_hookState;
            m_dialogAt = at;
        }
    } else if (event == QLatin1String("Notification")) {
        if (fresh && type == QLatin1String("permission_prompt") && m_hookState != PaneState::Question) {
            m_hookState = PaneState::Permission;
        } else if (fresh && (type == QLatin1String("elicitation_dialog") || type == QLatin1String("elicitation_url_dialog"))) {
            m_hookState = PaneState::Question;
        }
    } else if (event == QLatin1String("Stop") || event == QLatin1String("StopFailure")) {
        // Shells, monitors or subagents that still run bring Claude back when they
        // end, so the pane is not done yet. That next turn's Stop updates the list.
        m_backgroundTasks = userTasks(fields.value(6));
        m_hookState = m_backgroundTasks.isEmpty() ? PaneState::Done : PaneState::Background;
        m_seen = false;
    } else if (event == QLatin1String("Paused")) {
        // omp waits before a retry: when the wait ends, in epoch seconds, in the
        // background_tasks field. omp then goes on by itself, without an event.
        bool untilOk = false;
        const qint64 until = qint64(QString(fields.value(6)).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&untilOk) * 1000);
        const qint64 left = until - QDateTime::currentMSecsSinceEpoch();
        if (untilOk && left > 0) {
            m_pausedUntil = until;
            QTimer::singleShot(int(qMin<qint64>(left + 100, std::numeric_limits<int>::max())), this, &Pane::recompute);
        } else if (untilOk) {
            m_pausedUntil = 0; // the last wait is over already
        }
    } else if (event == QLatin1String("SessionEnd")) {
        m_exited = true;
        awaitExtension(); // of an omp typed by hand next, which may run without it
    }
    if (ok) {
        m_lastEventAt = qMax(m_lastEventAt, at);
    }
    recompute();
}

void Pane::recompute()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    PaneState s = PaneState::Starting;
    if (m_exited) {
        s = PaneState::Exited;
    } else if (m_pausedUntil > now && !Theme::needsYou(m_hookState)) {
        // omp's run stays open and its title may spin, but nothing happens until then.
        // A dialog of another session meanwhile waits for you, so it shows instead.
        s = PaneState::Paused;
    } else if (m_animating) {
        s = PaneState::Working;
    } else {
        switch (m_hookState) {
        case PaneState::Permission:
        case PaneState::Question:
            s = m_hookState;
            break;
        case PaneState::Working:
            // Without title symbols only Stop ends a turn. With them, a still symbol
            // means the turn is over (finished or interrupted with Esc), after a grace
            // for the title, which Konsole reports about 2 s late.
            if (!m_titleSeen || now - m_promptAt < 3500) {
                s = PaneState::Working;
                if (m_titleSeen) {
                    QTimer::singleShot(3600, this, &Pane::recompute);
                }
            } else {
                s = m_seen ? PaneState::Idle : PaneState::Done;
            }
            break;
        case PaneState::Done:
            s = m_seen ? PaneState::Idle : PaneState::Done;
            break;
        case PaneState::Background:
            s = PaneState::Background;
            break;
        case PaneState::Idle:
        case PaneState::Paused: // only the pause time sets it
            s = PaneState::Idle;
            break;
        case PaneState::Starting:
        case PaneState::Exited:
            s = m_titleSeen ? PaneState::Idle : PaneState::Starting;
            break;
        }
    }
    setState(s);
}

void Pane::setAccount(const Account &account)
{
    m_account = account;
    m_header->update();
    Q_EMIT changed(this);
    Q_EMIT sessionChanged();
}

void Pane::dragEnterEvent(QDragEnterEvent *event)
{
    const QByteArray id = event->mimeData()->data(mimeType);
    if (id.isEmpty() || QString::fromUtf8(id) == m_id) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    m_dropOverlay->setGeometry(rect());
    m_dropOverlay->raise();
    m_dropOverlay->show();
}

void Pane::dragLeaveEvent(QDragLeaveEvent *)
{
    m_dropOverlay->hide();
}

void Pane::dropEvent(QDropEvent *event)
{
    m_dropOverlay->hide();
    const QString id = QString::fromUtf8(event->mimeData()->data(mimeType));
    if (id.isEmpty() || id == m_id) {
        return;
    }
    event->acceptProposedAction();
    Q_EMIT paneDropped(id);
}

void Pane::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_dropOverlay) {
        m_dropOverlay->setGeometry(rect());
    }
}

bool Pane::isBusy() const
{
    return m_state == PaneState::Working || m_state == PaneState::Background || m_state == PaneState::Paused || Theme::needsYou(m_state);
}

void Pane::markSeen()
{
    if (!m_seen) {
        m_seen = true;
        recompute();
    }
}

void Pane::restartClaude()
{
    restart(true);
}

void Pane::restart(bool logIn)
{
    // Something the user runs in the pane's shell meanwhile (a claude in an omp pane,
    // which the pane does not take for its own) or omp's login, which runs in the
    // shell's place, would get the command as its input. A click does nothing then.
    // The check after a login waits for the shell instead: a fresh one starts right
    // after the login (see loginCommand), and its start files may still run their
    // programs.
    const qint64 freeBy = QDateTime::currentMSecsSinceEpoch() + (logIn ? 0 : shellFreeWaitMs);
    if (!m_terminal || m_state != PaneState::Exited || !m_launched || m_loggingIn || (logIn && m_terminal->foregroundProcessId() > 0)) {
        return;
    }
    if (isProgram()) {
        m_terminal->sendInput(launchCommand(QString()) + QLatin1Char('\n'));
        focusTerminal();
        return;
    }
    // Checked again: omp may have the login by now, or have been installed. A second
    // click while omp's logins are read does nothing.
    if (m_restarting) {
        return;
    }
    m_restarting = true;
    // The terminal takes the keys afterwards unless they went elsewhere meanwhile.
    const QPointer<QWidget> focus = window()->focusWidget();
    const auto recheck = [this, focus, logIn, freeBy] {
        checkHarness(0, [this, focus, logIn, freeBy](const HarnessCheck &check) {
            whenShellFree(freeBy, [this, focus, logIn, check](bool free) {
                restartWith(check, logIn, free, focus);
            });
        });
    };
    // An omp that was not found is looked for again, in the shell's PATH read anew;
    // its answer is waited for here, not by the window.
    if (isOmp() && Omp::lookAgain(true)) {
        connect(Omp::Notifier::instance(), &Omp::Notifier::shellAnswered, this, recheck, Qt::SingleShotConnection);
        return;
    }
    recheck();
}

void Pane::whenShellFree(qint64 until, const std::function<void(bool)> &next)
{
    if (!m_terminal || m_terminal->foregroundProcessId() <= 0) {
        next(m_terminal != nullptr);
        return;
    }
    if (QDateTime::currentMSecsSinceEpoch() >= until) {
        next(false);
        return;
    }
    QTimer::singleShot(250, this, [this, until, next] {
        whenShellFree(until, next);
    });
}

void Pane::restartWith(const HarnessCheck &check, bool logIn, bool shellFree, const QPointer<QWidget> &focus)
{
    m_restarting = false;
    // Not typed into what runs in the shell's foreground (the user's), nor into
    // a pane that is no longer exited.
    if (!shellFree || !m_terminal || m_state != PaneState::Exited) {
        return;
    }
    // After a login only its result counts: a login cancelled, failed or of
    // another email or organization prints that, and only Restart logs in again.
    const bool login = logIn && check.loginHelps;
    QString command = check.works() ? launchCommand(m_sessionId)
        : login                     ? loginCommand(check)
        : check.loginHelps          ? loginOutcomeCommand(check)
                                    : refusalCommand(check);
    if (m_refused && check.works()) {
        // The shell that printed the refusal started before the cause was fixed,
        // and installing omp (or bun) changes the PATH its start files set. The
        // pane's helper starts a fresh interactive shell, which reads them again,
        // as at the pane's start; KONVOY_DIR and KONVOY_SHELL are still in this
        // shell's environment. The command is quoted a second time here, for any
        // shell (fish too, see shellQuote). A harness still refused prints why in the
        // current shell, and omp's login runs there too (it brings the PATH it needs).
        command = QStringLiteral(" exec env KONVOY_COMMAND=") + shellQuote(command) + QLatin1Char(' ') + shellQuote(paneHelperPath());
    }
    m_refused = !check.works();
    m_loggingIn = login;
    m_loginsBefore = check.logins;
    awaitExtension();
    m_terminal->sendInput(command + QLatin1Char('\n'));
    if (window()->focusWidget() == focus) {
        focusTerminal();
    }
}

bool Pane::canRestart() const
{
    return m_terminal != nullptr;
}

bool Pane::eventFilter(QObject *watched, QEvent *event)
{
    // Enter, Esc or a digit while a dialog waits: if Claude neither starts working
    // nor reports anything soon after, the dialog was declined or dismissed.
    // A program's titles say when a dialog closed, and omp's while they carry its symbols.
    if (event->type() == QEvent::KeyPress && Theme::needsYou(m_state) && !isProgram() && !(isOmp() && m_titleSeen)) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape || (key >= Qt::Key_1 && key <= Qt::Key_9)) {
            m_answerKeyAt = QDateTime::currentMSecsSinceEpoch();
            QTimer::singleShot(2000, this, &Pane::checkAnswered);
        }
    }
    return QWidget::eventFilter(watched, event);
}

void Pane::checkAnswered()
{
    if (Theme::needsYou(m_state) && !m_animating && m_lastEventAt < m_answerKeyAt) {
        m_hookState = PaneState::Idle;
        m_seen = true;
        recompute();
    }
}

void Pane::setState(PaneState state)
{
    if (state == m_state) {
        return;
    }
    const PaneState previous = m_state;
    m_state = state;
    if (qEnvironmentVariableIsSet("KONVOY_DEBUG")) {
        fprintf(stderr, "konvoy: %lld pane %s %s -> %s\n", QDateTime::currentMSecsSinceEpoch() % 100000, qPrintable(m_folder),
                qPrintable(Theme::stateText(previous)), qPrintable(Theme::stateText(state)));
    }
    m_stateSince = QDateTime::currentMSecsSinceEpoch();
    if (m_header) {
        m_header->update();
    }
    Q_EMIT stateChanged(this, previous);
    Q_EMIT changed(this);
}

void Pane::setCurrent(bool current)
{
    if (current == m_current) {
        return;
    }
    m_current = current;
    m_header->update();
    Q_EMIT changed(this);
}

void Pane::setMinimized(bool minimized)
{
    if (minimized == m_minimized) {
        return;
    }
    m_minimized = minimized;
    Q_EMIT changed(this);
}

void Pane::refreshHeader()
{
    m_header->update();
}

void Pane::focusTerminal()
{
    if (m_part && m_part->widget()) {
        m_part->widget()->setFocus(Qt::OtherFocusReason);
        return;
    }
    // No terminal yet: an omp pane waits for omp's place or logins. The pane takes the keys
    // itself, so it counts as the one typed into (MainWindow::updateSelection) and what
    // is typed meanwhile does not land in the pane that had them; launch() hands them
    // to the terminal.
    setFocus(Qt::OtherFocusReason);
}

QString Pane::shownTitle() const
{
    if (!isOmp()) {
        return m_title;
    }
    const QString omp = m_notice->isHidden() ? QStringLiteral("omp") : QStringLiteral("omp without its login binding");
    return m_title.isEmpty() ? omp : omp + QStringLiteral(" · ") + m_title;
}

QString Pane::place() const
{
    return isProgram() ? m_account.name : Config::collapseHome(m_folder);
}

void Pane::watchClaude()
{
    // Before its shell starts, the pane has no process to look below.
    if (!m_terminal || !m_launched) {
        return;
    }
    if (isProgram()) {
        watchProgram();
        return;
    }
    // omp's login runs as omp too, but the pane stays exited until its own omp starts.
    if (m_loggingIn) {
        return;
    }
    // Same claude (or omp) as last time: nothing to do, and no /proc scan.
    const QString process = Harnesses::process(m_harness);
    if (m_claudePid > 0) {
        QFile comm(QStringLiteral("/proc/%1/comm").arg(m_claudePid));
        if (comm.open(QIODevice::ReadOnly) && QString::fromLatin1(comm.readAll().trimmed()) == process) {
            checkBackground();
            return;
        }
        m_claudePid = 0;
    }
    // omp without titles and without the extension shows by the notice alone.
    const bool hadClaude = m_titleSeen || m_hookState != PaneState::Starting || (isOmp() && !m_notice->isHidden());
    QHash<qint64, QString> names;
    const QList<qint64> pids = descendants(m_terminal->terminalProcessId(), &names);
    for (qint64 pid : pids) {
        if (names.value(pid) != process) {
            continue;
        }
        m_claudePid = pid;
        if (m_exited) {
            m_exited = false;
            // A late title of the omp before it may have started the wait already.
            if (isOmp() && m_extensionWait->isActive()) {
                m_extensionWait->start();
            }
            recompute();
        }
        // A new claude may run under another account (/switch). omp has no config dir
        // of Claude Code's, so its pane keeps its account.
        if (!isOmp()) {
            const Account *account = m_config->accountForConfigDir(readEnvironmentVariable(pid, "CLAUDE_CONFIG_DIR"));
            if (account && account->key != m_account.key) {
                setAccount(*account);
            }
        }
        return;
    }
    // Claude is gone without a SessionEnd (a crash, a kill, an omp without Konvoy's
    // extension): the pane shows it, and its pause goes as at a SessionEnd.
    if (hadClaude && !m_exited) {
        m_exited = true;
        m_pausedUntil = 0;
        awaitExtension();
        recompute();
    }
}

void Pane::watchProgram()
{
    // The program runs in the foreground of the pane's shell. Once it has run, the
    // shell back in the foreground means it ended: the pane shows exited and offers
    // a restart.
    if (m_terminal->foregroundProcessId() > 0) {
        m_programSeen = true;
        if (m_exited) {
            m_exited = false;
            recompute();
        }
    } else if (m_programSeen && !m_exited) {
        m_exited = true;
        m_hookState = PaneState::Starting;
        m_animating = false;
        recompute();
    }
}

void Pane::awaitExtension()
{
    if (!isOmp()) {
        return;
    }
    m_extensionSeen = false;
    m_extensionWait->stop();
    showNotice(false);
}

void Pane::expectExtension()
{
    if (!m_extensionSeen && m_notice->isHidden() && !m_extensionWait->isActive()) {
        m_extensionWait->start();
    }
}

void Pane::checkExtension()
{
    if (m_extensionSeen || m_exited || m_loggingIn || !claudeRunning()) {
        return;
    }
    // Another extension's dialog holds up the session's start until it is answered.
    if (Theme::needsYou(m_hookState)) {
        m_extensionWait->start();
        return;
    }
    showNotice(true);
}

void Pane::showNotice(bool shown)
{
    if (shown == !m_notice->isHidden()) {
        return;
    }
    m_notice->setVisible(shown);
    m_header->update(); // the title carries it too, see shownTitle()
    Q_EMIT changed(this);
}

void Pane::checkBackground()
{
    // Claude starts a turn by itself when a background task ends, and that turn's
    // Stop brings the new list. A shell stopped from Claude's task list may end
    // without one, so when only shells were listed and none has run for a few
    // checks while Claude stays still, the pane is done. omp's extension watches omp's
    // background jobs itself and reports when they are over.
    if (isOmp()) {
        return;
    }
    const bool onlyShells = std::all_of(m_backgroundTasks.cbegin(), m_backgroundTasks.cend(), [](const QString &kind) {
        return kind == QLatin1String("shell");
    });
    if (m_state != PaneState::Background || m_animating || !onlyShells || hasShellChild(m_claudePid)) {
        m_quietChecks = 0;
        return;
    }
    if (++m_quietChecks < 4) {
        return;
    }
    m_quietChecks = 0;
    m_backgroundTasks.clear();
    m_hookState = PaneState::Done;
    recompute();
}

bool Pane::claudeRunning() const
{
    if (!m_terminal) {
        return false;
    }
    const int shellPid = m_terminal->terminalProcessId();
    if (shellPid <= 0) {
        return false;
    }
    QHash<qint64, QString> names;
    const QList<qint64> pids = descendants(shellPid, &names);
    const QString process = Harnesses::process(m_harness);
    for (qint64 pid : pids) {
        if (names.value(pid) == process) {
            return true;
        }
    }
    return false;
}

void Pane::onOverrideShortcut(QKeyEvent *event, bool &override)
{
    Q_EMIT shortcutCheck(event, override);
}
