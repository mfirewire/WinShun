#pragma once

// What WinShunExtract.exe answers to a request for a mail's headers, body and
// attachment list (Protocol.h, kMailMagic: the preview of an .eml). The
// reader is sandboxed, so parse() checks every count and length before
// allocating or copying. Strings are UTF-8. Qt-free; both the app and the
// extractor include it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ws::mailproto {

inline constexpr std::uint32_t kMagic = 0x314C4D57; // "WML1"
inline constexpr std::uint32_t kMaxAttachments = 200;
inline constexpr std::size_t kMaxHeaderBytes = 64u << 10; // each of from/to/cc/subject/date
inline constexpr std::size_t kMaxBodyBytes = 2u << 20; // UTF-8; the preview shows 512K characters of it
inline constexpr std::size_t kMaxNameBytes = 4u << 10; // an attachment's name or type
inline constexpr std::uint64_t kMaxPayload = std::uint64_t {3} << 20;

inline constexpr std::uint32_t kTruncated = 1; // a cap cut the mail short (parts, depth, sizes)

struct Attachment {
    std::string name; // UTF-8; empty: the preview names it by its place
    std::string type; // its content type, lower-case ("application/pdf")
    std::uint64_t size = 0; // decoded bytes, as near as its encoding says
};

struct Mail {
    std::string from;
    std::string to;
    std::string cc;
    std::string subject;
    std::string date;
    std::string body; // plain text, '\n' line ends
    std::vector<Attachment> attachments; // listed only, never opened
    bool truncated = false;
};

struct Header {
    std::uint32_t magic = kMagic;
    std::uint32_t attachments = 0;
    std::uint32_t flags = 0; // kTruncated
    std::uint32_t reserved = 0;
};

static_assert(sizeof(Header) == 16);

inline std::string serialize(const Mail& mail)
{
    std::string out;
    const auto appendPod = [&](const auto& value) {
        out.append(reinterpret_cast<const char*>(&value), sizeof value);
    };
    const auto appendText = [&](std::string_view text, std::size_t most) {
        text = text.substr(0, std::min(text.size(), most));
        appendPod(static_cast<std::uint32_t>(text.size()));
        out.append(text);
    };
    Header header;
    header.attachments = static_cast<std::uint32_t>(std::min<std::size_t>(mail.attachments.size(), kMaxAttachments));
    header.flags = mail.truncated ? kTruncated : 0;
    appendPod(header);
    appendText(mail.from, kMaxHeaderBytes);
    appendText(mail.to, kMaxHeaderBytes);
    appendText(mail.cc, kMaxHeaderBytes);
    appendText(mail.subject, kMaxHeaderBytes);
    appendText(mail.date, kMaxHeaderBytes);
    appendText(mail.body, kMaxBodyBytes);
    for (std::uint32_t i = 0; i < header.attachments; ++i) {
        const Attachment& a = mail.attachments[i];
        appendText(a.name, kMaxNameBytes);
        appendText(a.type, kMaxNameBytes);
        appendPod(a.size);
    }
    return out;
}

inline std::optional<Mail> parse(std::string_view payload)
{
    std::size_t at = 0;
    const auto takePod = [&](auto& value) {
        if (payload.size() - at < sizeof value)
            return false;
        std::memcpy(&value, payload.data() + at, sizeof value);
        at += sizeof value;
        return true;
    };
    const auto takeText = [&](std::string& out, std::size_t most) {
        std::uint32_t bytes = 0;
        if (!takePod(bytes) || bytes > most || payload.size() - at < bytes)
            return false;
        out.assign(payload.data() + at, bytes);
        at += bytes;
        return true;
    };
    Header header;
    if (payload.size() > kMaxPayload || !takePod(header) || header.magic != kMagic
        || header.attachments > kMaxAttachments)
        return std::nullopt;
    Mail mail;
    mail.truncated = (header.flags & kTruncated) != 0;
    if (!takeText(mail.from, kMaxHeaderBytes) || !takeText(mail.to, kMaxHeaderBytes)
        || !takeText(mail.cc, kMaxHeaderBytes) || !takeText(mail.subject, kMaxHeaderBytes)
        || !takeText(mail.date, kMaxHeaderBytes) || !takeText(mail.body, kMaxBodyBytes))
        return std::nullopt;
    mail.attachments.reserve(header.attachments);
    for (std::uint32_t i = 0; i < header.attachments; ++i) {
        Attachment a;
        if (!takeText(a.name, kMaxNameBytes) || !takeText(a.type, kMaxNameBytes) || !takePod(a.size))
            return std::nullopt;
        mail.attachments.push_back(std::move(a));
    }
    if (at != payload.size())
        return std::nullopt;
    return mail;
}

} // namespace ws::mailproto
