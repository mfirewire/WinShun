#include "UpdatePackage.h"

#include "platform/IniStore.h"

#include <QFileInfo>

#include <windows.h>

using namespace Qt::StringLiterals;

namespace ws::update {

namespace {

constexpr auto kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                               L"{C582F95C-EAF2-4AF2-961D-E35C4506652A}_is1"; // upstream installer AppId

// The folder Setup installed into, from the uninstall key in that hive;
// empty when there is none.
QString installLocation(HKEY root, DWORD view)
{
    wchar_t value[MAX_PATH * 2] = {};
    DWORD bytes = sizeof(value);
    if (::RegGetValueW(root, kUninstallKey, L"InstallLocation", RRF_RT_REG_SZ | view, nullptr, value, &bytes)
        != ERROR_SUCCESS)
        return {};
    return QString::fromWCharArray(value);
}

} // namespace

bool setupInstalled()
{
    for (const QString& folder : {installLocation(HKEY_LOCAL_MACHINE, RRF_SUBKEY_WOW6464KEY),
             installLocation(HKEY_LOCAL_MACHINE, RRF_SUBKEY_WOW6432KEY), installLocation(HKEY_CURRENT_USER, 0)}) {
        if (!folder.isEmpty() && QFileInfo::exists(folder))
            return true;
    }
    return false;
}

bool helperRunning()
{
    const HANDLE mutex = ::OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\WinShun.Updating");
    if (mutex)
        ::CloseHandle(mutex);
    return mutex || ::GetLastError() == ERROR_ACCESS_DENIED;
}

// update.ini through ini::Store: written off the GUI thread (QSettings' sync
// may wait 30 s for its lock file), on disk before the program ends (main()
// waits for the writer).
void rememberElevation(const QString& dataDir, bool elevated)
{
    ini::Store& state = ini::Store::of(dataDir + u"\\update.ini"_s);
    if (elevated)
        state.setValue(u"ElevatedBeforeUpdate"_s, true);
    else
        state.remove(u"ElevatedBeforeUpdate"_s);
}

bool elevatedBeforeUpdate(const QString& dataDir)
{
    return ini::Store::of(dataDir + u"\\update.ini"_s).value(u"ElevatedBeforeUpdate"_s).toBool();
}

ElevationStep ElevationWait::next(Clock::time_point now, bool helper, bool wanted, bool windowOpen)
{
    if (helper)
        return now < started + kHelperGiven ? ElevationStep::Wait : ElevationStep::Done;
    if (!wanted)
        return ElevationStep::Done;
    if (!helperEnded)
        helperEnded = now;
    if (windowOpen) {
        windowSeen = now;
        return now < *helperEnded + kWindowsGiven ? ElevationStep::Wait : ElevationStep::Ask;
    }
    return windowSeen && now < *windowSeen + kSettled ? ElevationStep::Wait : ElevationStep::Restart;
}

} // namespace ws::update
