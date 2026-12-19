#include "CommandLine.h"

#include "ScoopInstall.h"
#include "Win32Util.h"

#include <QCoreApplication>
#include <QDir>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace ws::cli {

namespace {

constexpr const wchar_t* kRecordName = L"CliPathEntry";
// How often a PATH that changes under our hands is read again before giving up.
constexpr int kAttempts = 4;

QString expandVariables(const QString& text)
{
    return text.contains(u'%') ? QString::fromStdWString(win32::expandEnvironment(text.toStdWString())) : text;
}

// The note gone; the key it lived in too, when nothing else is in it.
void dropNote(const Locations& where)
{
    deleteValue(where.recordRoot, where.recordKey, kRecordName);
    deleteKeyIfEmpty(where.recordRoot, where.recordKey);
}

} // namespace

QString binFolder()
{
    return scoop::stablePath(QCoreApplication::applicationDirPath()) + u"\\bin"_s; // a Scoop copy: through "current"
}

QStringList splitPath(const QString& path)
{
    QStringList entries;
    qsizetype start = 0;
    bool quoted = false;
    for (qsizetype i = 0; i < path.size(); ++i) {
        if (path[i] == u'"') {
            quoted = !quoted;
        } else if (path[i] == u';' && !quoted) {
            entries.push_back(path.mid(start, i - start));
            start = i + 1;
        }
    }
    entries.push_back(path.mid(start));
    return entries;
}

QString entryOf(const QString& folder)
{
    const QString native = QDir::toNativeSeparators(folder);
    return native.contains(u';') ? u'"' + native + u'"' : native;
}

QString normalized(const QString& entry)
{
    QString text = entry.trimmed();
    if (text.size() >= 2 && text.startsWith(u'"') && text.endsWith(u'"'))
        text = text.mid(1, text.size() - 2).trimmed();
    if (text.isEmpty())
        return text;
    text = QDir::toNativeSeparators(QDir::cleanPath(expandVariables(text)));
    // The long form of a short name (PROGRA~1); a folder that is not there stays
    // as written. Only a name that has a '~' can be one: asking about the others
    // reaches out to the disk, and a PATH entry may be a share that is not there.
    if (text.contains(u'~')) {
        std::wstring wide = text.toStdWString();
        std::wstring longForm(32768, L'\0');
        const DWORD n = ::GetLongPathNameW(wide.c_str(), longForm.data(), static_cast<DWORD>(longForm.size()));
        if (n > 0 && n < longForm.size())
            text = QString::fromWCharArray(longForm.c_str(), static_cast<qsizetype>(n));
    }
    return text;
}

bool sameFolder(const QString& a, const QString& b)
{
    const QString left = normalized(a);
    return !left.isEmpty() && left.compare(normalized(b), Qt::CaseInsensitive) == 0;
}

bool hasEntry(const QString& path, const QString& folder)
{
    const QStringList entries = splitPath(path);
    return std::ranges::any_of(entries, [&](const QString& entry) { return sameFolder(entry, folder); });
}

QString withEntry(const QString& path, const QString& folder)
{
    if (hasEntry(path, folder))
        return path;
    const QString entry = entryOf(folder);
    if (path.isEmpty())
        return entry;
    return path.endsWith(u';') ? path + entry : path + u';' + entry;
}

bool hasExactEntry(const QString& path, const QString& entry)
{
    return !entry.isEmpty() && splitPath(path).contains(entry);
}

QString withoutExactEntry(const QString& path, const QString& entry)
{
    if (entry.isEmpty())
        return path;
    QStringList entries = splitPath(path);
    const qsizetype at = entries.lastIndexOf(entry);
    if (at < 0)
        return path;
    entries.removeAt(at);
    return entries.join(u';');
}

RawValue readValue(HKEY root, const std::wstring& key, const wchar_t* name)
{
    RawValue out;
    constexpr DWORD kTypes = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
    for (int attempt = 0; attempt < 8; ++attempt) {
        DWORD type = 0;
        DWORD size = 0;
        LSTATUS status = ::RegGetValueW(root, key.c_str(), name, kTypes, &type, nullptr, &size);
        if (status == ERROR_FILE_NOT_FOUND)
            return out; // the only way to be absent
        if (status != ERROR_SUCCESS) {
            out.error = static_cast<DWORD>(status); // another type (ERROR_UNSUPPORTED_TYPE), no access…
            return out;
        }
        std::wstring buffer(size / sizeof(wchar_t) + 1, L'\0');
        size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
        status = ::RegGetValueW(root, key.c_str(), name, kTypes, &type, buffer.data(), &size);
        if (status == ERROR_MORE_DATA)
            continue; // it grew between the two calls: from the top
        if (status == ERROR_FILE_NOT_FOUND)
            return out; // gone between them
        if (status != ERROR_SUCCESS) {
            out.error = static_cast<DWORD>(status);
            return out;
        }
        out.text = QString::fromWCharArray(buffer.c_str()); // up to the closing null
        out.type = type;
        out.present = true;
        return out;
    }
    out.error = ERROR_MORE_DATA; // it never stopped growing
    return out;
}

DWORD writeValue(HKEY root, const std::wstring& key, const wchar_t* name, const QString& text, DWORD type)
{
    HKEY handle = nullptr;
    LSTATUS status = ::RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr);
    if (status != ERROR_SUCCESS)
        return static_cast<DWORD>(status);
    const std::wstring data = text.toStdWString();
    status = ::RegSetValueExW(handle, name, 0, type, reinterpret_cast<const BYTE*>(data.c_str()),
        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
    ::RegCloseKey(handle);
    return static_cast<DWORD>(status);
}

bool deleteValue(HKEY root, const std::wstring& key, const wchar_t* name)
{
    const LSTATUS status = ::RegDeleteKeyValueW(root, key.c_str(), name);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
}

bool deleteKeyIfEmpty(HKEY root, const std::wstring& key)
{
    HKEY handle = nullptr;
    if (::RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS)
        return false;
    DWORD subKeys = 0;
    DWORD values = 0;
    const bool empty = ::RegQueryInfoKeyW(handle, nullptr, nullptr, nullptr, &subKeys, nullptr, nullptr, &values, nullptr, nullptr,
                           nullptr, nullptr) == ERROR_SUCCESS
        && subKeys == 0 && values == 0;
    ::RegCloseKey(handle);
    return empty && ::RegDeleteKeyW(root, key.c_str()) == ERROR_SUCCESS;
}

DWORD removeFromUserPath(const QString& bin, const Locations& where)
{
    const RawValue noted = readValue(where.recordRoot, where.recordKey, kRecordName);
    if (!noted.present || !sameFolder(noted.text, bin))
        return ERROR_NOT_FOUND;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        const RawValue current = readValue(where.userRoot, where.userKey, L"Path");
        if (current.error != 0)
            return current.error; // unreadable: the PATH and the note stay
        const QString updated = withoutExactEntry(current.text, noted.text);
        if (!current.present || updated == current.text) {
            // Not there as we wrote it: gone already, or the user's own spelling of the folder.
            const bool otherSpelling = current.present && hasEntry(current.text, bin);
            dropNote(where);
            return otherSpelling ? ERROR_NOT_FOUND : 0;
        }
        const RawValue again = readValue(where.userRoot, where.userKey, L"Path");
        if (again.error != 0)
            return again.error;
        if (again.present != current.present || again.text != current.text || again.type != current.type)
            continue; // changed meanwhile: look again
        const DWORD error = writeValue(where.userRoot, where.userKey, L"Path", updated, current.type);
        if (error != 0)
            return error;
        dropNote(where);
        return 0;
    }
    return ERROR_BUSY;
}

} // namespace ws::cli
