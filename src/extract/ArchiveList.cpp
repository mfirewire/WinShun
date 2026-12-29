#include "ArchiveList.h"

#include "ArchiveProtocol.h"
#include "Lister.h"

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace ws::extract {

namespace {

static_assert(static_cast<int>(wsarchive::Cut::Time) == static_cast<int>(archiveproto::Cut::Time)
    && static_cast<int>(wsarchive::Cut::Count) == static_cast<int>(archiveproto::Cut::Count)
    && static_cast<int>(wsarchive::Cut::Damaged) == static_cast<int>(archiveproto::Cut::Damaged));

} // namespace

namespace {

// A listing, in the answer's shape, whichever it was read from.
template <typename Source>
extractproto::Status listFrom(Source&& source, std::uint32_t codePage, std::uint64_t budgetMs, std::string& payload)
{
    wsarchive::Limits limits;
    limits.maxMembers = archiveproto::kMaxMembers;
    limits.maxNameBytes = archiveproto::kMaxNameBytes;
    limits.time = std::chrono::milliseconds(std::clamp<std::uint64_t>(budgetMs, 1, 30'000));
    limits.codePage = codePage;

    std::string body;
    std::uint32_t members = 0;
    const wsarchive::Listing listing = wsarchive::list(source, limits, [&](wsarchive::Member&& member) {
        archiveproto::Member out;
        out.path = std::move(member.path);
        out.size = member.size;
        out.modified = member.modified;
        out.folder = member.folder;
        out.locked = member.locked;
        archiveproto::append(body, out);
        ++members;
    });
    switch (listing.outcome) {
    case wsarchive::Outcome::Listed:
    case wsarchive::Outcome::Partial:
        payload = archiveproto::finish(std::move(body), members, static_cast<archiveproto::Cut>(listing.cut));
        return extractproto::Status::Ok;
    case wsarchive::Outcome::Locked:
        return extractproto::Status::Encrypted;
    case wsarchive::Outcome::NotArchive:
        return extractproto::Status::Unsupported;
    case wsarchive::Outcome::Away:
    case wsarchive::Outcome::Unreadable:
        break;
    }
    return extractproto::Status::Broken;
}

// A member taken, in the answer's shape, whichever archive it came out of.
template <typename Source>
extractproto::Status readFrom(Source&& source, std::uint32_t codePage, const std::string& path, std::uint64_t index,
    std::uint64_t limit, bool partial, std::string& bytes, bool& truncated)
{
    wsarchive::TakeLimits limits;
    limits.maxBytes = limit;
    limits.codePage = codePage;
    truncated = false;
    switch (wsarchive::read(source, path, static_cast<std::size_t>(std::min<std::uint64_t>(index, SIZE_MAX)), bytes,
        limits, nullptr, partial, &truncated)) {
    case wsarchive::Taken::Done:
        return extractproto::Status::Ok;
    case wsarchive::Taken::Locked:
        return extractproto::Status::Encrypted;
    case wsarchive::Taken::TooLarge:
        return extractproto::Status::TooLarge;
    case wsarchive::Taken::NotFound:
    case wsarchive::Taken::TimedOut:
    case wsarchive::Taken::Failed:
        break;
    }
    bytes.clear();
    truncated = false;
    return extractproto::Status::Broken;
}

} // namespace

extractproto::Status listArchive(HANDLE file, std::uint32_t codePage, std::uint64_t budgetMs, std::string& payload)
{
    return listFrom(static_cast<void*>(file), codePage, budgetMs, payload);
}

extractproto::Status listArchive(std::string_view bytes, std::uint32_t codePage, std::uint64_t budgetMs,
    std::string& payload)
{
    return listFrom(bytes, codePage, budgetMs, payload);
}

extractproto::Status readMemberBytes(HANDLE file, std::uint32_t codePage, const std::string& path, std::uint64_t index,
    std::uint64_t limit, bool partial, std::string& bytes, bool& truncated)
{
    return readFrom(static_cast<void*>(file), codePage, path, index, limit, partial, bytes, truncated);
}

extractproto::Status readMemberBytes(std::string_view archive, std::uint32_t codePage, const std::string& path,
    std::uint64_t index, std::uint64_t limit, bool partial, std::string& bytes, bool& truncated)
{
    return readFrom(archive, codePage, path, index, limit, partial, bytes, truncated);
}

} // namespace ws::extract
