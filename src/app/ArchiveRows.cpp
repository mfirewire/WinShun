#include "ArchiveRows.h"

#include <QByteArray>
#include <QHash>
#include <QStringList>
#include <QVariant>

#include <algorithm>

namespace ws {

void ArchiveRows::reset(QList<Row> rows, int openDepth)
{
    beginResetModel();
    m_rows = std::move(rows);
    m_open.assign(m_rows.size(), false);
    for (qsizetype i = 0; i < m_rows.size(); ++i)
        m_open[i] = m_rows[i].folder && m_rows[i].depth < openDepth;
    m_visible.clear();
    for (int i = 0; i < m_rows.size();) {
        m_visible.append(i);
        i = m_rows[i].folder && !m_open[i] ? std::max(m_rows[i].end, i + 1) : i + 1;
    }
    endResetModel();
}

void ArchiveRows::restore(Snapshot snapshot)
{
    beginResetModel();
    m_rows = std::move(snapshot.rows);
    m_open = std::move(snapshot.open);
    m_visible = std::move(snapshot.visible);
    endResetModel();
}

void ArchiveRows::clear()
{
    if (m_rows.isEmpty())
        return;
    beginResetModel();
    m_rows.clear();
    m_open.clear();
    m_visible.clear();
    endResetModel();
}

QList<int> ArchiveRows::shownUnder(int index) const
{
    QList<int> shown;
    const int end = std::min<int>(m_rows[index].end, static_cast<int>(m_rows.size()));
    for (int i = index + 1; i < end;) {
        shown.append(i);
        i = m_rows[i].folder && !m_open[i] ? std::max(m_rows[i].end, i + 1) : i + 1;
    }
    return shown;
}

void ArchiveRows::toggle(int visible)
{
    if (visible < 0 || visible >= m_visible.size())
        return;
    const int index = m_visible[visible];
    if (!m_rows[index].folder)
        return;
    const QModelIndex at = createIndex(visible, 0);
    if (m_open[index]) {
        // What it shows now is the rows after it that are under it.
        const int end = m_rows[index].end;
        int count = 0;
        while (visible + 1 + count < m_visible.size() && m_visible[visible + 1 + count] < end)
            ++count;
        if (count > 0) {
            beginRemoveRows({}, visible + 1, visible + count);
            m_visible.remove(visible + 1, count);
            m_open[index] = false;
            endRemoveRows();
        } else {
            m_open[index] = false;
        }
    } else {
        const QList<int> shown = shownUnder(index);
        if (!shown.isEmpty()) {
            beginInsertRows({}, visible + 1, visible + static_cast<int>(shown.size()));
            for (qsizetype i = 0; i < shown.size(); ++i)
                m_visible.insert(visible + 1 + i, shown[i]);
            m_open[index] = true;
            endInsertRows();
        } else {
            m_open[index] = true;
        }
    }
    emit dataChanged(at, at, {OpenRole});
}

QVariant ArchiveRows::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_visible.size())
        return {};
    const int i = m_visible[index.row()];
    const Row& row = m_rows[i];
    switch (role) {
    case NameRole: return row.name;
    case DepthRole: return row.depth;
    case FolderRole: return row.folder;
    case OpenRole: return row.folder && m_open[i];
    case SizeRole: return row.size;
    case ItemsRole: return row.items;
    case LockedRole: return row.locked;
    case MoreRole: return row.more;
    case MemberRole: return row.member;
    default: return {};
    }
}

QHash<int, QByteArray> ArchiveRows::roleNames() const
{
    return {{NameRole, "name"}, {DepthRole, "depth"}, {FolderRole, "folder"}, {OpenRole, "open"}, {SizeRole, "size"},
        {ItemsRole, "items"}, {LockedRole, "locked"}, {MoreRole, "more"}, {MemberRole, "member"}};
}

QString ArchiveRows::allVisibleText() const
{
    QStringList lines;
    lines.reserve(m_visible.size());
    for (const int i : m_visible) {
        const Row& row = m_rows[i];
        // The delegate's indent (16 a level, capped at 12) at two spaces
        // a level, then the name; what its right side shows follows a
        // tab -- a folder's count and size (either alone when that is
        // all it shows), a file's size. A "more" row is its name alone.
        QString line = QString(std::min(row.depth, 12) * 2, u' ') + row.name;
        if (row.folder && !row.items.isEmpty() && !row.size.isEmpty())
            line += u'\t' + row.items + QStringLiteral("  ·  ") + row.size;
        else if (row.folder && !row.items.isEmpty())
            line += u'\t' + row.items;
        else if (!row.size.isEmpty())
            line += u'\t' + row.size;
        lines.append(line);
    }
    return lines.join(u'\n');
}

} // namespace ws
