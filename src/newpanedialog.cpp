#include "newpanedialog.h"
#include "chats.h"
#include "theme.h"
#include "usage.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QDateTime>
#include <QFontMetricsF>
#include <QStandardItemModel>
#include <QTimer>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

namespace
{
constexpr int starWidth = 26;
constexpr int folderRole = Qt::UserRole + 1;

QLabel *sectionLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QFont f = label->font();
    f.setWeight(QFont::DemiBold);
    label->setFont(f);
    return label;
}
}

// ---------------------------------------------------------------- AccountButton

AccountButton::AccountButton(const Account &account, QWidget *parent)
    : QAbstractButton(parent)
    , m_account(account)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setToolTip(QStringLiteral("%1 (press %2)").arg(account.name, account.key));
}

QSize AccountButton::sizeHint() const
{
    return QSize(150, 54);
}

void AccountButton::setUsage(const AccountUsage *usage)
{
    m_usage = usage ? std::optional<AccountUsage>(*usage) : std::nullopt;
    update();
}

void AccountButton::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);

    QColor bg = pal.color(QPalette::Window).lighter(isChecked() ? 150 : (m_hover ? 135 : 125));
    p.setPen(isChecked() ? QPen(m_account.color, 2) : (hasFocus() ? QPen(Theme::accent(), 1) : QPen(Qt::NoPen)));
    p.setBrush(isChecked() ? Theme::withAlpha(m_account.color, 0.22) : bg);
    p.drawRoundedRect(r, 6, 6);

    // At its limit: the frame stays as it is, so a pick still shows; the content fades.
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const bool limited = m_usage && (m_usage->fiveHour.full(now) || m_usage->sevenDay.full(now));
    const qreal opacity = limited ? 0.4 : 1;
    p.setOpacity(opacity);
    Theme::paintBadge(p, QRectF(r.x() + 10, r.y() + 9, 20, 20), m_account);

    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    p.setFont(bold);
    p.setPen(pal.color(QPalette::WindowText));
    p.drawText(QRectF(r.x() + 38, r.y() + 8, r.width() - 44, 22), Qt::AlignVCenter | Qt::AlignLeft, m_account.name);

    QFont small = font();
    small.setPointSizeF(font().pointSizeF() - 1);
    p.setFont(small);
    p.setPen(pal.color(QPalette::PlaceholderText));
    const QRectF line(r.x() + 10, r.y() + 32, r.width() - 16, 16);
    if (m_account.program || !m_usage) {
        p.drawText(line, Qt::AlignVCenter | Qt::AlignLeft,
                   m_account.program ? QFileInfo(m_account.command.section(QLatin1Char(' '), 0, 0)).fileName() : QStringLiteral("5h –   7d –"));
        return;
    }
    // "5h 32%   7d 100%", piece by piece: a full window's percent in red at full strength.
    const QFontMetricsF metrics(small);
    qreal x = line.x();
    auto piece = [&](const QString &text, bool full) {
        p.setOpacity(full ? 1 : opacity);
        p.setPen(full ? Theme::stateColor(PaneState::Exited) : pal.color(QPalette::PlaceholderText));
        p.drawText(QRectF(x, line.y(), line.right() - x, line.height()), Qt::AlignVCenter | Qt::AlignLeft, text);
        x += metrics.horizontalAdvance(text);
    };
    piece(QStringLiteral("5h "), false);
    piece(m_usage->fiveHour.percentText(now), m_usage->fiveHour.full(now));
    piece(QStringLiteral("   7d "), false);
    piece(m_usage->sevenDay.percentText(now), m_usage->sevenDay.full(now));
}

void AccountButton::enterEvent(QEnterEvent *)
{
    m_hover = true;
    update();
}

void AccountButton::leaveEvent(QEvent *)
{
    m_hover = false;
    update();
}

// ---------------------------------------------------------------- FolderList

FolderList::FolderList(QWidget *parent)
    : QListWidget(parent)
{
    setIconSize(QSize(16, 16));
    setUniformItemSizes(true);
}

void FolderList::mousePressEvent(QMouseEvent *event)
{
    QListWidgetItem *item = itemAt(event->position().toPoint());
    if (item && event->button() == Qt::LeftButton && event->position().x() < starWidth) {
        Q_EMIT starClicked(item->data(folderRole).toString());
        return;
    }
    QListWidget::mousePressEvent(event);
}

void FolderList::setMessage(const QString &message)
{
    m_message = message;
    viewport()->update();
}

void FolderList::paintEvent(QPaintEvent *event)
{
    if (m_message.isEmpty()) {
        QListWidget::paintEvent(event);
        return;
    }
    QPainter p(viewport());
    p.setPen(palette().color(QPalette::Active, QPalette::PlaceholderText));
    p.drawText(viewport()->rect().adjusted(32, 0, -32, 0), Qt::AlignCenter | Qt::TextWordWrap, m_message);
}

// ---------------------------------------------------------------- NewPaneDialog

NewPaneDialog::NewPaneDialog(Config *config, const UsageModel *usage, const QStringList &openSessions, QWidget *parent)
    : QDialog(parent)
    , m_config(config)
    , m_openSessions(openSessions)
{
    setWindowTitle(QStringLiteral("New pane"));
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(8);
    // omp installed since Konvoy started shows up here; asking the shell anew is left to
    // a pane's Restart. The dialog never waits for the shell: until it has said where
    // omp is (Omp::known), omp shows as pending, and the dialog fills in when the shell
    // answers, also when a pane's Restart asked it anew meanwhile.
    Omp::lookAgain();

    layout->addWidget(sectionLabel(QStringLiteral("Account"), this));
    auto *accountRow = new QHBoxLayout;
    m_accounts = new QButtonGroup(this);
    m_accounts->setExclusive(true);
    for (const Account &account : config->accounts()) {
        auto *button = new AccountButton(account, this);
        button->setUsage(usage->usage(account.key));
        // Also every 30 seconds, so a limit that resets while the dialog is open lets go.
        connect(usage, &UsageModel::changed, button, [button, usage] {
            button->setUsage(usage->usage(button->account().key));
        });
        m_accounts->addButton(button);
        accountRow->addWidget(button);
    }
    accountRow->addStretch();
    layout->addLayout(accountRow);
    // Programs other than Claude Code get their own row, shown only when there are any.
    if (!config->programs().isEmpty()) {
        layout->addSpacing(6);
        layout->addWidget(sectionLabel(QStringLiteral("Program"), this));
        auto *programRow = new QHBoxLayout;
        for (const Account &program : config->programs()) {
            auto *button = new AccountButton(program, this);
            m_accounts->addButton(button);
            programRow->addWidget(button);
        }
        programRow->addStretch();
        layout->addLayout(programRow);
    }
    connect(m_accounts, &QButtonGroup::buttonToggled, this, &NewPaneDialog::updateOk);

    layout->addSpacing(6);
    auto *folderLabel = sectionLabel(QStringLiteral("Folder"), this);
    layout->addWidget(folderLabel);
    m_folders = new FolderList(this);
    m_folders->setMinimumHeight(220);
    layout->addWidget(m_folders);
    connect(m_folders, &FolderList::starClicked, this, &NewPaneDialog::togglePin);
    connect(m_folders, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (item) {
            m_path->setText(Config::collapseHome(item->data(folderRole).toString()));
        }
    });
    connect(m_folders, &QListWidget::itemDoubleClicked, this, [this] {
        if (m_buttons->button(QDialogButtonBox::Ok)->isEnabled()) {
            accept();
        }
    });

    auto *pathRow = new QHBoxLayout;
    m_path = new QLineEdit(this);
    m_path->setPlaceholderText(QStringLiteral("~/folder"));
    pathRow->addWidget(m_path, 1);
    auto *browse = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open-folder")), QStringLiteral("Browse…"), this);
    pathRow->addWidget(browse);
    layout->addLayout(pathRow);
    connect(m_path, &QLineEdit::textChanged, this, &NewPaneDialog::updateOk);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString start = folder().isEmpty() ? QDir::homePath() : folder();
        const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("Folder for the new pane"), start);
        if (!chosen.isEmpty()) {
            m_path->setText(Config::collapseHome(chosen));
        }
    });

    // The chats of the folder, read again shortly after the folder is typed, and at
    // once when the account or harness changes: Open must not resume a chat the
    // chosen account and harness do not keep.
    layout->addSpacing(6);
    auto *chatLabel = sectionLabel(QStringLiteral("Conversation"), this);
    layout->addWidget(chatLabel);
    m_chats = new QComboBox(this);
    m_folderParts = {folderLabel, m_folders, m_path, browse, chatLabel, m_chats};
    m_chats->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_chats->setMinimumContentsLength(30);
    layout->addWidget(m_chats);
    m_chatsTimer = new QTimer(this);
    m_chatsTimer->setSingleShot(true);
    m_chatsTimer->setInterval(150);
    connect(m_chatsTimer, &QTimer::timeout, this, &NewPaneDialog::fillChats);
    connect(m_path, &QLineEdit::textChanged, m_chatsTimer, qOverload<>(&QTimer::start));

    // Last: the harness, of those the chosen account offers; the chat list follows it.
    layout->addSpacing(6);
    auto *harnessLabel = sectionLabel(QStringLiteral("Harness"), this);
    layout->addWidget(harnessLabel);
    m_harnessBox = new QComboBox(this);
    layout->addWidget(m_harnessBox);
    // Why a harness cannot start for the account, said below the drop-down.
    m_harnessReason = new QLabel(this);
    m_harnessReason->setWordWrap(true);
    m_harnessReason->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(m_harnessReason);
    m_folderParts.append({harnessLabel, m_harnessBox, m_harnessReason});
    // activated comes only from the user (mouse or keys), after currentIndexChanged.
    connect(m_harnessBox, &QComboBox::activated, this, [this] {
        m_harnessTouched = true;
        m_chosen = harness();
        fillHarnesses();
    });
    connect(m_harnessBox, &QComboBox::currentIndexChanged, this, [this] {
        m_chatsTimer->stop();
        fillChats();
    });
    connect(m_accounts, &QButtonGroup::buttonToggled, this, [this](QAbstractButton *, bool checked) {
        if (checked) {
            fillHarnesses(true);
        }
    });
    // omp's logins are read again each time the dialog opens, in the background: omp
    // reads its own store anew, or first fetches the list from an auth broker where one
    // is set up; usually about half a second.
    auto *check = OmpLoginCheck::instance();
    connect(check, &OmpLoginCheck::finished, this, [this](const QString &ompDir) {
        m_checked.insert(ompDir);
        fillHarnesses();
    });
    // omp may be found now, or no more, and its chats may be elsewhere (Omp::variable):
    // the logins are read anew for the omp the shell's PATH has.
    connect(Omp::Notifier::instance(), &Omp::Notifier::shellAnswered, this, [this] {
        m_checked.clear();
        checkLogins();
        fillHarnesses(true);
    });
    checkLogins();

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Open"));
    layout->addWidget(m_buttons);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    fillFolders(config->lastFolder());
    fillHarnesses(true);
    updateOk();
    resize(560, sizeHint().height());
}

QString NewPaneDialog::accountKey() const
{
    auto *button = qobject_cast<AccountButton *>(m_accounts->checkedButton());
    return button ? button->account().key : QString();
}

QString NewPaneDialog::folder() const
{
    const QString text = m_path->text().trimmed();
    return text.isEmpty() ? QString() : QDir::cleanPath(Config::expandHome(text));
}

bool NewPaneDialog::isProgram() const
{
    auto *button = qobject_cast<AccountButton *>(m_accounts->checkedButton());
    return button && button->account().program;
}

Harness NewPaneDialog::harness() const
{
    return m_harnessBox->currentData().toInt() == int(Harness::Omp) ? Harness::Omp : Harness::Claude;
}

const Account *NewPaneDialog::chosenAccount() const
{
    auto *button = qobject_cast<AccountButton *>(m_accounts->checkedButton());
    return button && !button->account().program ? &button->account() : nullptr;
}

void NewPaneDialog::fillHarnesses(bool chats)
{
    const Account *account = chosenAccount();
    // Before an account is chosen, every harness that may come up.
    QList<Harness> list = account ? Harnesses::offered(*account) : QList<Harness>{Harness::Claude};
    if (!account && (!Omp::known() || Omp::installed())) {
        list.append(Harness::Omp);
    }
    // An older result counts as not in yet: logins may have changed since.
    const OmpLogins *logins = account && m_checked.contains(account->ompDir) ? OmpLoginCheck::instance()->result(account->ompDir) : nullptr;

    const Harness before = harness();
    const bool hadItems = m_harnessBox->count() > 0;
    {
        const QSignalBlocker blocker(m_harnessBox);
        m_harnessBox->clear();
        m_checks.clear();
        auto *model = qobject_cast<QStandardItemModel *>(m_harnessBox->model());
        for (const Harness h : std::as_const(list)) {
            const HarnessCheck check = account ? Harnesses::check(*account, h, logins) : HarnessCheck();
            m_checks.insert(int(h), check);
            m_harnessBox->addItem(Harnesses::name(h), int(h));
            const QString runs = h == Harness::Omp ? QStringLiteral("Runs the account's OmpCommand, omp by default")
                                                   : QStringLiteral("Runs the account's Command");
            m_harnessBox->setItemData(m_harnessBox->count() - 1, check.detail.isEmpty() ? runs : runs + QLatin1Char('\n') + check.detail, Qt::ToolTipRole);
            // omp lacking the login stays to choose: its pane logs in to it first.
            if (check.state == HarnessCheck::State::Refused && !check.loginHelps && model) {
                model->item(m_harnessBox->count() - 1)->setEnabled(false);
            }
        }
        // A choice made by hand stays while it can start (or log in first); else the
        // first that works.
        Harness pick = Harnesses::order(*m_config, account ? *account : Account()).first();
        const HarnessCheck chosen = m_checks.value(int(m_chosen));
        if (m_harnessTouched && m_checks.contains(int(m_chosen)) && (chosen.state != HarnessCheck::State::Refused || chosen.loginHelps)) {
            pick = m_chosen;
        } else if (account) {
            pick = Harnesses::preferred(*m_config, *account, logins);
        } else if (!list.contains(pick)) {
            pick = list.first();
        }
        m_harnessBox->setCurrentIndex(qMax(0, m_harnessBox->findData(int(pick))));
    }
    // A single harness shows greyed out: there is nothing to choose.
    m_harnessBox->setEnabled(list.size() > 1 && !isProgram());

    // The reason below: the chosen one's while it waits, else the refused one's.
    QString reason;
    QString detail;
    for (auto it = m_checks.cbegin(); it != m_checks.cend(); ++it) {
        if (it.value().state == HarnessCheck::State::Refused) {
            reason = it.value().reason;
            detail = it.value().detail;
            if (it.value().loginHelps) {
                reason = QStringLiteral("omp has no login for profile %1. Click Open to proceed to login.").arg(account->name);
            }
        }
    }
    const HarnessCheck current = m_checks.value(int(harness()));
    if (current.state == HarnessCheck::State::Pending) {
        reason = current.reason;
        detail.clear();
    }
    m_harnessReason->setText(reason);
    m_harnessReason->setToolTip(detail);
    // Hidden by the choice alone (see updateOk) it keeps its place, so nothing moves.
    QSizePolicy policy = m_harnessReason->sizePolicy();
    policy.setRetainSizeWhenHidden(!reason.isEmpty());
    m_harnessReason->setSizePolicy(policy);
    if (chats || (hadItems && harness() != before)) {
        m_chatsTimer->stop();
        fillChats();
    }
    updateOk();
}

void NewPaneDialog::checkLogins()
{
    // Not before the shell has said where omp is: asking omp would wait for it.
    if (!Omp::known()) {
        return;
    }
    OmpLoginCheck *check = OmpLoginCheck::instance();
    for (const Account &account : m_config->accounts()) {
        if (Harnesses::offered(account, Harness::Omp) && !m_checked.contains(account.ompDir) && check->request(account.ompDir, 0)) {
            m_checked.insert(account.ompDir); // answered at once: omp is not installed
        }
    }
}

QString NewPaneDialog::sessionId() const
{
    return m_chats->currentData().toString();
}

void NewPaneDialog::fillChats()
{
    // Before an account is chosen the chats of all accounts count; after that only
    // the ones that account can continue, from where the chosen harness keeps them.
    const bool omp = harness() == Harness::Omp;
    QStringList dirs;
    const QString key = accountKey();
    for (const Account &account : m_config->accounts()) {
        const QString dir = omp ? account.ompDir : account.configDir;
        if ((key.isEmpty() || account.key == key) && !dir.isEmpty()) {
            dirs.append(dir); // an omp-only account has no Claude Code chats
        }
    }
    const QString keep = sessionId();
    m_chats->clear();
    m_chats->addItem(QIcon::fromTheme(QStringLiteral("document-new")), QStringLiteral("New chat"));
    const QString f = folder();
    if (f.isEmpty()) {
        return;
    }
    auto *model = qobject_cast<QStandardItemModel *>(m_chats->model());
    for (const Chat &chat : omp ? Chats::recentOmp(dirs, f) : Chats::recent(dirs, f)) {
        const bool open = m_openSessions.contains(chat.id);
        m_chats->addItem(QIcon::fromTheme(QStringLiteral("dialog-messages")),
                         QStringLiteral("%1 · %2%3").arg(chat.title, Chats::age(chat.modified), open ? QStringLiteral(" · open in a pane") : QString()),
                         chat.id);
        if (open && model) {
            model->item(m_chats->count() - 1)->setEnabled(false);
        }
    }
    const int again = m_chats->findData(keep);
    m_chats->setCurrentIndex(again > 0 ? again : 0);
}

void NewPaneDialog::fillFolders(const QString &select)
{
    const QSignalBlocker blocker(m_folders);
    m_folders->clear();
    const QStringList pinned = m_config->pinnedFolders();
    QStringList folders = pinned;
    for (const QString &f : m_config->recentFolders()) {
        if (!folders.contains(f)) {
            folders.append(f);
        }
    }
    QListWidgetItem *selected = nullptr;
    for (const QString &f : std::as_const(folders)) {
        const bool isPinned = pinned.contains(f);
        auto *item = new QListWidgetItem(QIcon::fromTheme(isPinned ? QStringLiteral("starred-symbolic") : QStringLiteral("non-starred-symbolic")),
                                         Config::collapseHome(f), m_folders);
        item->setData(folderRole, f);
        item->setToolTip(isPinned ? QStringLiteral("Pinned. Click the star to unpin.") : QStringLiteral("Recent. Click the star to pin."));
        if (!QDir(f).exists()) {
            item->setForeground(palette().color(QPalette::PlaceholderText));
        }
        if (f == select) {
            selected = item;
        }
    }
    if (selected) {
        m_folders->setCurrentItem(selected);
        m_path->setText(Config::collapseHome(select));
    }
}

void NewPaneDialog::togglePin(const QString &folder)
{
    QStringList pinned = m_config->pinnedFolders();
    if (pinned.contains(folder)) {
        pinned.removeAll(folder);
    } else {
        pinned.append(folder);
    }
    m_config->setPinnedFolders(pinned);
    const QString keep = this->folder();
    fillFolders(keep);
}

void NewPaneDialog::updateOk()
{
    const bool program = isProgram();
    for (QWidget *w : std::as_const(m_folderParts)) {
        w->setEnabled(!program);
    }
    // Why the folder parts are grey, said in the list itself: the dialog keeps its size.
    auto *button = qobject_cast<AccountButton *>(m_accounts->checkedButton());
    m_folders->setMessage(program ? QStringLiteral("%1 runs in its own pane.\nIt needs no harness, folder or conversation.").arg(button->account().name)
                                  : QString());
    // A single harness stays greyed out (see fillHarnesses).
    m_harnessBox->setEnabled(!program && m_harnessBox->count() > 1);
    // Open leads to omp's login only while omp is chosen, and only then is it said. The
    // other reasons are of entries that cannot be chosen, and stay.
    const bool otherChosen = harness() != Harness::Omp && m_checks.value(int(Harness::Omp)).loginHelps;
    m_harnessReason->setVisible(!program && !otherChosen && !m_harnessReason->text().isEmpty());
    const QString f = folder();
    // A harness that cannot start, or whose check runs still, keeps Open off. omp that
    // lacks the account's login opens: the pane logs in to it first.
    const bool startable = m_checks.value(int(harness())).opens();
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(program || (!accountKey().isEmpty() && !f.isEmpty() && QDir(f).exists() && startable));
}

void NewPaneDialog::keyPressEvent(QKeyEvent *event)
{
    // The account letter selects that account, unless the user is typing a path.
    if (!m_path->hasFocus() && event->modifiers() == Qt::NoModifier) {
        const QString key = event->text().toUpper();
        for (QAbstractButton *b : m_accounts->buttons()) {
            auto *button = static_cast<AccountButton *>(b);
            if (!key.isEmpty() && button->account().key.compare(key, Qt::CaseInsensitive) == 0) {
                button->setChecked(true);
                return;
            }
        }
    }
    QDialog::keyPressEvent(event);
}
