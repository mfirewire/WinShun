#pragma once

// The members of an archive, for the reader's answer to a kListMagic request
// (Protocol.h, ArchiveProtocol.h): zip, 7z, rar, tar and its compressed kinds,
// cab, iso, read by libarchive (src/archive-reader). Built into the reader's
// program only (the parsers of documents are tested without libarchive).

#include "Protocol.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace ws::extract {

// The list of the archive in `file` (open for reading, seekable) into
// `payload` (an ArchiveProtocol.h list), in `budgetMs` at the most; what
// became of it as Protocol.h's kListMagic says. `codePage` is for the names of
// old zip files that do not say theirs (0: the system's).
extractproto::Status listArchive(HANDLE file, std::uint32_t codePage, std::uint64_t budgetMs, std::string& payload);

// ... of an archive already in memory (a member of another archive): the
// bytes are looked at only, and must stay as they are until this returns.
extractproto::Status listArchive(std::string_view bytes, std::uint32_t codePage, std::uint64_t budgetMs,
    std::string& payload);

// The bytes of the member at `path` (`index` in the list) into `bytes`, at
// most `limit` of them (already clamped to the face's cap by the caller):
// past it TooLarge, or with `partial` the head up to it and `truncated`
// saying there was more. As Protocol.h's MemberTail says; `codePage` as
// the list's was.
extractproto::Status readMemberBytes(HANDLE file, std::uint32_t codePage, const std::string& path, std::uint64_t index,
    std::uint64_t limit, bool partial, std::string& bytes, bool& truncated);

// ... out of an archive already in memory (as listArchive's bytes).
extractproto::Status readMemberBytes(std::string_view archive, std::uint32_t codePage, const std::string& path,
    std::uint64_t index, std::uint64_t limit, bool partial, std::string& bytes, bool& truncated);

} // namespace ws::extract
