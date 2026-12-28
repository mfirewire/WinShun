#pragma once

#include "MailProtocol.h"
#include "Protocol.h"
#include "Source.h"

#include <cstdint>

namespace ws::extract {

using extractproto::Status;

// A mail (.eml, RFC 5322 / MIME) as its headers, its plain-text body and the
// list of its attachments (names and sizes only, never opened): for the
// preview. An HTML-only mail's body is its text (extractMarkup). Bounded
// against a hostile mail: nesting depth, part count, one part's decoded size
// and the decoded bytes in all are capped (mailproto::Mail::truncated says a
// cap cut it). Untrusted parser on untrusted input: the app calls it only in
// WinShunExtract.exe (DocExtractor::mailFile).
inline constexpr std::uint64_t kMailBytes = 64ull << 20; // a larger mail is not read
Status parseMail(Source& source, unsigned codePage, mailproto::Mail& out);

} // namespace ws::extract
