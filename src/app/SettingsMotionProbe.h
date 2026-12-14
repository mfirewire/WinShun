#pragma once

#include <QStringList>

class QDir;
namespace ws { class App; }

namespace ws::preview {
// --probe-runtime <folder> --settings-motion-check [--scale 1.5 --renderer d3d11]:
// how smoothly the settings window switches tabs and pages and scrolls. See the .cpp.
bool checkSettingsMotion(App& app, const QStringList& args, const QDir& output);
}
