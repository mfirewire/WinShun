#pragma once

// Taking the old ws command line's folder back off the user's PATH: ws is
// gone from this branch, but a copy that once put <install>\bin on the
// user's PATH (and noted the entry it wrote) still has it taken out on
// uninstall (UninstallCleanup). The PATH is read from the registry, not
// from this program's environment (which is as old as this program's
// start).

#include <QString>
#include <QStringList>

#include <windows.h>

#include <string>

namespace ws::cli {

// <the folder of this program>\bin, native separators: where ws.exe lived,
// and the folder that was put on the PATH.
QString binFolder();

// ---- a PATH as text: entries between ';', as the registry keeps them ----

// The entries of a PATH, as Windows reads it: between ';', but a ';' inside
// double quotes belongs to the entry ("C:\a;b\bin" is one). Empty entries and
// quotes stay as written, so that joining the list with ';' gives `path` back.
QStringList splitPath(const QString& path);
// How `folder` is written on a PATH: native separators, in quotes when its name holds a ';'.
// (Kept as test surface: tst_legacyresidue pins the PATH text rules.)
QString entryOf(const QString& folder);

// An entry made comparable: unquoted, %VAR% expanded, native separators, no
// closing '\', a short name (PROGRA~1) in its long form. Only a name with a
// '~' in it is asked of the file system: GetLongPathName on a disconnected
// share or drive stalls for many seconds, and this runs for every entry.
QString normalized(const QString& entry);
bool sameFolder(const QString& a, const QString& b);
bool hasEntry(const QString& path, const QString& folder);
// `path` with `folder` at the end, unless an entry names it already. Every
// other character stays as it was (quotes, %VAR%, empty entries).
// (Kept as test surface, like entryOf.)
QString withEntry(const QString& path, const QString& folder);
// Whether an entry reads exactly `entry` (character for character, not
// another spelling of the same folder).
bool hasExactEntry(const QString& path, const QString& entry);
// `path` without its last entry that reads exactly `entry` (with one ';'); the
// rest stays as it was. Another spelling of the folder is the user's, not ours.
QString withoutExactEntry(const QString& path, const QString& entry);

// ---- the registry ----

// Where the lists are. Replaced in the tests, which must not touch the real ones.
struct Locations {
    HKEY userRoot = HKEY_CURRENT_USER;
    std::wstring userKey = L"Environment";
    // The folder WinShun itself put on the user's PATH is noted here (value
    // "CliPathEntry"): an entry the installer wrote, or the user, is not WinShun's to take out.
    HKEY recordRoot = HKEY_CURRENT_USER;
    std::wstring recordKey = L"Software\\WinShun";
};

// A value as stored. Read raw: a PATH is REG_EXPAND_SZ, and expanding it on
// the way in would write the expanded text back out (QSettings does).
//
// Only ERROR_FILE_NOT_FOUND means "not there" (present false, error 0). Any
// other failure (a value of another type: ERROR_UNSUPPORTED_TYPE; no access;
// one that kept growing: ERROR_MORE_DATA) is `error`, and the value is neither
// there nor absent: whoever writes must not take it for an empty PATH.
struct RawValue {
    QString text;
    DWORD type = REG_EXPAND_SZ;
    bool present = false;
    DWORD error = 0;
};
// The read starts over when the value outgrew its buffer between asking
// the size and reading it.
RawValue readValue(HKEY root, const std::wstring& key, const wchar_t* name);
// Writes the value with `type` (a key that is not there is made); the Win32 error, 0 when it worked.
DWORD writeValue(HKEY root, const std::wstring& key, const wchar_t* name, const QString& text, DWORD type);
// Deletes the value; true when it is gone (or was not there).
bool deleteValue(HKEY root, const std::wstring& key, const wchar_t* name);
// Deletes the key when nothing is in it (no values, no subkeys); true when it is gone.
bool deleteKeyIfEmpty(HKEY root, const std::wstring& key);

// ---- taking the old ws folder off the user's PATH ----

// Takes out the entry WinShun put there (the noted one, character for
// character), nothing else. ERROR_NOT_FOUND when it did not put `bin` there; a
// PATH that cannot be read comes back as its error, the note untouched.
DWORD removeFromUserPath(const QString& bin, const Locations& where = {});

} // namespace ws::cli
