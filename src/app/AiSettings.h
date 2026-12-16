#pragma once

// The settings catalog: one table naming every setting the settings search
// and the winshun://settings/<page> links can find, with the page, tab and
// row title it lives under. It began as the AI settings surface; that
// surface is gone from the lean build, and what remains is the descriptive
// table the search reads. The builders still take the Settings member each
// entry describes (unnamed, unused) so a renamed or deleted member breaks
// the build here instead of leaving a stale row.

#include "Settings.h"
#include "SystemCatalog.h"

#include <QString>
#include <QStringList>

#include <vector>

namespace ws::aisettings {

struct Entry {
    QString key; // the file's own "Section/Key"; "Launcher/Autostart" is no key of the file
    const char* title = nullptr; // what the settings page calls it (Chinese, translated for the user: "AiSettings")
    const char* rowTitle = nullptr; // ... where it differs from the settings page's row, for finding it there
    QString section; // see sections()
    int tab = -1; // of its page, for opening the page there
    bool hidden = false; // no row the search finds (a key kept so the table stays complete)

    QString titleText() const; // translated
    QString rowTitleText() const; // as the settings page has it, translated; empty (rowTitle ""): not findable there
};

struct Section {
    QString id;
    const char* title; // Chinese, translated
    QString page; // the settings window's page, by its id (SettingsWindow.qml's pages)

    QString titleText() const; // translated
};

const std::vector<Section>& sections();
const Section* sectionOf(const QString& id);
// The settings window's pages that are no section (nothing on them is an
// option here): `id` is the page's own, and its title is translated as a
// section's is.
const std::vector<Section>& otherPages();
const std::vector<Entry>& catalog();
// The entry for a key (any case), hidden ones too; null for a key that is none.
const Entry* find(const QString& key);
// Whether the search lists the entry.
inline bool visible(const Entry& e) noexcept { return !e.hidden; }

// The settings window's pages and options as places of Win顺's own (GitHub
// #601; SystemCatalog::setOwnPlaces), for the search box to find and open:
// every section and other page ("<settings> › 常规", command
// "winshun:settings/general") and every visible option that has a row
// ("快捷键", its page as its origin: "<settings> › 常规"; command
// "winshun:settings/option/Launcher/Hotkey"), named in Win顺's language and
// found by the Chinese name in any, always with a word for settings.
// `settings`: what the settings are called ("Win顺 设置", translated).
// `webInstalled` (webplugin::installed): without the web plugin its section
// and options are left out, as their rows are not there to open.
PlaceList settingsPlaces(const QString& settings, const QString& icon, bool webInstalled);

} // namespace ws::aisettings
