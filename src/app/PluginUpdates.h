#pragma once

// The plugins the user has installed, as the plugin updates design (§4.2)
// sees them. Upstream fetches the library's signed list, judges each plugin
// against it and keeps a newer version aside until it can be put in place;
// this branch has no library and fetches nothing (2026-12-14). What is left
// is the recovery at start (prepare -- what an earlier run kept aside, and
// what an interrupted swap left), the claim an install holds while it
// changes a plugin, and what a diagnostics export says.

#include "Gallery.h"
#include "Updates.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <functional>
#include <memory>
#include <utility>

namespace ws::plugin {
class Catalog;
class Host;
}

namespace ws {

struct PluginConfig;

class PluginUpdates : public QObject {
    Q_OBJECT

public:
    struct Options {
        QString dataDir, userDir, bundledDir;
        QString source; // what upstream would fetch the list from; nothing does here
    };
    // `host` may be null (tests): the catalog is then read here.
    PluginUpdates(plugin::Host* host, Options options, QObject* parent = nullptr);
    ~PluginUpdates() override;

    static QString defaultSource(); // WINSHUN_PLUGIN_INDEX, or the published list
    // At start, before the Host is made (GUI thread): see plugin::updates::prepare.
    static QList<plugin::updates::Applied> prepare(const QString& dataDir, const QString& userDir, QStringView appVersion,
        const std::function<std::pair<bool, QStringList>(const QString&)>& switchOf);

    void setPolicy(bool developerMode, const QList<PluginConfig>& plugins); // which are on, and what they were allowed

    QString stagedVersion(const QString& id) const; // nothing is kept aside here: always empty
    bool claim(const QString& id); // false: someone else is changing this plugin
    void release(const QString& id);
    bool claimed(const QString& id) const;
    void forget(const QString& id); // after an uninstall or a manual install
    void dismiss(const QString& id, const QString& version); // the user said no to this version

    // For a diagnostics export: no list is held and nothing is judged, so
    // only the switch, developer mode and each plugin of the user's with the
    // version installed. Ids and versions only.
    QJsonObject facts() const;

signals:
    void changed(); // what a card shows

private:
    plugin::Catalog& catalog() const;

    plugin::Host* m_host;
    Options m_options;
    std::unique_ptr<plugin::Catalog> m_ownCatalog; // without a host
    bool m_developerMode = false;
    QHash<QString, std::pair<bool, QStringList>> m_switches; // id -> enabled, confirmed
    QSet<QString> m_claims;
};

} // namespace ws
