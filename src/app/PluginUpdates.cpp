#include "PluginUpdates.h"

#include "Catalog.h"
#include "Host.h"
#include "Settings.h"

#include <QSettings>

using namespace Qt::StringLiterals;

namespace ws {

PluginUpdates::PluginUpdates(plugin::Host* host, Options options, QObject* parent)
    : QObject(parent)
    , m_host(host)
    , m_options(std::move(options))
{
    if (!m_host) {
        m_ownCatalog = std::make_unique<plugin::Catalog>(m_options.userDir, m_options.bundledDir);
        m_ownCatalog->scan();
    }
}

PluginUpdates::~PluginUpdates() = default;

QList<plugin::updates::Applied> PluginUpdates::prepare(const QString& dataDir, const QString& userDir, QStringView appVersion,
    const std::function<std::pair<bool, QStringList>(const QString&)>& switchOf, const QString& bundledDir)
{
    QSettings state(dataDir + u"/update.ini"_s, QSettings::IniFormat);
    return plugin::updates::prepare(dataDir + u"/plugin-updates"_s, userDir, state, appVersion, switchOf, bundledDir);
}

plugin::Catalog& PluginUpdates::catalog() const
{
    return m_host ? m_host->catalog() : *m_ownCatalog;
}

void PluginUpdates::setPolicy(bool developerMode, const QList<PluginConfig>& plugins)
{
    QHash<QString, std::pair<bool, QStringList>> switches;
    for (const PluginConfig& c : plugins)
        switches.insert(c.id, {c.enabled, c.confirmed});
    // Cards are rebuilt for this (PluginSettings::rebuild): only when it says
    // something else than it did, not on every save that comes along.
    if (m_developerMode == developerMode && m_switches == switches)
        return;
    m_developerMode = developerMode;
    m_switches = std::move(switches);
    emit changed();
}

bool PluginUpdates::claim(const QString& id)
{
    if (m_claims.contains(id))
        return false;
    m_claims.insert(id);
    return true;
}

void PluginUpdates::release(const QString& id)
{
    m_claims.remove(id);
}

bool PluginUpdates::claimed(const QString& id) const
{
    return m_claims.contains(id);
}

} // namespace ws
