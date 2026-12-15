#pragma once

// What the settings window's winshun://settings/<page> links and the
// settings search read of Win顺's settings. One table, default-deny: a
// setting that has no entry here is invisible to AI, and one that is not
// marked writable can be read and not changed. A field added to Settings
// later is therefore out of AI's reach until someone adds its entry.
//
// Nothing here knows the app: what only the app can tell (is Total
// Commander installed, who owns a keyword, is the shortcut one Windows
// accepts) comes in through Env, so the table and its validation run in the
// tests as they are. What a change does to the running app (hotkeys
// registered, Explorer restarted) is App's business (App::applyAiSettings).

#include "Settings.h"
#include "SystemCatalog.h"

#include <QString>
#include <QStringList>

#include <cstddef>
#include <functional>
#include <variant>
#include <vector>

namespace ws::aisettings {

enum class Type { Bool, Choice, Int, Number, Text, Hotkey, List, WebShortcuts };
enum class Access {
    Hidden, // not listed, not changeable; asking for it is as asking for a key that does not exist
    ReadOnly, // listed, not changeable
    Writable,
    AlwaysAsk, // changeable, but the user is asked even when AI may change settings by itself
};
// When a change shows more to AI than before (what it keeps out is let in, a
// recording is switched on), the user is asked even when AI may change
// settings by itself.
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

// The settings as a change works on them: those of Settings, and the one
// that lives elsewhere (autostart, a task in the Task Scheduler).
struct State {
    Settings settings;
    bool autostart = false;

    bool operator==(const State&) const = default;
};

// What only the app knows. Any left empty: no check (the tests').
struct Env {
    std::function<bool(const QString& hotkey)> hotkeyValid; // a shortcut Win顺 can register
    std::function<bool()> isAdministrator;
    std::function<bool()> isElevated; // Win顺 itself runs with administrator rights
    std::function<bool(const QString& manager)> fileManagerAvailable; // installed (explorer, custom: always)
    std::function<QString(const QString& keyword)> keywordOwner; // the favorite that has the keyword; empty: none
    std::function<bool()> screenshotHistory; // the screenshot plugin on: Capture/Keyword is in use
};

struct Choice {
    QString value; // as kept in the file
    QString meaning; // English, for the model
    const char* label; // Chinese, translated for the user ("AiSettings")
};

struct Entry {
    QString key; // the file's own "Section/Key"; "Launcher/Autostart" is no key of the file
    const char* title = nullptr; // what the settings page calls it (Chinese, translated for the user: "AiSettings")
    const char* rowTitle = nullptr; // ... where it differs from the settings page's row, for finding it there
    QString section; // see sections()
    int tab = -1; // of its page, for opening the page there
    QString about; // English, for the model: what it does, when to change it, what to know
    Type type = Type::Bool;
    Access access = Access::Writable;
    Effect effect = Effect::Now;

    std::vector<Choice> choices; // Choice
    double min = 0; // Int and Number: the range load() takes as it is
    double max = 0;
    const char* zeroLabel = nullptr; // Int: 0 is allowed too, shown as this (translated)
    QString zeroMeaning; // ... and as this to the model ("no limit")
    const char* allLabel = nullptr; // Int: -1 is allowed too, shown as this (translated)
    QString allMeaning; // ... and as this to the model ("all directly")
    ListKind list = ListKind::Names; // List
    Widens widens = Widens::No;

    // Where its value is kept: a member of Settings (or of State, for
    // autostart), the one kind it is.
    struct SizeLimit {
        std::size_t kind; // ContentSizeLimits::Kind
    };
    using Field = std::variant<std::monostate, bool Settings::*, bool State::*, QString Settings::*, int Settings::*, SizeLimit,
        QStringList Settings::*, WebShortcuts Settings::*>;
    Field field;
    bool bound() const noexcept { return !std::holds_alternative<std::monostate>(field); }
    bool flag(const State& s) const;
    const QString& text(const State& s) const;
    int integer(const State& s) const;
    double number(const State& s) const;
    const QStringList& items(const State& s) const;
    const WebShortcuts& shortcuts(const State& s) const;
    void setFlag(State& s, bool value) const;
    void setText(State& s, const QString& value) const;
    void setInteger(State& s, int value) const;
    void setNumber(State& s, double value) const;
    void setItems(State& s, const QStringList& value) const;
    void setShortcuts(State& s, const WebShortcuts& value) const;
    // What else the settings window's own setter does with the value, once it
    // really changes.
    std::function<void(State&)> after;
    // More than the type says: an error for `value` (a Choice's or a Text's
    // or a Hotkey's, already normalised), or empty.
    std::function<QString(const State&, const QString& value, const Env&)> check;

    bool writable() const noexcept { return access == Access::Writable || access == Access::AlwaysAsk; }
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
// Whether AI may see the entry at all.
inline bool visible(const Entry& e) noexcept { return e.access != Access::Hidden; }

// The settings window's pages and options as places of Win顺's own (GitHub
// #601; SystemCatalog::setOwnPlaces), for the search box to find and open:
// every section and other page ("<settings> › 常规", command
// "winshun:settings/general") and every visible option that has a row
// ("自动检查更新", its page as its origin: "<settings> › 常规"; command
// "winshun:settings/option/Update/Automatic"), named in Win顺's language and
// found by the Chinese name in any, always with a word for settings.
// `settings`: what the settings are called ("Win顺 设置", translated).
// `webInstalled` (webplugin::installed): without the web plugin its section
// and options are left out, as their rows are not there to open.
PlaceList settingsPlaces(const QString& settings, const QString& icon, bool webInstalled);

} // namespace ws::aisettings
