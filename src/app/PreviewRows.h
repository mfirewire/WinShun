#pragma once

#include <QAbstractListModel>
#include <QList>
#include <QString>

namespace ws {

// The rows of a text file's tree or timeline preview (RowsProtocol.h;
// FilePreview, PreviewBody.qml): a .json/.jsonc/.yaml/.yml tree, a
// container's rows folded away by a click on it, or a subtitle's timed
// entries (no containers, every row shown). Every row is held; the list
// shows the ones no closed container hides. A container opens or closes
// by inserting or removing its rows, so the list does not jump.
class PreviewRows : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        KeyRole = Qt::UserRole + 1, // a tree row's key, a subtitle's time
        TextRole, // a scalar's preview, a subtitle's words; a container's: empty
        LevelRole, // tree nesting, 0 at the root
        ChildrenRole, // direct children
        ContainerRole, // 0 scalar, 1 object, 2 array (rowsproto::Value)
        OpenRole,
    };

    struct Row {
        QString key;
        QString text;
        int level = 0;
        int children = 0;
        int container = 0;
        int end = 0; // a container: the rows in it are the next ones, up to this index (exclusive)
    };

    explicit PreviewRows(QObject* parent = nullptr)
        : QAbstractListModel(parent)
    {
    }

    // The rows, with the containers above `openDepth` (Row::level below
    // it) open: the tree's first two levels, a subtitle's all.
    void reset(QList<Row> rows, int openDepth);
    void clear();
    // The row at `visible` of the list, a container: closed if it was open, open if it was closed.
    Q_INVOKABLE void toggle(int visible);
    int total() const { return static_cast<int>(m_rows.size()); }
    // The rows shown, whole (Ctrl+A): key and text a line, a container's
    // text its shown "{ n }" / "[ n ]", a subtitle's its time and words.
    // Folded-away rows are not in it, as they are not on the screen; no
    // level indent (the key already says where a row sits).
    QString allVisibleText() const;

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_visible.size());
    }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

private:
    QList<int> shownUnder(int index) const;

    QList<Row> m_rows;
    QList<bool> m_open; // by row: a container shown open
    QList<int> m_visible; // the list: indices of m_rows
};

} // namespace ws
