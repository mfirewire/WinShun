#pragma once

#include "Favorites.h"

#include <QObject>
#include <QPointer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

namespace ws {

class AppCatalog;
class SettingsEditor;
class SystemCatalog;

// Settings → 收藏管理 (lean Q2, minimal): the favorites (Favorites, the
// app's) as a list to rename, give keywords, put in groups, and remove
// (one at a time, confirmed). Adding, ordering, import/export and the
// rest of the old page are gone; favorites are still added where they
// are found (the launcher, Explorer).
class FavoritesSettings : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the settings editor")
    // {name, ownName, keyword, kind ("folder", "file", "app", "place",
    // "command", "plugin"), group, groupName, storeIndex, path}, in order.
    Q_PROPERTY(QVariantList items READ items NOTIFY itemsChanged FINAL)
    Q_PROPERTY(QVariantList visibleItems READ visibleItems NOTIFY visibleItemsChanged FINAL)
    Q_PROPERTY(QVariantList groups READ groups NOTIFY groupsChanged FINAL) // {id, name, count}
    Q_PROPERTY(QString selectedGroup READ selectedGroup WRITE setSelectedGroup NOTIFY selectedGroupChanged FINAL)
    Q_PROPERTY(int ungroupedCount READ ungroupedCount NOTIFY itemsChanged FINAL)
    Q_PROPERTY(int maxGroups READ maxGroups CONSTANT FINAL)
    Q_PROPERTY(QString ungroupedKey READ ungroupedKey CONSTANT FINAL)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged FINAL) // what came of the last group change

public:
    explicit FavoritesSettings(SettingsEditor* editor, QObject* parent = nullptr);

    void setStore(Favorites* favorites); // the app's; outlives the settings window
    void setCatalogs(AppCatalog* apps, SystemCatalog* places); // the apps' and places' own names

    QVariantList items() const { return m_items; }
    QVariantList visibleItems() const { return m_visibleItems; }
    QVariantList groups() const { return m_groups; }
    QString selectedGroup() const { return m_selectedGroup; }
    void setSelectedGroup(const QString& groupId);
    int ungroupedCount() const { return m_ungroupedCount; }
    int maxGroups() const noexcept { return static_cast<int>(kMaxFavoriteGroups); }
    QString ungroupedKey() const { return kUngroupedFavoriteFilter.toString(); }
    QString message() const { return m_message; }

    // The favorite's name and keyword: why they cannot be saved, or empty
    // once they are. An empty name: its own (the file's, the app's).
    // Pass a string in `group` to update its group id ("" for ungrouped); omit
    // or pass invalid QVariant to keep its current group.
    // `expectedPath`: the favorite's path as the dialog saw it; a mismatch
    // (the list changed under the dialog) refuses the save.
    Q_INVOKABLE QString save(int index, const QString& name, const QString& keyword, const QVariant& group = {},
        const QString& expectedPath = {});
    Q_INVOKABLE QString createGroup(const QString& name, bool select = true); // empty on success, else error message
    Q_INVOKABLE QString renameGroup(const QString& groupId, const QString& name); // empty on success, else error
    Q_INVOKABLE bool setItemGroup(int index, const QString& groupId);
    // Remove the favorite at `index`; `expectedPath` as save()'s identity
    // check. Empty on success, else why not.
    Q_INVOKABLE QString remove(int index, const QString& expectedPath = {});
    Q_INVOKABLE void clearMessage() { setMessage({}); }

    // The favorite whose keyword this is (its name), or empty: for the web
    // shortcuts, which may not take it.
    QString keywordOwner(const QString& keyword) const;

signals:
    void itemsChanged();
    void visibleItemsChanged();
    void groupsChanged();
    void selectedGroupChanged();
    void messageChanged();

private:
    QString validateKeyword(int index, const QString& word) const;
    QString validateGroupName(const QString& name, const QString& ignoreId = {}) const;
    void refresh(); // m_items, m_groups and m_visibleItems from the store as it is
    void rebuildVisibleItems();
    void setMessage(const QString& message);
    QString ownName(const Favorite& favorite) const; // the file's or folder's, the app's, the place's

    SettingsEditor* m_editor;
    QPointer<Favorites> m_store;
    AppCatalog* m_apps = nullptr;
    SystemCatalog* m_places = nullptr;
    QVariantList m_items;
    QVariantList m_visibleItems;
    QVariantList m_groups;
    QString m_selectedGroup;
    int m_ungroupedCount = 0;
    QString m_message;
};

} // namespace ws
