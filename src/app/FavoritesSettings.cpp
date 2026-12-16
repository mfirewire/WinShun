#include "FavoritesSettings.h"

#include "AppCatalog.h"
#include "PluginSettings.h"
#include "SettingsEditor.h"
#include "SystemCatalog.h"

#include <QFileInfo>

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace ws {

namespace {

QString kindName(Favorite::Kind kind)
{
    switch (kind) {
    case Favorite::Kind::Folder:
        return u"folder"_s;
    case Favorite::Kind::File:
        return u"file"_s;
    case Favorite::Kind::App:
        return u"app"_s;
    case Favorite::Kind::Place:
        return u"place"_s;
    case Favorite::Kind::Command:
        return u"command"_s;
    case Favorite::Kind::Plugin:
        return u"plugin"_s;
    }
    return {};
}

QString lastName(const QString& path)
{
    const QString name = path.mid(path.lastIndexOf(u'\\') + 1);
    return name.isEmpty() ? path : name;
}

// What a plugin favorite was called when kept: what an emptied name goes back to.
QString keptTitle(const Favorite& f)
{
    const QString title = f.pluginItem.value(u"title"_s).toString().trimmed();
    return title.isEmpty() ? f.name : title;
}

const PlaceInfo* findPlace(const PlaceList& places, const QString& path)
{
    const QString key = placeKeyOf(path);
    const auto it = std::find_if(places.begin(), places.end(), [&](const PlaceInfo& p) { return p.key == key; });
    return key.isEmpty() || it == places.end() ? nullptr : &*it;
}

} // namespace

FavoritesSettings::FavoritesSettings(SettingsEditor* editor, QObject* parent)
    : QObject(parent)
    , m_editor(editor)
{
}

void FavoritesSettings::setStore(Favorites* favorites)
{
    if (m_store)
        disconnect(m_store, nullptr, this, nullptr);
    m_store = favorites;
    if (favorites)
        connect(favorites, &Favorites::changed, this, &FavoritesSettings::refresh);
    refresh();
}

void FavoritesSettings::setCatalogs(AppCatalog* apps, SystemCatalog* places)
{
    if (m_apps)
        disconnect(m_apps, nullptr, this, nullptr);
    if (m_places)
        disconnect(m_places, nullptr, this, nullptr);
    m_apps = apps;
    m_places = places;
    if (apps)
        connect(apps, &AppCatalog::changed, this, &FavoritesSettings::refresh);
    if (places)
        connect(places, &SystemCatalog::changed, this, &FavoritesSettings::refresh);
    refresh();
}

QString FavoritesSettings::ownName(const Favorite& f) const
{
    if (f.kind == Favorite::Kind::App) {
        if (const auto apps = m_apps ? m_apps->apps() : nullptr; apps) {
            if (const AppInfo* app = findApp(*apps, f.path))
                return app->name;
        }
        if (f.isPortableApp()) {
            const QString stem = QFileInfo(f.path).completeBaseName();
            return stem.isEmpty() ? lastName(f.path) : stem;
        }
    }
    if (f.kind == Favorite::Kind::Place && m_places) {
        if (const auto places = m_places->places(); places) {
            if (const PlaceInfo* place = findPlace(*places, f.path))
                return place->name;
        }
    }
    if (f.kind == Favorite::Kind::Plugin)
        return keptTitle(f);
    return f.isFileOrFolder() ? lastName(f.path) : f.name;
}

void FavoritesSettings::setSelectedGroup(const QString& groupId)
{
    // 未分组 is a filter of its own: it stays chosen even with no groups
    // or nothing ungrouped (the UI greys the choice out then, but does not
    // move the selection). Only a real group that is gone falls back to 全部.
    QString normalized;
    if (groupId == kUngroupedFavoriteFilter)
        normalized = kUngroupedFavoriteFilter.toString();
    else if (m_store && !groupId.isEmpty() && m_store->indexOfGroup(groupId) >= 0)
        normalized = groupId;
    if (normalized == m_selectedGroup)
        return;
    m_selectedGroup = normalized;
    rebuildVisibleItems();
    emit selectedGroupChanged();
}

void FavoritesSettings::rebuildVisibleItems()
{
    QVariantList visible;
    if (m_selectedGroup.isEmpty()) {
        visible = m_items;
    } else {
        visible.reserve(m_items.size());
        const bool ungroupedOnly = m_selectedGroup == kUngroupedFavoriteFilter;
        for (const QVariant& entry : std::as_const(m_items)) {
            const QString g = entry.toMap().value(u"group"_s).toString();
            if (ungroupedOnly ? g.isEmpty() : g == m_selectedGroup)
                visible.append(entry);
        }
    }
    if (visible == m_visibleItems)
        return;
    m_visibleItems = std::move(visible);
    emit visibleItemsChanged();
}

void FavoritesSettings::refresh()
{
    QVariantList items;
    QHash<QString, int> groupCounts;
    int ungroupedCount = 0;
    const FavoriteList storeItems = m_store ? m_store->items() : FavoriteList();
    const FavoriteGroupList storeGroups = m_store ? m_store->groups() : FavoriteGroupList();
    items.reserve(storeItems.size());
    for (qsizetype i = 0; i < storeItems.size(); ++i) {
        const Favorite& f = storeItems[i];
        const QString groupName = favoriteGroupName(storeGroups, f.group);
        const QString validGroup = groupName.isEmpty() ? QString() : f.group;
        if (validGroup.isEmpty())
            ++ungroupedCount;
        else
            ++groupCounts[validGroup];
        items.append(QVariantMap {
            {u"name"_s, f.name},
            {u"ownName"_s, ownName(f)},
            {u"keyword"_s, f.keyword},
            {u"kind"_s, kindName(f.kind)},
            {u"group"_s, validGroup},
            {u"groupName"_s, groupName},
            {u"storeIndex"_s, static_cast<int>(i)},
            {u"path"_s, f.path}, // the identity save() checks against
        });
    }
    QVariantList groups;
    groups.reserve(storeGroups.size());
    for (const FavoriteGroup& g : storeGroups) {
        groups.append(QVariantMap {
            {u"id"_s, g.id},
            {u"name"_s, g.name},
            {u"count"_s, groupCounts.value(g.id, 0)},
        });
    }
    QString nextSelected = m_selectedGroup;
    if (!nextSelected.isEmpty() && nextSelected != kUngroupedFavoriteFilter
        && indexOfFavoriteGroup(storeGroups, nextSelected) < 0)
        nextSelected.clear(); // its group is gone; 未分组 stays (see setSelectedGroup)
    const bool itemsDiff = items != m_items || ungroupedCount != m_ungroupedCount;
    const bool groupsDiff = groups != m_groups;
    const bool selectedDiff = nextSelected != m_selectedGroup;
    m_items = std::move(items);
    m_ungroupedCount = ungroupedCount;
    m_groups = std::move(groups);
    m_selectedGroup = std::move(nextSelected);
    rebuildVisibleItems();
    if (groupsDiff)
        emit groupsChanged();
    if (selectedDiff)
        emit selectedGroupChanged();
    if (itemsDiff)
        emit itemsChanged();
}

void FavoritesSettings::setMessage(const QString& message)
{
    if (message == m_message)
        return;
    m_message = message;
    emit messageChanged();
}

QString FavoritesSettings::keywordOwner(const QString& keyword) const
{
    if (!m_store)
        return {};
    const qsizetype i = typedFavoriteKeyword(m_store->items(), keyword);
    return i < 0 ? QString() : m_store->items()[i].name;
}

QString FavoritesSettings::validateKeyword(int index, const QString& word) const
{
    if (!word.isEmpty()) {
        if (!isValidFavoriteKeyword(word))
            return tr("关键词里不能有空格、引号、斜杠或冒号");
        for (qsizetype i = 0; i < m_store->items().size(); ++i) {
            const Favorite& other = m_store->items()[i];
            if (i != index && other.keyword.compare(word, Qt::CaseInsensitive) == 0)
                return tr("关键词“%1”已经给了“%2”").arg(other.keyword, other.name);
        }
        // Only an installed web plugin reserves its keywords: without it
        // the web rows never run, so its leftover config holds nothing.
        static const WebShortcuts noWeb;
        const WebShortcuts& webInUse = m_editor->plugins()->webInstalled()
            ? m_editor->m_settings.webShortcutsInUse()
            : noWeb;
        for (const WebShortcut& web : webInUse) {
            if (web.keyword.compare(word, Qt::CaseInsensitive) == 0)
                return tr("关键词“%1”已经给了网页搜索“%2”").arg(web.keyword, web.name);
        }
        if (const QString taken = m_editor->captureKeywordTaken(word); !taken.isEmpty())
            return taken;
    }
    return {};
}

QString FavoritesSettings::validateGroupName(const QString& name, const QString& ignoreId) const
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return tr("请填写分组名称");
    if (trimmed.size() > kMaxFavoriteGroupName)
        return tr("分组名称最多 %1 个字").arg(kMaxFavoriteGroupName);
    if (!isValidFavoriteGroupName(trimmed))
        return tr("分组名称里不能有换行或控制字符");
    if (m_store) {
        const qsizetype existing = m_store->indexOfGroupName(trimmed);
        if (existing >= 0 && m_store->groups()[existing].id != ignoreId)
            return tr("已经有“%1”这个分组了").arg(m_store->groups()[existing].name);
    }
    return {};
}

QString FavoritesSettings::createGroup(const QString& name, bool select)
{
    if (!m_store)
        return tr("收藏夹还没准备好");
    if (m_store->groups().size() >= kMaxFavoriteGroups)
        return tr("最多建 %1 个分组").arg(kMaxFavoriteGroups);
    if (const QString error = validateGroupName(name); !error.isEmpty())
        return error;
    const QString id = m_store->addGroup(name.trimmed());
    if (id.isEmpty())
        return tr("创建分组失败");
    if (select)
        setSelectedGroup(id);
    setMessage(tr("已新建分组“%1”").arg(name.trimmed()));
    return {};
}

QString FavoritesSettings::renameGroup(const QString& groupId, const QString& name)
{
    if (!m_store || m_store->indexOfGroup(groupId) < 0)
        return tr("这个分组已经不在了");
    if (const QString error = validateGroupName(name, groupId); !error.isEmpty())
        return error;
    const QString trimmed = name.trimmed();
    if (m_store->groupName(groupId) == trimmed)
        return {};
    if (!m_store->renameGroup(groupId, trimmed))
        return tr("重命名分组失败");
    setMessage(tr("分组已改名为“%1”").arg(trimmed));
    return {};
}

bool FavoritesSettings::setItemGroup(int index, const QString& groupId)
{
    if (!m_store)
        return false;
    return m_store->setItemGroupAt(index, groupId);
}

QString FavoritesSettings::remove(int index, const QString& expectedPath)
{
    if (!m_store || index < 0 || index >= m_store->items().size())
        return tr("这一项已经不在了");
    if (!expectedPath.isEmpty() && m_store->items()[index].path != expectedPath)
        return tr("这一项已经变了，关掉重新打开再改");
    // Favorites::remove saves and emits changed(); refresh() follows it,
    // so the list, keyword and group counts are as the store now is.
    if (!m_store->remove(m_store->items()[index].path))
        return tr("这一项已经不在了");
    return {};
}

QString FavoritesSettings::save(int index, const QString& name, const QString& keyword, const QVariant& group,
    const QString& expectedPath)
{
    if (!m_store || index < 0 || index >= m_store->items().size())
        return tr("这一项已经不在了");
    // The dialog captured storeIndex when it opened; if the favorites
    // changed under it (the launcher, a helper request), that index may
    // now be another favorite. Its path is its identity: refuse rather
    // than rename the wrong one.
    if (!expectedPath.isEmpty() && m_store->items()[index].path != expectedPath)
        return tr("这一项已经变了，关掉重新打开再改");
    Favorite f = m_store->items()[index];
    const QString word = keyword.trimmed();
    if (const QString error = validateKeyword(index, word); !error.isEmpty())
        return error;
    f.keyword = word;
    f.name = name.trimmed().isEmpty() ? ownName(f) : name.trimmed();
    if (group.isValid() && !group.isNull()) {
        const QString g = group.toString();
        if (!g.isEmpty() && m_store->indexOfGroup(g) < 0)
            return tr("这个分组已经不在了");
        f.group = g;
    }
    m_store->update(index, f);
    return {};
}

} // namespace ws
