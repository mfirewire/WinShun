#pragma once

// Two helpers of the plugin cards that outlived the plugin library
// (插件库, removed in the lean branch): where a plugin's problems are
// reported, and whether a plugin fits what was typed to filter the
// installed ones.

#include <QString>

namespace ws::plugin::gallery {

// Where a problem with a plugin is reported: to its author, not to Win顺.
// The issues of `repo` ("owner/name" on GitHub); else of the GitHub
// repository `homepage` (its manifest's) is in; else `homepage` itself
// when it is an address of the web. The old library's own repository
// holds Win顺's plugins (their homepage is Win顺's own) and a few older
// plugins of others: its issues only when nothing else says where.
// Empty: nowhere known.
QString issuesAddress(const QString& repo, const QString& homepage);
// Whether a plugin fits what was typed to filter a list of them (the
// installed ones'): every word typed, parted by spaces, case aside, is
// somewhere in `words`, the lower-cased text the plugin is found by.
// Nothing typed fits them all.
bool fitsFilter(const QString& words, const QString& filter);

} // namespace ws::plugin::gallery
