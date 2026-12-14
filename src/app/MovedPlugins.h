#pragma once

// The screenshot was part of WinShun.exe up to 0.17 (GitHub #138), and this
// branch keeps the move of its settings into the plugin (moveCaptureSettings).
// The plugins that went to the library are not fetched here: lean has no
// library, and a plugin the user had on is simply not there any more
// (2026-12-14).

#include "Settings.h"

#include <QString>
#include <QStringList>

namespace ws::moved {

// The screenshot, a plugin since 0.17 (winshun.capture). Its settings were
// [Capture] in WinShun.ini, and its switch [Capture] Enabled.
inline constexpr QStringView kCapture = u"winshun.capture";
// What the built-in screenshot did, as the plugin's permissions: said yes
// to already by who had it on ([Plugin.winshun.capture] Confirmed=).
// This is the migration's original scope, not the latest manifest's list;
// later additions still go through Catalog's permission confirmation.
QStringList capturePermissions();
// The familiar name of a feature that came with Win顺 before it was a plugin
// (the wizard says it while installing the copy it carries).
QString name(QStringView id);
// For who had the screenshot on: [Capture] of `settingsFile` into the
// plugin's capture.ini under `dataRoot` (not over one there; PrintScreenBefore
// too, so that PrtScn can still be given back), and out of `settingsFile`
// but the screenshot history's keyword and PrtScn recovery record. The
// plugin switch and confirmed permissions are published in the same INI
// update; a restart can recover it even if interrupted before App saves.
// True: it was on, and is moved; Enabled gone means it is not moved twice.
bool moveCaptureSettings(const QString& settingsFile, const QString& dataRoot);

} // namespace ws::moved
