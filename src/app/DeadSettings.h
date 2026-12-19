#pragma once

// Settings of features the lean build removed (lean B7.4), one table
// for the two places that must agree about them:
//  - Settings::load removes the loadCleanup rows, so a dead key does
//    not sit in the file forever;
//  - settingssync::travels sends none of them to other computers, so a
//    lean machine neither propagates their deletion to a full build
//    nor takes them back from one (F-21).
// A removed plugin's own section is the exception in the table's
// spirit: its configuration is kept (a local reinstall uses it again,
// B1.2) and only kept from travelling -- except winshun.web, whose
// sites keep travelling so they are there when it is installed again;
// cloudbackup's does not (its repository address is this computer's
// setup, like the sync routing that was removed with it).

#include "RemovedPlugins.h"

#include <QStringView>

#include <algorithm>

namespace ws::deadsettings {

struct Row {
    const char16_t* key; // "Mcp" a section, "Appearance/UiStyle" one key
    bool prefix; // the key itself and everything under it
    bool loadCleanup;
};

inline constexpr Row kRows[] {
    {u"Mcp", true, true}, // the MCP server
    {u"Update", true, true}, // the in-app updater
    {u"Setup", true, true}, // the first-run guide (lean Q1)
    {u"Appearance/UiStyle", false, true}, // the removed interface styles
    {u"Appearance/GlassTransparency", false, true}, // the removed glass sliders
    {u"Appearance/GlassClarity", false, true},
    {u"Appearance/DonateOnGleaningPage", false, true}, // donate / gleaning
    {u"Launcher/ExplorerTypingFrame", false, true}, // the #548 selection frame
    {u"Favorites/Hotkeys", true, true}, // favorite global hotkeys (#619)
    {u"Taskbar/SearchBox", false, true}, // the taskbar search box
    {u"Taskbar/SearchBoxStyle", false, true},
    {u"Taskbar/SearchBoxSide", false, true},
    {u"Plugins/GalleryHidden", false, true}, // the plugin library
    {u"Plugins/GalleryOrder", false, true},
    {u"Plugins/WebSearchMigrated", false, true},
    {u"Clipboard/ExcludedApps", false, true}, // the clipboard excluded-apps list
};

inline bool matches(const Row& row, QStringView iniKey) noexcept
{
    const QStringView key(row.key);
    if (iniKey.compare(key, Qt::CaseInsensitive) == 0)
        return true;
    return row.prefix && iniKey.size() > key.size() && iniKey.startsWith(key, Qt::CaseInsensitive)
        && iniKey[key.size()] == u'/';
}

// A key of a removed feature: never travels.
inline bool isDeadKey(QStringView iniKey) noexcept
{
    return std::ranges::any_of(kRows, [&](const Row& row) { return matches(row, iniKey); });
}

// A removed plugin's section ("Plugin.winshun.kill"), web excepted.
inline bool isDeadPluginSection(QStringView section) noexcept
{
    if (!section.startsWith(u"Plugin.", Qt::CaseInsensitive))
        return false;
    const QStringView id = section.mid(7);
    return removedOfficialPluginId(id) && id.compare(u"winshun.web", Qt::CaseInsensitive) != 0;
}

} // namespace ws::deadsettings
