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

enum class Type { Bool, Choice, Int, Number, Text, Hotkey, List, WebShortcuts };
enum class Access {
    Hidden, // no row the search finds (a key kept so the table stays complete)
    ReadOnly,
    Writable,
    AlwaysAsk,
};
// How a change would have widened what AI could see; kept as table data.

enum class Widens {
    No,
    Shrink, // a list of what is kept out: taking items out widens
    TurnOn, // a switch: turning it on widens
    Grow, // a list of what is let in: putting items in widens
    More, // a choice ordered broadest-first: picking an earlier choice widens
};
// What the user still has to do before the change shows.
enum class Effect { Now, ExplorerRestart, AppRestart };
// What the items of a list are, and so how one is written and kept.
// LocalFolders: folders on this PC's disks, no network paths (网络共享 has those).
enum class ListKind { Programs, Extensions, ContentExtensions, Names, FileNames, Folders, LocalFolders, RowActions };

struct Choice {
    QString value; // as kept in the file
    QString meaning; // English
    const char* label; // Chinese, translated for the user ("AiSettings")
};

struct Entry {
    QString key; // the file's own "Section/Key"; "Launcher/Autostart" is no key of the file
    const char* title = nullptr; // what the settings page calls it (Chinese, translated for the user: "AiSettings")
    const char* rowTitle = nullptr; // ... where it differs from the settings page's row, for finding it there
    QString section; // see sections()
    int tab = -1; // of its page, for opening the page there
    QString about; // English: what it does
    Type type = Type::Bool;
    Access access = Access::Writable;
    Effect effect = Effect::Now;

    std::vector<Choice> choices; // Choice
    double min = 0; // Int and Number: the range load() takes as it is
    double max = 0;
    const char* zeroLabel = nullptr; // Int: 0 is allowed too, shown as this (translated)
    QString zeroMeaning;
    const char* allLabel = nullptr; // Int: -1 is allowed too, shown as this (translated)
    QString allMeaning;
    ListKind list = ListKind::Names; // List
    Widens widens = Widens::No;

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
inline bool visible(const Entry& e) noexcept { return e.access != Access::Hidden; }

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
