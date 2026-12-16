#include "SafeRemove.h"

#include "Win32Util.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

#include <windows.h>
#include <winioctl.h> // FSCTL_GET_REPARSE_POINT

#include <cstring>
#include <vector>

using namespace Qt::StringLiterals;

namespace ws::plugin::saferemove {

namespace {

QString native(const QString& path)
{
    QString out = QDir::toNativeSeparators(QDir::cleanPath(path));
    while (out.size() > 3 && out.endsWith(u'\\'))
        out.chop(1); // no trailing slash: RemoveDirectoryW on a link with one reaches the target
    return out;
}

// The reparse target of an open link, as Crawler reads it (the buffer is
// REPARSE_DATA_BUFFER, ntifs.h not being in the user-mode headers).
QString reparseTarget(HANDLE handle, const QString& linkPath, DWORD tag)
{
    std::vector<std::uint32_t> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE / sizeof(std::uint32_t));
    DWORD bytes = 0;
    if (!::DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(),
            static_cast<DWORD>(buffer.size() * sizeof(std::uint32_t)), &bytes, nullptr)
        || bytes < 16)
        return {};
    const auto* data = reinterpret_cast<const std::byte*>(buffer.data());
    const auto word = [&](std::size_t at) {
        std::uint16_t v = 0;
        std::memcpy(&v, data + at, sizeof v);
        return v;
    };
    bool relative = false;
    std::size_t pathBuffer = 16;
    if (tag == IO_REPARSE_TAG_SYMLINK) {
        if (bytes < 20)
            return {};
        relative = (buffer[4] & 1) != 0; // SYMLINK_FLAG_RELATIVE
        pathBuffer = 20;
    } else if (tag != IO_REPARSE_TAG_MOUNT_POINT) {
        return {};
    }
    const std::size_t offset = word(8);
    const std::size_t length = word(10);
    if (length == 0 || pathBuffer + offset + length > bytes)
        return {};
    std::wstring target(length / sizeof(wchar_t), L'\0');
    std::memcpy(target.data(), data + pathBuffer + offset, target.size() * sizeof(wchar_t));
    if (relative) {
        const QString joined = QFileInfo(linkPath).absolutePath() + u'/' + QString::fromStdWString(target);
        return native(QFileInfo(joined).absoluteFilePath());
    }
    QString out = QString::fromStdWString(target);
    if (out.startsWith(uR"(\\??\UNC\)"_s))
        out = uR"(\\)"_s + out.mid(8);
    else if (out.startsWith(uR"(\\??\)"_s))
        out = out.mid(4);
    return native(out);
}

// Removes the link at `path` alone, then checks its target is still
// there when it was before. Empty on success, else why.
QString removeLinkItself(const QString& path, const LinkInfo& info)
{
    const QString target = info.target;
    const bool targetWasThere = !target.isEmpty() && QFileInfo::exists(target);
    bool gone = false;
    if (info.directory) {
        const std::wstring wide = win32::longPath(native(path).toStdWString());
        gone = ::RemoveDirectoryW(wide.c_str()) != 0;
    } else {
        gone = QFile::remove(path);
    }
    if (!gone)
        return u"删不掉链接 %1"_s.arg(native(path));
    if (targetWasThere && !QFileInfo::exists(target))
        return u"删链接 %1 时它指向的 %2 也不在了"_s.arg(native(path), target);
    return {};
}

} // namespace

LinkInfo linkInfo(const QString& path)
{
    LinkInfo info;
    const QString clean = native(path);
    const std::wstring wide = win32::longPath(clean.toStdWString());
    const HANDLE handle = ::CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        // Nothing there, or not readable as a reparse point: Qt's reading
        // is the fallback (a junction/symlink it can see is still a link).
        const QFileInfo qt(path);
        info.link = qt.isJunction() || qt.isSymLink();
        info.directory = qt.isDir();
        if (info.link)
            info.target = native(qt.symLinkTarget());
        return info;
    }
    FILE_ATTRIBUTE_TAG_INFO tag {};
    const bool read = ::GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof tag) != 0;
    if (read && (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag.ReparseTag)) {
        info.directory = (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT || tag.ReparseTag == IO_REPARSE_TAG_SYMLINK) {
            info.link = true;
            info.target = reparseTarget(handle, clean, tag.ReparseTag);
        } else {
            info.unknownSurrogate = true;
        }
    }
    ::CloseHandle(handle);
    return info;
}

QString removeTree(const QString& path)
{
    const QFileInfo there(path);
    if (!there.exists() && !there.isSymLink() && !there.isJunction())
        return {}; // nothing there (a dangling link still exists()s false: the link checks catch it)
    const LinkInfo top = linkInfo(path);
    if (top.unknownSurrogate)
        return u"%1 是不认识的链接类型，没有删除"_s.arg(native(path));
    if (top.link)
        return removeLinkItself(path, top);
    if (!there.isDir()) {
        // A plain file: removed as itself, re-checked as no link first.
        if (linkInfo(path).link)
            return removeLinkItself(path, linkInfo(path));
        return QFile::remove(path) ? QString() : u"删不掉 %1"_s.arg(native(path));
    }

    // Aside first, all or nothing: the rename fails whole while a program
    // holds the folder's files, and the folder stays installed as it was.
    const QString parent = QFileInfo(QDir::cleanPath(path)).absolutePath();
    const QString holder = QDir(parent).filePath(
        u".winshun-remove-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().rename(path, holder))
        return u"删不掉 %1：它的程序可能还在运行"_s.arg(native(path));

    const auto kept = [&](const QString& why) {
        return u"%1；剩下的保留在 %2，下次启动再试"_s.arg(why, native(holder));
    };

    // Scan the holder iteratively, never descending into a link (so no
    // cycle), hidden and system entries included.
    QStringList links;
    QStringList stack {holder};
    while (!stack.isEmpty()) {
        const QString dir = stack.takeLast();
        const QDir here(dir);
        for (const QFileInfo& entry :
            here.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            const LinkInfo info = linkInfo(entry.filePath());
            if (info.unknownSurrogate)
                return kept(u"%1 里有不认识的链接类型 %2，没有继续删除"_s.arg(native(path), native(entry.filePath())));
            if (info.link) {
                links.push_back(entry.filePath());
                continue;
            }
            if (entry.isDir())
                stack.push_back(entry.filePath());
        }
    }
    // The links go one by one, each re-checked: what was a link at the
    // scan must still be one, or nothing more is touched.
    for (const QString& link : links) {
        const LinkInfo now = linkInfo(link);
        if (!now.link)
            return kept(u"%1 在删除时变了，没有继续删除"_s.arg(native(link)));
        if (const QString why = removeLinkItself(link, now); !why.isEmpty())
            return kept(why);
    }
    if (!QDir(holder).removeRecursively())
        return kept(u"删不掉 %1"_s.arg(native(path)));
    return {};
}

void sweepHolders(const QString& parentDir)
{
    if (parentDir.isEmpty())
        return;
    const QDir parent(parentDir);
    for (const QString& name :
        parent.entryList({u".winshun-remove-*"_s}, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        (void)removeTree(parent.filePath(name)); // a failure keeps the holder for the next start
}

} // namespace ws::plugin::saferemove
