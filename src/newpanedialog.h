#pragma once

#include <QAbstractButton>
#include <QDialog>
#include <QListWidget>

#include "config.h"
#include "omplogins.h"
#include "usage.h"

#include <QHash>
#include <QSet>

#include <optional>

class QButtonGroup;
class QComboBox;
class QTimer;
class QDialogButtonBox;
class QLabel;
class QLineEdit;

// One account in the dialog: badge, name and its usage. An account at its limit is
// greyed out, with the full window's 100% in red, and can still be picked.
class AccountButton : public QAbstractButton
{
    Q_OBJECT
public:
    AccountButton(const Account &account, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    const Account &account() const { return m_account; }
    void setUsage(const AccountUsage *usage); // null: none known

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    Account m_account;
    std::optional<AccountUsage> m_usage;
    bool m_hover = false;
};

// Folder list with a star in front of every entry. Clicking the star pins or unpins.
class FolderList : public QListWidget
{
    Q_OBJECT
public:
    explicit FolderList(QWidget *parent = nullptr);
    // Shown instead of the folders while set (e.g. why the list is greyed out).
    void setMessage(const QString &message);

Q_SIGNALS:
    void starClicked(const QString &folder);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_message;
};

class NewPaneDialog : public QDialog
{
    Q_OBJECT
public:
    // openSessions: chats already running in a pane, which cannot be continued twice.
    NewPaneDialog(Config *config, const UsageModel *usage, const QStringList &openSessions, QWidget *parent = nullptr);

    QString accountKey() const;
    QString folder() const;
    QString sessionId() const; // empty for a new chat
    bool isProgram() const;
    // The coding agent the account runs in the pane: the first one that works for it at
    // first, in the order of its Harness and [General] Harness.
    Harness harness() const;

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    void fillFolders(const QString &select);
    void togglePin(const QString &folder);
    void updateOk();
    void fillChats();
    // The drop-down holds the harnesses the chosen account offers, a refused one greyed
    // with the reason below. Filled again when the account changes, when omp's logins
    // are read and when the shell tells where omp is; a choice made by hand stays.
    // The chats are read again at once when the harness changes, or always with chats.
    void fillHarnesses(bool chats = false);
    // Reads omp's logins for every OmpDir not read yet, once Konvoy knows where omp is.
    void checkLogins();
    const Account *chosenAccount() const; // null before one is chosen, and for a program

    Config *m_config;
    QButtonGroup *m_accounts;
    QComboBox *m_harnessBox;
    QLabel *m_harnessReason;
    bool m_harnessTouched = false;     // the user picked a harness by hand
    Harness m_chosen = Harness::Claude; // the one picked by hand
    QHash<int, HarnessCheck> m_checks;  // of the harnesses in the drop-down
    QSet<QString> m_checked;            // omp agent dirs whose logins were read since the dialog opened or the shell answered
    FolderList *m_folders;
    QLineEdit *m_path;
    QComboBox *m_chats;
    QTimer *m_chatsTimer;
    QStringList m_openSessions;
    QDialogButtonBox *m_buttons;
    QList<QWidget *> m_folderParts; // greyed out while a program is chosen, with the harness
};
