#include "LegacyResidue.h"

#include "Manifest.h"
#include "RemovedPlugins.h"
#include "SafeRemove.h"

#include <QDir>
#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace ws::plugin::legacy {

namespace {

// `dir` is `parent`/<name> and nothing else (no separators in the name,
// the parent as given, case aside).
bool directlyInside(const QString& parent, const QString& name, QString* dir)
{
    if (parent.isEmpty() || name.isEmpty() || name.contains(u'/') || name.contains(u'\\') || name == u".."_s)
        return false;
    const QString candidate = QDir(parent).filePath(name);
    if (QFileInfo(QDir::cleanPath(candidate)).absolutePath().compare(
            QFileInfo(QDir::cleanPath(parent)).absoluteFilePath(), Qt::CaseInsensitive)
        != 0)
        return false;
    if (dir)
        *dir = QDir::toNativeSeparators(candidate);
    return true;
}

bool there(const QString& path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink() || info.isJunction();
}

} // namespace

QList<BundledResidue> bundledResidues(const QString& bundledDir)
{
    QList<BundledResidue> out;
    if (bundledDir.isEmpty())
        return out;
    const QDir dir(bundledDir);
    for (const QFileInfo& info :
        dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!removedOfficialPluginId(info.fileName()))
            continue;
        BundledResidue residue;
        residue.id = info.fileName();
        residue.dir = QDir::toNativeSeparators(info.absoluteFilePath());
        const saferemove::LinkInfo link = saferemove::linkInfo(info.filePath());
        if (link.unknownSurrogate) {
            residue.state = u"是不认识的链接类型，没有自动删除"_s;
            residue.deletable = false;
        } else if (link.link) {
            residue.link = true;
            residue.linkTarget = link.target;
            residue.state = link.target.isEmpty() ? u"是一个链接"_s : u"是一个链接，指向 %1"_s.arg(link.target);
        } else if (!info.isDir()) {
            residue.state = u"不是文件夹"_s;
        } else if (!QFileInfo::exists(info.filePath() + u"/plugin.json"_s)) {
            residue.state = u"文件夹里没有 plugin.json"_s;
        } else {
            QString error;
            const std::optional<Manifest> manifest = Manifest::load(info.filePath() + u"/plugin.json"_s, &error);
            if (!manifest) {
                residue.state = u"plugin.json 读不了：%1"_s.arg(error);
            } else if (manifest->id.compare(residue.id, Qt::CaseInsensitive) != 0) {
                // Positively another plugin under a removed name: not
                // proven residue, left for the user to look at.
                residue.state = u"manifest 里的 id 是 %1，和文件夹名不一致，没有自动删除"_s.arg(manifest->id);
                residue.deletable = false;
            } else {
                residue.name = manifest->name.pick(u"zh"_s);
                residue.version = manifest->version;
                residue.state = u"旧版本留下的随包插件，这个版本不再加载它"_s;
            }
        }
        out.push_back(std::move(residue));
    }
    return out;
}

QString removeBundledResidue(const QString& bundledDir, const QString& id)
{
    if (!removedOfficialPluginId(id))
        return u"%1 不在已移除插件的清单里，没有删除"_s.arg(id);
    QString dir;
    if (!directlyInside(bundledDir, id, &dir))
        return u"%1 不在随包插件文件夹里，没有删除"_s.arg(id);
    if (!there(dir))
        return {}; // already gone
    for (const BundledResidue& residue : bundledResidues(bundledDir)) {
        if (residue.id.compare(id, Qt::CaseInsensitive) == 0 && !residue.deletable)
            return residue.state;
    }
    return saferemove::removeTree(dir);
}

ShadowedCopy shadowedUserCopy(const QString& userDir, const QString& id)
{
    ShadowedCopy copy;
    QString dir;
    if (!validPluginId(id) || !directlyInside(userDir, id, &dir) || !there(dir))
        return copy;
    copy.present = true;
    const saferemove::LinkInfo link = saferemove::linkInfo(dir);
    if (link.link) {
        copy.link = true;
        copy.linkTarget = link.target;
        copy.state = link.target.isEmpty() ? u"是一个链接"_s : u"是一个链接，指向 %1"_s.arg(link.target);
        return copy;
    }
    QString error;
    if (const std::optional<Manifest> manifest = Manifest::load(dir + u"/plugin.json"_s, &error);
        manifest && manifest->id.compare(id, Qt::CaseInsensitive) == 0)
        copy.version = manifest->version;
    return copy;
}

QString removeShadowedUserCopy(const QString& userDir, const QString& id)
{
    if (!validPluginId(id))
        return u"不是插件 id"_s;
    QString dir;
    if (!directlyInside(userDir, id, &dir))
        return u"%1 不在你的插件文件夹里，没有删除"_s.arg(id);
    return saferemove::removeTree(dir);
}

namespace {

QStringList legacyPaths(const QString& appDir)
{
    if (appDir.isEmpty())
        return {};
    return {QDir(appDir).filePath(u"bin/ws.exe"_s), QDir(appDir).filePath(u"WinShunMcp.exe"_s)};
}

} // namespace

QList<LegacyFile> legacyFiles(const QString& appDir)
{
    QList<LegacyFile> out;
    for (const QString& path : legacyPaths(appDir)) {
        if (!there(path))
            continue;
        LegacyFile file;
        file.path = QDir::toNativeSeparators(path);
        file.name = QDir(appDir).relativeFilePath(path).replace(u'/', u'\\');
        const saferemove::LinkInfo link = saferemove::linkInfo(path);
        file.link = link.link;
        file.linkTarget = link.target;
        out.push_back(std::move(file));
    }
    return out;
}

QString removeLegacyFile(const QString& appDir, const QString& path)
{
    for (const QString& known : legacyPaths(appDir)) {
        if (QDir::cleanPath(path).compare(QDir::cleanPath(known), Qt::CaseInsensitive) == 0)
            return saferemove::removeTree(known);
    }
    return u"%1 不是旧版留下的 ws/MCP 文件，没有删除"_s.arg(QDir::toNativeSeparators(path));
}

} // namespace ws::plugin::legacy
