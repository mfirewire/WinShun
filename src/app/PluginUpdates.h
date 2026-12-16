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
#include <utility>

namespace ws {

struct PluginConfig;

class PluginUpdates : public QObject {
    Q_OBJECT

public:
    explicit PluginUpdates(QObject* parent = nullptr);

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
    // The last policy setPolicy was told: changed() fires only when it
    // actually differs, so these are the comparison state, not orphans.
    bool m_developerMode = false;
    QHash<QString, std::pair<bool, QStringList>> m_switches; // id -> enabled, confirmed
    QSet<QString> m_claims;
};

} // namespace ws
