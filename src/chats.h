#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

// Claude Code keeps every chat as <config dir>/projects/<folder>/<session id>.jsonl,
// omp as <agent dir>/sessions/<folder>/<time>_<session id>.jsonl.
struct Chat {
    QString id;
    QString title; // the /rename name or the harness's own title, else the last prompt
    QDateTime modified;
};

namespace Chats
{
// "/home/me/my.app" becomes "-home-me-my-app", as Claude Code names the folder.
QString projectFolderName(const QString &folder);

// The latest chats in a folder, newest first, from the projects folders of the given
// config dirs (shared projects folders count once). Chats without any text are left out.
QList<Chat> recent(const QStringList &configDirs, const QString &folder, int max = 15);

// The latest omp chats in a folder, newest first, from the sessions folders of the
// given omp agent dirs (shared ones count once). Chats without any text are left out.
QList<Chat> recentOmp(const QStringList &ompDirs, const QString &folder, int max = 15);

// The folder's name as omp names it: relative to the temp folder (as the shell's
// TMPDIR, TMP or TEMP set it, else /tmp) or the home folder when inside one, else
// absolute. "~/code/my.app" becomes "-code-my.app", "<tmp>/x" "-tmp-x", "/srv/x"
// "--srv-x--".
QString ompSessionFolderName(const QString &folder);

// Whether omp keeps a session with this id, so that omp --resume finds it: in the
// folder's own project first, else in any other, as omp looks for it.
bool ompSessionExists(const QString &ompDir, const QString &folder, const QString &id);

// "5 min ago", "3 h ago", "yesterday", "12 Oct"
QString age(const QDateTime &time);
}
