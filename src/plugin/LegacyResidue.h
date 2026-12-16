#pragma once

// What an older Win顺 left behind (lean B7.1/B7.2), found and removed
// from the settings page: removed official plugins in the bundled
// folder, a user copy shadowed by the bundled one, and the old ws/MCP
// programs. Enumeration reads the folders directly (the catalog does
// not load bundled residue, so it cannot list it); every removal
// re-validates its path before the safe deletion of SafeRemove.h --
// the folder must be where it claims to be, and a non-link residue's
// manifest, when it can be read, must name the same id. A link's
// manifest is never read through it.

#include <QList>
#include <QString>

namespace ws::plugin::legacy {

// A removed official plugin's folder in the bundled folder.
struct BundledResidue {
    QString id; // the folder's name, one of kRemovedOfficialPlugins
    QString dir; // native, absolute
    QString state; // said for the user: link, manifest broken, id mismatch...
    bool link = false;
    QString linkTarget;
    QString name; // the manifest's, when it could be read
    QString version;
    bool deletable = true; // false: what is there is not proven residue
};
QList<BundledResidue> bundledResidues(const QString& bundledDir);
// Why it could not be removed, or empty. The path is re-checked to be
// `bundledDir`/<a removed id>; a link goes as a link alone.
QString removeBundledResidue(const QString& bundledDir, const QString& id);

// The user's own copy of a plugin the bundled copy shadows (the bundled
// one is the same version or newer, so it is the one that runs).
struct ShadowedCopy {
    bool present = false;
    bool link = false;
    QString linkTarget;
    QString version; // the user copy's, when its manifest could be read
    QString state;
};
ShadowedCopy shadowedUserCopy(const QString& userDir, const QString& id);
// Removes the user copy alone: not the bundled one that runs, and not
// the plugin's settings, passwords or data. Why not, or empty.
QString removeShadowedUserCopy(const QString& userDir, const QString& id);

// The old command line and MCP server beside WinShun.exe.
struct LegacyFile {
    QString path; // native, absolute
    QString name; // bin\ws.exe | WinShunMcp.exe
    bool link = false;
    QString linkTarget;
};
QList<LegacyFile> legacyFiles(const QString& appDir);
// `path` must be exactly one of the two known places under `appDir`.
QString removeLegacyFile(const QString& appDir, const QString& path);

} // namespace ws::plugin::legacy
