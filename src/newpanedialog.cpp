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
    connect(m_accounts, &QButtonGroup::buttonToggled, this, [this](QAbstractButton *, bool checked) {
        // At once: Open must not continue the last account's chat with this one.
        if (checked) {
            selectHarness();
            fillChats();
        }
    });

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

    // The chats of the folder, read again shortly after the folder changes and at once
    // when the account does.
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

    // Claude Code or another harness, only a choice when the config lists one.
    if (!config->harnesses().isEmpty()) {
        layout->addSpacing(6);
        auto *harnessLabel = sectionLabel(QStringLiteral("Harness"), this);
        layout->addWidget(harnessLabel);
        m_harness = new QComboBox(this);
        m_harness->addItem(QStringLiteral("Claude Code"), Config::claudeKey());
        for (const Harness &harness : config->harnesses()) {
            m_harness->addItem(harness.name, harness.key);
        }
        layout->addWidget(m_harness);
        m_folderParts.append({harnessLabel, m_harness});
        selectHarness();
        connect(m_harness, &QComboBox::currentIndexChanged, this, &NewPaneDialog::fillChats);
        connect(m_harness, &QComboBox::activated, this, [this] {
            m_harnessPicked = true;
        });
    }

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Open"));
    layout->addWidget(m_buttons);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    fillFolders(config->lastFolder());
    fillChats();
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

QString NewPaneDialog::harnessKey() const
{
    return m_harness ? m_harness->currentData().toString() : Config::claudeKey();
}

void NewPaneDialog::selectHarness()
{
    if (!m_harness || m_harnessPicked) {
        return;
    }
    auto *button = qobject_cast<AccountButton *>(m_accounts->checkedButton());
    const Harness *harness = m_config->defaultHarness(button ? button->account() : Account());
    const QSignalBlocker blocker(m_harness);
    m_harness->setCurrentIndex(m_harness->findData(harness ? harness->key : Config::claudeKey()));
}

QString NewPaneDialog::sessionId() const
{
    return m_chats->currentData().toString();
}

void NewPaneDialog::fillChats()
{
    m_chatsTimer->stop();
    // Before an account is chosen the chats of all accounts count; after that only
    // the ones that account can continue.
    QStringList dirs;
    const QString key = accountKey();
    for (const Account &account : m_config->accounts()) {
        if (key.isEmpty() || account.key == key) {
            dirs.append(account.configDir);
        }
    }
    const QString keep = sessionId();
    m_chats->clear();
    m_chats->addItem(QIcon::fromTheme(QStringLiteral("document-new")), QStringLiteral("New chat"));
    const QString f = folder();
    if (f.isEmpty() || m_config->harness(harnessKey())) {
        return;
    }
    auto *model = qobject_cast<QStandardItemModel *>(m_chats->model());
    for (const Chat &chat : Chats::recent(dirs, f)) {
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
    m_folders->setMessage(program ? QStringLiteral("%1 runs in its own pane.\nIt needs no folder and no conversation.").arg(button->account().name)
                                  : QString());
    const QString f = folder();
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(program || (!accountKey().isEmpty() && !f.isEmpty() && QDir(f).exists()));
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
