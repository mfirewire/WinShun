#pragma once

// The plugins the user has installed, as the plugin updates design (§4.2)
// sees them. Upstream fetches the library's signed list, judges each plugin
// against it and keeps a newer version aside until it can be put in place;
// this branch has no library and fetches nothing (2026-12-14). What is left
// is the recovery at start (prepare -- what an earlier run kept aside, and
// what an interrupted swap left) and the claim an install holds while it
// changes a plugin.

#include "Updates.h"

#include <QHash>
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
    };
    // `host` may be null (tests): the catalog is then read here.
    PluginUpdates(plugin::Host* host, Options options, QObject* parent = nullptr);
    ~PluginUpdates() override;

    // At start, before the Host is made (GUI thread): see plugin::updates::prepare.
    static QList<plugin::updates::Applied> prepare(const QString& dataDir, const QString& userDir, QStringView appVersion,
        const std::function<std::pair<bool, QStringList>(const QString&)>& switchOf, const QString& bundledDir = {});

    void setPolicy(bool developerMode, const QList<PluginConfig>& plugins); // which are on, and what they were allowed

    bool claim(const QString& id); // false: someone else is changing this plugin
    void release(const QString& id);
    bool claimed(const QString& id) const;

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
