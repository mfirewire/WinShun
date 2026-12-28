#pragma once

// The rows of a text file's tree or timeline preview (RowsProtocol.h),
// parsed from its decoded text (UTF-8) in the sandbox: JSON and JSONC
// with an explicit stack (no recursion), YAML by indentation only (no
// YAML library; anchors, aliases, tags, flow collections and multiple
// documents are not read as a tree -- low confidence, the text face is
// shown and says so), and subtitles (srt/vtt/ass/lrc) as time + words.
// Pure text in, rows out: no file, no window, so the checks run it on
// synthetic samples. extract::extractRows (Extract.h) is the sandbox
// entry: it reads the head of the file and decodes it first.

#include "RowsProtocol.h"

#include <string_view>

namespace ws::extract {

// False: not read as rows (damaged, past a cap, a JSON file longer than
// the head read, a subtitle with no timed entry) -- the caller shows
// the text face. True with out.lowConfidence: a YAML shape the light
// reader declines, likewise the text face, with the reason said.
// `inputCut`: the file goes on past the text given (the 1 MiB head);
// a partial last line is dropped rather than read.
bool parseTextRows(rowsproto::Kind kind, std::string_view utf8, bool inputCut, rowsproto::Rows& out);

} // namespace ws::extract
