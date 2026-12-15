#pragma once

#include "Catalog.h"
#include "WebSearchConfig.h"

namespace ws::webplugin {

// The one definition of the web plugin being there (B5.1): a user-installed
// winshun.web whose manifest declares the webSearch capability. A bundled
// copy does not count (the lean build ships none; a leftover bundled folder
// is not a local install), and being switched off does not undo it: its
// settings card is where it is switched on.
inline bool installed(const plugin::Catalog& catalog)
{
    const auto* entry = catalog.find(kId.toString());
    return entry && entry->source == plugin::Entry::Source::User && entry->manifest && entry->manifest->webSearch;
}

// Installed and switched on, rather than an INI switch alone: a missing,
// broken, disabled or bundled-only copy cannot leave phantom web rows.
inline bool available(const plugin::Catalog& catalog)
{
    return installed(catalog) && catalog.enabled(kId.toString());
}

} // namespace ws::webplugin
