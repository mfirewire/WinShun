#pragma once

// The official plugins the lean build removed (AGENTS.md's exclusion
// list), by id. A copy of one of these left in the bundled folder by an
// older Win顺 (an overlay unzip does not delete it) is not loaded and
// is offered for deletion on the settings page; the same id in the
// user's own plugins folder is a local install and loads as usual.
// winshun.sync and winshun.go are not in the list: they are treated as
// local installs wherever they are. The settings-sync denylist and the
// staged-update filter read the same list, so it lives in wscore where
// the catalog, the app and the tests all see one copy.

#include <QStringView>

#include <algorithm>

namespace ws {

inline constexpr const char16_t* kRemovedOfficialPlugins[] {
    u"winshun.bookmarks", u"winshun.break", u"winshun.cloudbackup", u"winshun.devtools", u"winshun.expander",
    u"winshun.explorer-tabs", u"winshun.gestures", u"winshun.kill", u"winshun.localmodel", u"winshun.modelview",
    u"winshun.ocr-search", u"winshun.semantic", u"winshun.topmost", u"winshun.translate", u"winshun.web",
    u"winshun.switches",
};

inline bool removedOfficialPluginId(QStringView id) noexcept
{
    return std::ranges::any_of(kRemovedOfficialPlugins,
        [&](const char16_t* name) { return id.compare(QStringView(name), Qt::CaseInsensitive) == 0; });
}

} // namespace ws
