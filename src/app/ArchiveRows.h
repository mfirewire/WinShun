#pragma once

#include <QAbstractListModel>
#include <QList>
#include <QString>

namespace ws {

// The rows of the preview of an archive (GitHub #739; FilePreview, PreviewBody.qml):
// the tree of what is inside it (ArchiveTree), a folder's rows shown or
// folded away by a click on it. Every row is held; the list shows the ones no
// closed folder hides. A folder opens or closes by inserting or removing its
// rows, so the list does not jump.
class ArchiveRows : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        NameRole = Qt::UserRole + 1,
        DepthRole,
        FolderRole,
        OpenRole,
        SizeRole,
        ItemsRole,
        LockedRole,
        MoreRole,
        MemberRole
    };

    struct Row {
        QString name;
        QString size; // as text ("3.2 MB"); a folder's: all that is in it
        QString items; // a folder: "12 项"
        int depth = 0;
        bool folder = false;
        bool locked = false;
        bool more = false; // not a member: the row that says some are left out (its name)
        int end = 0; // a folder: the rows in it are the next ones, up to this index (exclusive)
        int member = -1; // a file a click opens in the preview: which of the archive's members (FilePreview); -1: none
    };

    explicit ArchiveRows(QObject* parent = nullptr)
        : QAbstractListModel(parent)
    {
    }

    // The rows, with the folders above `openDepth` (Row::depth below it) open.
    void reset(QList<Row> rows, int openDepth);
    void clear();
    // The rows as they stand, folders open or closed as their user left
    // them, and back again: an archive inside the archive is listed in
    // this one's place (FilePreview's frames), and the return is to the
    // list as it was left, not opened afresh by depth.
    struct Snapshot {
        QList<Row> rows;
        QList<bool> open;
        QList<int> visible;
    };
    Snapshot snapshot() const { return {m_rows, m_open, m_visible}; }
    void restore(Snapshot snapshot);
    // The row at `visible` of the list, a folder: closed if it was open, open if it was closed.
    Q_INVOKABLE void toggle(int visible);
    // The rows in all, the ones the list shows.
    int total() const { return static_cast<int>(m_rows.size()); }
    // The rows shown, whole (Ctrl+A): the name at its shown indent (two
    // spaces a level, capped as the delegate caps it), a folder's count
    // and size after a tab as its row shows them, a file's size likewise.
    // Folded-away rows are not in it; a locked member is named as shown,
    // with no lock mark of its own.
    QString allVisibleText() const;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(m_visible.size()); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

private:
    // The rows of the folder `index` (all those below it, as far as the
    // folders in them are open) that the list shows when it is open.
    QList<int> shownUnder(int index) const;

    QList<Row> m_rows;
    QList<bool> m_open; // by row: a folder shown open
    QList<int> m_visible; // the list: indices of m_rows
};

} // namespace ws
