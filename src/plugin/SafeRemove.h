#pragma once

// Deleting a folder tree without ever following a link inside it (lean
// B7.3): QDir::removeRecursively walks through junctions and directory
// symlinks and deletes what they point to, so every plugin-folder removal
// goes through here instead. The rules, in order:
//  - a top-level link is removed as a link alone (never its target, and
//    its manifest is not read through it);
//  - anything else is first renamed to a `.winshun-remove-<uuid>` holder
//    beside it -- if the rename fails (a program still holds its files)
//    the folder stays whole and the error says so, nothing half-deleted;
//  - inside the holder, the tree is scanned iteratively (hidden and
//    system entries included), never descending into a link; every link
//    found is removed as a link alone, re-checked just before;
//  - a name-surrogate reparse point of a kind not known here, or a link
//    that will not go, stops the deletion with the holder kept and named
//    in the error (sweepHolders retries it at the next start);
//  - only with no links left does removeRecursively take the holder.
// What counts as a link is Crawler::isDirectoryLink's reading: a
// name-surrogate reparse tag. Cloud placeholders and other non-surrogate
// reparse points are ordinary entries and do not block deletion.

#include <QString>

namespace ws::plugin::saferemove {

struct LinkInfo {
    bool link = false; // a junction or a symbolic link (name-surrogate)
    bool unknownSurrogate = false; // name-surrogate, but neither of those
    bool directory = false; // the link itself is a directory entry
    QString target; // where it points (native separators), empty if unread
};
LinkInfo linkInfo(const QString& path);

// Removes `path` (a folder, a file, or a link) as above. Empty on
// success -- including when there was nothing there -- else why, with
// what is left kept whole (the folder, or the holder it was renamed to).
QString removeTree(const QString& path);

// The `.winshun-remove-*` holders an earlier removal left in `parentDir`
// (a file was held open then): each removed again, failures kept for the
// next start. Missing or empty `parentDir` is nothing to do.
void sweepHolders(const QString& parentDir);

} // namespace ws::plugin::saferemove
