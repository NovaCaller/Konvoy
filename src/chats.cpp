#include "chats.h"
#include "omplogins.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <optional>

namespace
{
// Claude Code writes the titles and the last prompt again after every turn, so the
// end of a chat file holds the newest ones.
constexpr qint64 tailBytes = 256 * 1024;

QString oneLine(QString text)
{
    text = text.simplified();
    return text.size() > 90 ? text.left(89) + QChar(0x2026) : text;
}

QString readTitle(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return QString();
    }
    const qint64 start = qMax<qint64>(0, f.size() - tailBytes);
    f.seek(start);
    const QList<QByteArray> lines = f.readAll().split('\n');
    QString aiTitle;
    QString lastPrompt;
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QByteArray &line = *it;
        const bool custom = line.contains("\"type\":\"custom-title\"");
        const bool ai = aiTitle.isEmpty() && line.contains("\"type\":\"ai-title\"");
        const bool prompt = lastPrompt.isEmpty() && line.contains("\"type\":\"last-prompt\"");
        if (!custom && !ai && !prompt) {
            continue;
        }
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        if (custom) {
            const QString title = o.value(QLatin1String("customTitle")).toString();
            if (!title.isEmpty()) {
                return oneLine(title);
            }
        } else if (ai) {
            aiTitle = o.value(QLatin1String("aiTitle")).toString();
        } else {
            lastPrompt = o.value(QLatin1String("lastPrompt")).toString();
        }
    }
    return oneLine(aiTitle.isEmpty() ? lastPrompt : aiTitle);
}

// The text of a message's content: a string, or the text blocks of a list.
QString contentText(const QJsonValue &content)
{
    if (content.isString()) {
        return content.toString();
    }
    QString text;
    for (const QJsonValue &block : content.toArray()) {
        const QJsonObject o = block.toObject();
        if (o.value(QLatin1String("type")).toString() == QLatin1String("text")) {
            text += o.value(QLatin1String("text")).toString();
        }
    }
    return text;
}

// omp starts a session file with a title slot, a 256-byte line it rewrites in place for
// every new title (its own or a /rename), then the header. Files from before the slot
// start with the header, which may carry the title. A chat without a title falls back
// to its newest title_change entry, then to its last prompt.
QString readOmpTitle(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return QString();
    }
    for (int line = 0; line < 2; ++line) {
        const QJsonObject o = QJsonDocument::fromJson(f.readLine(64 * 1024)).object();
        const QString type = o.value(QLatin1String("type")).toString();
        if (type != QLatin1String("title") && type != QLatin1String("session")) {
            break;
        }
        const QString title = o.value(QLatin1String("title")).toString();
        if (!title.trimmed().isEmpty()) {
            return oneLine(title);
        }
    }
    const qint64 start = qMax<qint64>(0, f.size() - tailBytes);
    f.seek(start);
    const QList<QByteArray> lines = f.readAll().split('\n');
    QString lastPrompt;
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QByteArray &line = *it;
        if (line.contains("\"type\":\"title_change\"")) {
            const QString title = QJsonDocument::fromJson(line).object().value(QLatin1String("title")).toString();
            if (!title.trimmed().isEmpty()) {
                return oneLine(title);
            }
        } else if (lastPrompt.isEmpty() && line.contains("\"type\":\"message\"") && line.contains("\"role\":\"user\"")) {
            const QJsonObject message = QJsonDocument::fromJson(line).object().value(QLatin1String("message")).toObject();
            if (message.value(QLatin1String("role")).toString() == QLatin1String("user")) {
                lastPrompt = contentText(message.value(QLatin1String("content")));
            }
        }
    }
    return oneLine(lastPrompt);
}

// A path below root, relative to it ("" for root itself), or nothing when outside.
// Like omp's isRelativeWithin, a relative part starting with ".." counts as outside.
std::optional<QString> relativeWithin(const QString &root, const QString &path)
{
    if (root.isEmpty()) {
        return std::nullopt;
    }
    if (path == root) {
        return QString();
    }
    if (path.startsWith(root + QLatin1Char('/'))) {
        const QString relative = path.mid(root.size() + 1);
        if (relative.startsWith(QLatin1String(".."))) {
            return std::nullopt;
        }
        return relative;
    }
    return std::nullopt;
}

QString canonical(const QString &path)
{
    const QString c = QFileInfo(path).canonicalFilePath();
    return c.isEmpty() ? QDir::cleanPath(path) : c;
}

const QRegularExpression &sessionIdPattern()
{
    static const QRegularExpression uuid(QStringLiteral("^[0-9a-fA-F-]{8,64}$"));
    return uuid;
}
}

namespace Chats
{
QString projectFolderName(const QString &folder)
{
    static const QRegularExpression other(QStringLiteral("[^a-zA-Z0-9]"));
    return QString(folder).replace(other, QStringLiteral("-"));
}

QList<Chat> recent(const QStringList &configDirs, const QString &folder, int max)
{
    QStringList roots;
    for (const QString &dir : configDirs) {
        const QString root = QFileInfo(dir + QStringLiteral("/projects")).canonicalFilePath();
        if (!root.isEmpty() && !roots.contains(root)) {
            roots.append(root);
        }
    }
    QList<Chat> chats;
    QSet<QString> seen;
    const QRegularExpression &uuid = sessionIdPattern();
    for (const QString &root : std::as_const(roots)) {
        const QDir dir(root + QLatin1Char('/') + projectFolderName(folder));
        const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.jsonl")}, QDir::Files, QDir::Time);
        int looked = 0;
        for (const QFileInfo &file : files) {
            // Empty chats are skipped, so a few more than wanted are read.
            if (++looked > max * 3) {
                break;
            }
            const QString id = file.completeBaseName();
            if (!uuid.match(id).hasMatch() || seen.contains(id)) {
                continue;
            }
            const QString title = readTitle(file.filePath());
            if (title.isEmpty()) {
                continue;
            }
            seen.insert(id);
            chats.append(Chat{id, title, file.lastModified()});
        }
    }
    std::sort(chats.begin(), chats.end(), [](const Chat &a, const Chat &b) {
        return a.modified > b.modified;
    });
    if (chats.size() > max) {
        chats.resize(max);
    }
    return chats;
}

QString ompSessionFolderName(const QString &folder)
{
    // As omp's getDefaultSessionDirName: the temp folder first, as the more specific
    // root, then home, else the absolute path. Only slashes, backslashes and colons
    // become dashes. The temp folder is the one of the panes' omp, as os.tmpdir() takes
    // it from the shell's variables.
    static const QRegularExpression separators(QStringLiteral("[/\\\\:]"));
    const QString path = canonical(folder);
    QString tmpDir = QStringLiteral("/tmp");
    for (const QString &name : {QStringLiteral("TMPDIR"), QStringLiteral("TMP"), QStringLiteral("TEMP")}) {
        if (const QString value = Omp::variable(name); !value.isEmpty()) {
            tmpDir = value;
            break;
        }
    }
    if (const std::optional<QString> rel = relativeWithin(canonical(tmpDir), path)) {
        return rel->isEmpty() ? QStringLiteral("-tmp") : QStringLiteral("-tmp-") + QString(*rel).replace(separators, QStringLiteral("-"));
    }
    if (const std::optional<QString> rel = relativeWithin(canonical(QDir::homePath()), path)) {
        return QLatin1Char('-') + QString(*rel).replace(separators, QStringLiteral("-"));
    }
    QString absolute = path;
    while (absolute.startsWith(QLatin1Char('/'))) {
        absolute.remove(0, 1);
    }
    return QStringLiteral("--") + absolute.replace(separators, QStringLiteral("-")) + QStringLiteral("--");
}

static QString ompSessionsRoot(const QString &ompDir)
{
    // As omp's DirResolver: the default agent folder (~/<PI_CONFIG_DIR or .omp>/agent)
    // keeps its sessions in $XDG_DATA_HOME/omp once that folder exists (omp config
    // init-xdg); any other agent folder keeps them in its own sessions/. The variables
    // are the shell's, which the panes' omp runs in.
    QString configDir = Omp::variable(QStringLiteral("PI_CONFIG_DIR"));
    if (configDir.isEmpty()) {
        configDir = QStringLiteral(".omp");
    }
    const QString defaultAgent = QDir::cleanPath(QDir::homePath() + QLatin1Char('/') + configDir + QStringLiteral("/agent"));
    const QString xdgData = Omp::variable(QStringLiteral("XDG_DATA_HOME"));
    if (QDir::cleanPath(ompDir) == defaultAgent && !xdgData.isEmpty() && QFileInfo::exists(xdgData + QStringLiteral("/omp"))) {
        return QDir::cleanPath(xdgData + QStringLiteral("/omp/sessions"));
    }
    return QDir::cleanPath(ompDir + QStringLiteral("/sessions"));
}

bool ompSessionExists(const QString &ompDir, const QString &folder, const QString &id)
{
    // The id goes into a name filter: any other text could match as a wildcard.
    if (!sessionIdPattern().match(id).hasMatch()) {
        return false;
    }
    const QDir root(ompSessionsRoot(ompDir));
    const QStringList filter{QStringLiteral("*_") + id + QStringLiteral(".jsonl")};
    const auto has = [&root, &filter](const QString &name) {
        return !QDir(root.filePath(name)).entryList(filter, QDir::Files).isEmpty();
    };
    if (has(ompSessionFolderName(folder))) {
        return true;
    }
    // omp's /move, /wt and /resume take a chat to another project. Like omp, only the
    // project folders themselves, without links: a session's subagents lie deeper.
    const QStringList projects = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    return std::any_of(projects.cbegin(), projects.cend(), has);
}

QList<Chat> recentOmp(const QStringList &ompDirs, const QString &folder, int max)
{
    QStringList roots;
    for (const QString &dir : ompDirs) {
        const QString root = QFileInfo(ompSessionsRoot(dir)).canonicalFilePath();
        if (!root.isEmpty() && !roots.contains(root)) {
            roots.append(root);
        }
    }
    const QString name = ompSessionFolderName(folder);
    QList<Chat> chats;
    QSet<QString> seen;
    for (const QString &root : std::as_const(roots)) {
        // A session's subagents live in a folder of the same name next to it.
        const QFileInfoList files = QDir(root + QLatin1Char('/') + name).entryInfoList({QStringLiteral("*.jsonl")}, QDir::Files, QDir::Time);
        int looked = 0;
        for (const QFileInfo &file : files) {
            if (++looked > max * 3) {
                break;
            }
            const QString base = file.completeBaseName();
            const QString id = base.mid(base.lastIndexOf(QLatin1Char('_')) + 1);
            if (!sessionIdPattern().match(id).hasMatch() || seen.contains(id)) {
                continue;
            }
            const QString title = readOmpTitle(file.filePath());
            if (title.isEmpty()) {
                continue;
            }
            seen.insert(id);
            chats.append(Chat{id, title, file.lastModified()});
        }
    }
    std::sort(chats.begin(), chats.end(), [](const Chat &a, const Chat &b) {
        return a.modified > b.modified;
    });
    if (chats.size() > max) {
        chats.resize(max);
    }
    return chats;
}

QString age(const QDateTime &time)
{
    const QDateTime now = QDateTime::currentDateTime();
    const qint64 minutes = time.secsTo(now) / 60;
    if (minutes < 1) {
        return QStringLiteral("just now");
    }
    if (minutes < 60) {
        return QStringLiteral("%1 min ago").arg(minutes);
    }
    if (time.date() == now.date()) {
        return QStringLiteral("%1 h ago").arg(minutes / 60);
    }
    if (time.date() == now.date().addDays(-1)) {
        return QStringLiteral("yesterday");
    }
    return QLocale::c().toString(time, QStringLiteral("d MMM"));
}
}
