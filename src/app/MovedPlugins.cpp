#include "MovedPlugins.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>

using namespace Qt::StringLiterals;

namespace ws::moved {

QString name(QStringView id)
{
    if (id == kCapture)
        return QCoreApplication::translate("MovedPlugins", "截图与录屏");
    if (id == u"winshun.localsend")
        return QCoreApplication::translate("MovedPlugins", "局域网传输");
    return id.toString();
}

QStringList capturePermissions()
{
    return {u"ui"_s, u"clipboard:read"_s, u"clipboard:write"_s, u"files:write"_s, u"winshun:open"_s};
}

bool moveCaptureSettings(const QString& settingsFile, const QString& dataRoot)
{
    QSettings from(settingsFile, QSettings::IniFormat);
    from.beginGroup(u"Capture"_s);
    if (!from.value(u"Enabled"_s).toBool())
        return false;
    const QString folder = QDir(dataRoot).filePath(kCapture.toString() + u".data"_s);
    const QString file = QDir(folder).filePath(u"capture.ini"_s);
    const QStringList keys = from.childKeys();
    if (!QFileInfo::exists(file)) {
        if (!QDir().mkpath(folder))
            return false;
        QSettings to(file, QSettings::IniFormat);
        for (const QString& key : keys) {
            if (key != u"Enabled" && key != u"Keyword") // the switch is the plugin's now; the keyword stays Win顺's
                to.setValue(u"Capture/"_s + key, from.value(key));
        }
        to.sync();
        if (to.status() != QSettings::NoError)
            return false;
    }
    for (const QString& key : keys) {
        if (key != u"Keyword" && key != u"PrintScreenBefore")
            from.remove(key);
    }
    from.endGroup();
    // Publish the plugin's enabled state in the same atomic INI update as
    // removing the old switch. An interrupted start can then retry recovery.
    from.setValue(u"Plugin.winshun.capture/Enabled"_s, true);
    from.setValue(u"Plugin.winshun.capture/Confirmed"_s, capturePermissions());
    from.sync();
    return from.status() == QSettings::NoError;
}

} // namespace ws::moved
