#pragma once

#include <windows.h>

#include <memory>
#include <optional>
#include <string>

struct IShellItem;

namespace ws::explorerselection {

struct Item {
    std::wstring path; // on disk; empty for what is not (a phone's files, 此电脑 on the desktop)
    std::wstring name; // as Explorer shows it
    bool folder = false; // a folder, not a zip file that opens like one
    std::wstring archiveMember; // relative parsing name inside path's archive, never a path to open on disk
};

// The item as a preview takes it: a file or folder on disk as itself; a
// virtual child of an archive (Explorer's compressed folders) as the
// archive on disk with the member's name inside it; a folder inside an
// archive as the archive alone. Anything else virtual keeps an empty path.
Item describe(IShellItem* chosen);

// What is selected in an Explorer tab, a Directory Opus file display, or
// (no window) on the desktop: the item with the focus when several are (Opus
// does not say which: pathtext::opusPick). Holds on to the window it found,
// so that asking again while a preview is up costs a few calls into
// Explorer; Opus is asked by starting its dopusrt.exe each time. For one
// thread in a single-threaded apartment, and to be cleared on it.
class Reader {
public:
    Reader();
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Nothing selected, or the file manager does not answer: none.
    std::optional<Item> read(HWND tab);
    void clear();
    // read() found none because Explorer would not hand out its view.
    bool unanswered() const { return m_unanswered; }

private:
    struct Found;
    std::optional<Item> readOpus(HWND view);
    std::unique_ptr<Found> m_found;
    bool m_unanswered = false; // Explorer would not hand out its view: in the log already
};

} // namespace ws::explorerselection
