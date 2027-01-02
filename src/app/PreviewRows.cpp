#include "PreviewRows.h"

#include <QByteArray>
#include <QHash>
#include <QStringList>
#include <QVariant>

#include <algorithm>

namespace ws {

void PreviewRows::reset(QList<Row> rows, int openDepth)
{
    beginResetModel();
    m_rows = std::move(rows);
    m_open.assign(m_rows.size(), false);
    for (qsizetype i = 0; i < m_rows.size(); ++i)
        m_open[i] = m_rows[i].container != 0 && m_rows[i].level < openDepth;
    m_visible.clear();
    for (int i = 0; i < m_rows.size();) {
        m_visible.append(i);
        i = m_rows[i].container != 0 && !m_open[i] ? std::max(m_rows[i].end, i + 1) : i + 1;
    }
    endResetModel();
}

void PreviewRows::clear()
{
    if (m_rows.isEmpty())
        return;
    beginResetModel();
    m_rows.clear();
    m_open.clear();
    m_visible.clear();
    endResetModel();
}

QList<int> PreviewRows::shownUnder(int index) const
{
    QList<int> shown;
    const int end = std::min<int>(m_rows[index].end, static_cast<int>(m_rows.size()));
    for (int i = index + 1; i < end;) {
        shown.append(i);
        i = m_rows[i].container != 0 && !m_open[i] ? std::max(m_rows[i].end, i + 1) : i + 1;
    }
    return shown;
}

void PreviewRows::toggle(int visible)
{
    if (visible < 0 || visible >= m_visible.size())
        return;
    const int index = m_visible[visible];
    if (m_rows[index].container == 0)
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

QVariant PreviewRows::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_visible.size())
        return {};
    const int i = m_visible[index.row()];
    const Row& row = m_rows[i];
    switch (role) {
    case KeyRole: return row.key;
    case TextRole: return row.text;
    case LevelRole: return row.level;
    case ChildrenRole: return row.children;
    case ContainerRole: return row.container;
    case OpenRole: return row.container != 0 && m_open[i];
    default: return {};
    }
}

QHash<int, QByteArray> PreviewRows::roleNames() const
{
    return {{KeyRole, "key"}, {TextRole, "text"}, {LevelRole, "level"}, {ChildrenRole, "children"},
        {ContainerRole, "container"}, {OpenRole, "open"}};
}

QString PreviewRows::allVisibleText() const
{
    QStringList lines;
    lines.reserve(m_visible.size());
    for (const int i : m_visible) {
        const Row& row = m_rows[i];
        // A container's words are the delegate's: "{ n }" / "[ n ]" (its
        // own text is empty); a scalar's are its whole text, not elided.
        const QString text = row.container != 0
            ? (row.container == 1 ? QStringLiteral("{ ") : QStringLiteral("[ "))
                + QString::number(row.children) + (row.container == 1 ? QStringLiteral(" }") : QStringLiteral(" ]"))
            : row.text;
        lines.append(row.key + u'\t' + text);
    }
    return lines.join(u'\n');
}

} // namespace ws
