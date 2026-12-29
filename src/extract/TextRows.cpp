#include "TextRows.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

using rowsproto::Kind;
using rowsproto::Row;
using rowsproto::Rows;
using rowsproto::Value;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view trimmed(std::string_view text)
{
    while (!text.empty() && isSpace(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back()))
        text.remove_suffix(1);
    return text;
}

// `text` as a preview of at most `most` characters, an ellipsis marking
// what was left off (counted in the cap).
std::string preview(std::string_view text, std::size_t most, bool& cut)
{
    bool over = false;
    const std::string_view head = rowsproto::detail::firstChars(text, most, over);
    if (!over)
        return std::string(head);
    cut = true;
    bool ignored = false;
    return std::string(rowsproto::detail::firstChars(text, most - 1, ignored)) + "\xE2\x80\xA6"; // …
}

std::string preview200(std::string_view text, bool& cut)
{
    return preview(text, rowsproto::kMaxPreviewChars, cut);
}

void appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::vector<std::string_view> splitLines(std::string_view text)
{
    std::vector<std::string_view> lines;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        std::string_view line = text.substr(at, end == std::string_view::npos ? text.size() - at : end - at);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lines.push_back(line);
        if (end == std::string_view::npos)
            break;
        at = end + 1;
    }
    return lines;
}

// ---- JSON / JSONC ----------------------------------------------------------

struct JsonParser {
    JsonParser(std::string_view text_, Rows& out_)
        : text(text_)
        , out(out_)
    {
    }
    std::string_view text;
    std::size_t at = 0;
    Rows& out;
    bool cut = false; // a preview was cut (not the rows: those past the cap fail the face)

    void skipSpace()
    {
        while (at < text.size() && isSpace(text[at]))
            ++at;
    }
    bool eat(char c)
    {
        skipSpace();
        if (at < text.size() && text[at] == c) {
            ++at;
            return true;
        }
        return false;
    }
    // A string at the opening quote, decoded into a preview of at most
    // 200 characters; the rest is still checked. False: not a string.
    bool stringPreview(std::string& made)
    {
        if (at >= text.size() || text[at] != '"')
            return false;
        ++at;
        std::size_t chars = 0;
        const auto put = [&](std::uint32_t cp) {
            ++chars;
            if (chars <= rowsproto::kMaxPreviewChars)
                appendUtf8(made, cp);
            else if (chars == rowsproto::kMaxPreviewChars + 1) {
                // The ellipsis replaces the last kept character, so the
                // preview stays inside its cap.
                while (!made.empty() && (static_cast<unsigned char>(made.back()) & 0xC0) == 0x80)
                    made.pop_back();
                if (!made.empty())
                    made.pop_back();
                made += "\xE2\x80\xA6";
                cut = true;
            }
        };
        const auto hex4 = [&](std::uint32_t& value) {
            if (at + 4 > text.size())
                return false;
            value = 0;
            for (int i = 0; i < 4; ++i) {
                const char c = text[at++];
                value <<= 4;
                if (c >= '0' && c <= '9')
                    value |= static_cast<std::uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f')
                    value |= static_cast<std::uint32_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    value |= static_cast<std::uint32_t>(c - 'A' + 10);
                else
                    return false;
            }
            return true;
        };
        for (;;) {
            if (at >= text.size())
                return false;
            const unsigned char c = static_cast<unsigned char>(text[at]);
            if (c == '"') {
                ++at;
                return true;
            }
            if (c < 0x20)
                return false;
            if (c != '\\') {
                const std::size_t length = rowsproto::detail::utf8CharBytes(text, at);
                if (length == 0)
                    return false;
                // One character, kept whole or not at all.
                ++chars;
                if (chars <= rowsproto::kMaxPreviewChars)
                    made.append(text.substr(at, length));
                else if (chars == rowsproto::kMaxPreviewChars + 1) {
                    while (!made.empty() && (static_cast<unsigned char>(made.back()) & 0xC0) == 0x80)
                        made.pop_back();
                    if (!made.empty())
                        made.pop_back();
                    made += "\xE2\x80\xA6";
                    cut = true;
                }
                at += length;
                continue;
            }
            ++at; // the backslash
            if (at >= text.size())
                return false;
            const char esc = text[at++];
            switch (esc) {
            case '"': put('"'); break;
            case '\\': put('\\'); break;
            case '/': put('/'); break;
            case 'b': put('\b'); break;
            case 'f': put('\f'); break;
            case 'n': put('\n'); break;
            case 'r': put('\r'); break;
            case 't': put('\t'); break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!hex4(cp))
                    return false;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (at + 2 > text.size() || text[at] != '\\' || text[at + 1] != 'u')
                        return false;
                    at += 2;
                    std::uint32_t low = 0;
                    if (!hex4(low) || low < 0xDC00 || low > 0xDFFF)
                        return false;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return false;
                }
                put(cp);
                break;
            }
            default: return false;
            }
        }
    }
    // A scalar (string, number, true, false, null) as its preview.
    bool scalarPreview(std::string& made)
    {
        skipSpace();
        if (at >= text.size())
            return false;
        const char c = text[at];
        if (c == '"') {
            std::string inner;
            if (!stringPreview(inner))
                return false;
            bool over = false;
            made = preview(inner, rowsproto::kMaxPreviewChars, over);
            // The quotes are part of the preview, inside the cap.
            made = "\"" + made + "\"";
            if (made.size() > rowsproto::kMaxPreviewChars + 2) {
                bool ignored = false;
                made = preview(made, rowsproto::kMaxPreviewChars, ignored);
            }
            return true;
        }
        for (const std::string_view word : {"true", "false", "null"}) {
            if (text.substr(at, word.size()) == word) {
                at += word.size();
                made = std::string(word);
                return true;
            }
        }
        // A number, by the JSON grammar.
        const std::size_t start = at;
        if (at < text.size() && text[at] == '-')
            ++at;
        if (at >= text.size())
            return false;
        if (text[at] == '0') {
            ++at;
        } else if (text[at] >= '1' && text[at] <= '9') {
            while (at < text.size() && text[at] >= '0' && text[at] <= '9')
                ++at;
        } else {
            return false;
        }
        if (at < text.size() && text[at] == '.') {
            ++at;
            if (at >= text.size() || text[at] < '0' || text[at] > '9')
                return false;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9')
                ++at;
        }
        if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
            ++at;
            if (at < text.size() && (text[at] == '+' || text[at] == '-'))
                ++at;
            if (at >= text.size() || text[at] < '0' || text[at] > '9')
                return false;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9')
                ++at;
        }
        bool over = false;
        made = preview(text.substr(start, at - start), rowsproto::kMaxPreviewChars, over);
        cut = cut || over;
        return true;
    }

    struct Frame {
        bool object;
        std::size_t row; // the container's row
        std::uint32_t next; // an array's next index
        bool first; // no member read yet (an empty container may close)
    };

    // The whole document, with an explicit stack of open containers.
    bool run()
    {
        std::vector<Frame> stack;
        std::string key; // the key of the value being read ("" at the root)
        int level = 0;
        bool expectValue = true;
        for (;;) {
            if (expectValue) {
                skipSpace();
                if (at >= text.size())
                    return false;
                if (level >= rowsproto::kMaxDepth)
                    return false;
                if (out.rows.size() >= rowsproto::kMaxTreeRows)
                    return false; // past the node cap: the text face
                const char c = text[at];
                Row row;
                row.level = static_cast<std::uint8_t>(level);
                row.key = key;
                if (c == '{' || c == '[') {
                    ++at;
                    row.value = c == '{' ? Value::Object : Value::Array;
                    out.rows.push_back(std::move(row));
                    stack.push_back({c == '{', out.rows.size() - 1, 0, true});
                    ++level;
                    // The first member, or the close of an empty container.
                    skipSpace();
                    if (at < text.size() && text[at] == (c == '{' ? '}' : ']')) {
                        ++at;
                        stack.pop_back();
                        --level;
                        expectValue = false;
                        continue;
                    }
                    if (c == '{') {
                        if (!memberKey(key))
                            return false;
                    } else {
                        key = "[" + std::to_string(stack.back().next++) + "]";
                    }
                    stack.back().first = false;
                    continue; // the member's value, at the new level
                }
                std::string made;
                if (!scalarPreview(made))
                    return false;
                row.text = std::move(made);
                out.rows.push_back(std::move(row));
                expectValue = false;
                continue;
            }
            // A value is complete: its parent counts it, then a comma
            // (the next member) or the parent's close.
            if (stack.empty()) {
                skipSpace();
                return at == text.size(); // the root value, and nothing after it
            }
            Frame& frame = stack.back();
            ++out.rows[frame.row].children;
            skipSpace();
            if (at >= text.size())
                return false;
            if (text[at] == ',') {
                ++at;
                if (frame.object) {
                    if (!memberKey(key))
                        return false;
                } else {
                    key = "[" + std::to_string(frame.next++) + "]";
                }
                expectValue = true;
                continue;
            }
            if (text[at] == (frame.object ? '}' : ']')) {
                ++at;
                stack.pop_back();
                --level;
                continue; // the container is the value just completed
            }
            return false;
        }
    }
    // An object's member key and its colon, into `key`.
    bool memberKey(std::string& key)
    {
        skipSpace();
        std::string made;
        if (!stringPreview(made))
            return false;
        key = std::move(made);
        return eat(':');
    }
};

// JSONC to JSON: comments and trailing commas blanked out (newlines
// kept), strings untouched. False: an unterminated comment or string.
bool stripJsonc(std::string& text)
{
    const std::size_t n = text.size();
    for (std::size_t i = 0; i < n;) {
        const char c = text[i];
        if (c == '"') {
            ++i;
            bool closed = false;
            while (i < n) {
                if (text[i] == '\\')
                    i += 2;
                else if (text[i] == '"') {
                    ++i;
                    closed = true;
                    break;
                } else {
                    ++i;
                }
            }
            if (!closed)
                return false;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            while (i < n && text[i] != '\n')
                text[i++] = ' ';
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            text[i] = text[i + 1] = ' ';
            i += 2;
            bool closed = false;
            while (i < n) {
                if (text[i] == '*' && i + 1 < n && text[i + 1] == '/') {
                    text[i] = text[i + 1] = ' ';
                    i += 2;
                    closed = true;
                    break;
                }
                if (text[i] != '\n')
                    text[i] = ' ';
                ++i;
            }
            if (!closed)
                return false;
            continue;
        }
        ++i;
    }
    // A comma whose next word is a close is a trailing comma.
    for (std::size_t i = 0; i < n;) {
        const char c = text[i];
        if (c == '"') {
            ++i;
            while (i < n && text[i] != '"')
                i += text[i] == '\\' ? 2 : 1;
            ++i;
            continue;
        }
        if (c == ',') {
            std::size_t j = i + 1;
            while (j < n && isSpace(text[j]))
                ++j;
            if (j < n && (text[j] == ']' || text[j] == '}'))
                text[i] = ' ';
        }
        ++i;
    }
    return true;
}

bool parseJson(Kind kind, std::string_view utf8, Rows& out)
{
    std::string stripped;
    std::string_view text = utf8;
    if (kind == Kind::Jsonc) {
        stripped.assign(utf8);
        if (!stripJsonc(stripped))
            return false;
        text = stripped;
    }
    JsonParser parser(text, out);
    if (!parser.run() || out.rows.empty())
        return false;
    out.truncated = parser.cut;
    return true;
}

// ---- YAML (indentation only) -----------------------------------------------

enum class YamlFail { No, Broken, LowConfidence };

// A quoted scalar at the start of `text` (single or double), decoded;
// `rest` is what follows the closing quote. False: not quoted, or the
// quote does not close on this line.
bool quotedScalar(std::string_view text, std::string& made, std::string_view& rest)
{
    if (text.empty() || (text[0] != '"' && text[0] != '\''))
        return false;
    const char quote = text[0];
    std::size_t i = 1;
    made.clear();
    while (i < text.size()) {
        const char c = text[i];
        if (c == quote) {
            if (quote == '\'' && i + 1 < text.size() && text[i + 1] == '\'') {
                made += '\'';
                i += 2;
                continue;
            }
            rest = text.substr(i + 1);
            return true;
        }
        if (quote == '"' && c == '\\' && i + 1 < text.size()) {
            const char esc = text[i + 1];
            i += 2;
            switch (esc) {
            case 'n': made += '\n'; break;
            case 't': made += '\t'; break;
            case 'r': made += '\r'; break;
            case '0': made += '\0'; break;
            case 'u': case 'U': {
                const int digits = esc == 'u' ? 4 : 8;
                std::uint32_t cp = 0;
                bool ok = i + static_cast<std::size_t>(digits) <= text.size();
                for (int d = 0; ok && d < digits; ++d) {
                    const char h = text[i + static_cast<std::size_t>(d)];
                    cp <<= 4;
                    if (h >= '0' && h <= '9')
                        cp |= static_cast<std::uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        cp |= static_cast<std::uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        cp |= static_cast<std::uint32_t>(h - 'A' + 10);
                    else
                        ok = false;
                }
                if (!ok || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                    return false;
                i += static_cast<std::size_t>(digits);
                appendUtf8(made, cp);
                break;
            }
            default: made += esc; break; // \" \\ and the rest, as themselves
            }
            continue;
        }
        made += c;
        ++i;
    }
    return false;
}

// The comment off an unquoted value: a " #" outside any quote (the
// value itself is unquoted here, so a plain search).
std::string_view withoutComment(std::string_view value)
{
    if (!value.empty() && value[0] == '#')
        return {};
    for (std::size_t i = 1; i < value.size(); ++i) {
        if (value[i] == '#' && (value[i - 1] == ' ' || value[i - 1] == '\t'))
            return trimmed(value.substr(0, i));
    }
    return trimmed(value);
}

// A plain scalar that is really a shape the light reader declines:
// an anchor, alias or tag, a flow collection with anything in it.
bool lowConfidenceValue(std::string_view value)
{
    if (value.empty())
        return false;
    const char c = value[0];
    if (c == '&' || c == '*' || c == '!')
        return true;
    if ((c == '[' || c == '{') && value != "[]" && value != "{}")
        return true;
    return false;
}

struct YamlParser {
    YamlParser(std::vector<std::string_view> lines_, Rows& out_)
        : lines(std::move(lines_))
        , out(out_)
    {
    }
    std::vector<std::string_view> lines;
    Rows& out;
    bool cut = false;
    // By level: the indentation of the rows there, the last row there,
    // and what kind of children it has (-1 none yet, 0 map, 1 list).
    std::vector<int> indents;
    std::vector<std::size_t> lastRow;
    std::vector<int> childKind;
    int rootKind = -1; // -1 none yet, 0 map, 1 list, 2 scalar
    // A container row with no child yet, which a sequence at its own
    // indentation may still belong to (YAML's indentless sequence).
    std::size_t awaiting = static_cast<std::size_t>(-1);
    int awaitingIndent = 0;
    // List counters by level, and the parent they belong to.
    std::vector<std::uint32_t> listNext;
    std::vector<std::size_t> listParent;

    // A row at `level`, counted into its parent. False: past a cap, or
    // children of two kinds under one parent (not YAML the light reader
    // trusts).
    bool addRow(int level, int kind, Row row, std::size_t& index)
    {
        if (level >= rowsproto::kMaxDepth || out.rows.size() >= rowsproto::kMaxTreeRows)
            return false;
        if (level == 0) {
            if (rootKind < 0)
                rootKind = kind;
            else if (rootKind != kind)
                return false;
        } else {
            const std::size_t parent = lastRow[static_cast<std::size_t>(level) - 1];
            if (out.rows[parent].value == Value::Scalar)
                return false; // nothing nests under a scalar
            if (childKind[parent] < 0)
                childKind[parent] = kind;
            else if (childKind[parent] != kind)
                return false;
            ++out.rows[parent].children;
        }
        row.level = static_cast<std::uint8_t>(level);
        index = out.rows.size();
        out.rows.push_back(std::move(row));
        childKind.push_back(-1);
        if (static_cast<int>(lastRow.size()) <= level)
            lastRow.resize(static_cast<std::size_t>(level) + 1);
        lastRow[static_cast<std::size_t>(level)] = index;
        lastRow.resize(static_cast<std::size_t>(level) + 1);
        if (awaiting != static_cast<std::size_t>(-1) && index != awaiting
            && level <= out.rows[awaiting].level)
            awaiting = static_cast<std::size_t>(-1);
        return true;
    }

    // The level of a line at `indent` (a list item, or not), keeping the
    // indentation stack. -1: an indentation no open level has.
    int levelFor(int indent, bool listItem)
    {
        if (indents.empty()) {
            indents.push_back(indent);
            return 0;
        }
        if (listItem && awaiting != static_cast<std::size_t>(-1) && indent == awaitingIndent
            && static_cast<int>(out.rows[awaiting].level) == static_cast<int>(indents.size()) - 1) {
            indents.push_back(indent); // the sequence at its parent key's indentation
            awaiting = static_cast<std::size_t>(-1);
            return static_cast<int>(indents.size()) - 1;
        }
        if (indent > indents.back()) {
            indents.push_back(indent);
            return static_cast<int>(indents.size()) - 1;
        }
        // A level already open at this indentation: a list item belongs
        // to the deepest (an indentless sequence's), a map entry to the
        // shallowest (the sequence has ended).
        int found = -1;
        for (int i = 0; i < static_cast<int>(indents.size()); ++i) {
            if (indents[static_cast<std::size_t>(i)] == indent) {
                found = i;
                if (!listItem)
                    break;
            }
        }
        if (found < 0)
            return -1;
        indents.resize(static_cast<std::size_t>(found) + 1);
        return found;
    }

    // One entry's value (what follows "key:" or "- "): a scalar preview
    // into the row, a container left awaiting its children, or a block
    // scalar read from the lines after `line` (advanced past them).
    // `indent` is the entry's own indentation.
    YamlFail valueInto(std::size_t index, std::string_view value, int indent, std::size_t& line)
    {
        value = trimmed(value);
        if (value.empty() || value[0] == '#') {
            awaiting = index;
            awaitingIndent = indent;
            return YamlFail::No; // a container, or null if nothing follows
        }
        if (lowConfidenceValue(value))
            return YamlFail::LowConfidence;
        if (value[0] == '|' || value[0] == '>') {
            // A block scalar: the lines indented past the entry, as text.
            std::string_view rest = trimmed(value.substr(1));
            if (!rest.empty() && (rest[0] == '+' || rest[0] == '-'))
                rest = trimmed(rest.substr(1));
            if (!rest.empty() && rest[0] >= '0' && rest[0] <= '9')
                rest = trimmed(rest.substr(1));
            if (!rest.empty() && rest[0] != '#')
                return YamlFail::LowConfidence;
            const bool folded = value[0] == '>';
            std::string made;
            int blockIndent = -1;
            std::size_t next = line + 1;
            for (; next < lines.size(); ++next) {
                const std::string_view raw = lines[next];
                const std::size_t spaces = raw.find_first_not_of(' ');
                if (spaces == std::string_view::npos) {
                    if (blockIndent >= 0 && !made.empty())
                        made += folded ? ' ' : '\n';
                    continue; // a blank line in (or after) the block
                }
                if (raw[spaces] == '\t')
                    return YamlFail::LowConfidence;
                if (blockIndent < 0) {
                    if (static_cast<int>(spaces) <= indent)
                        break; // nothing indented follows: an empty scalar
                    blockIndent = static_cast<int>(spaces);
                }
                if (static_cast<int>(spaces) < blockIndent)
                    break;
                if (!made.empty() && made.back() != '\n' && made.back() != ' ')
                    made += folded ? ' ' : '\n';
                made += trimmed(raw);
                if (made.size() > 4096)
                    break; // the preview is capped long before this
            }
            line = next - 1;
            out.rows[index].value = Value::Scalar;
            out.rows[index].text = preview200(trimmed(made), cut);
            return YamlFail::No;
        }
        if (value[0] == '"' || value[0] == '\'') {
            std::string made;
            std::string_view rest;
            if (!quotedScalar(value, made, rest))
                return YamlFail::LowConfidence; // a quoted scalar over lines: not read lightly
            rest = trimmed(rest);
            if (!rest.empty() && rest[0] != '#')
                return YamlFail::LowConfidence;
            out.rows[index].value = Value::Scalar;
            out.rows[index].text = preview200(made, cut);
            return YamlFail::No;
        }
        value = withoutComment(value);
        if (value.empty()) {
            awaiting = index;
            awaitingIndent = indent;
            return YamlFail::No;
        }
        if (lowConfidenceValue(value) || value.find(": ") != std::string_view::npos)
            return YamlFail::LowConfidence;
        out.rows[index].value = Value::Scalar;
        out.rows[index].text = preview200(value, cut);
        return YamlFail::No;
    }

    // A map entry "key: value" (the colon found by the caller at
    // `colon`), as a row at `level`.
    YamlFail mapEntry(int level, int indent, std::string_view content, std::size_t colon, std::size_t& line)
    {
        std::string_view keyText = trimmed(content.substr(0, colon));
        if (keyText.empty() || keyText == "<<" || keyText[0] == '&' || keyText[0] == '*' || keyText[0] == '!'
            || keyText[0] == '?' || keyText[0] == '[' || keyText[0] == '{')
            return YamlFail::LowConfidence;
        std::string key;
        if (keyText[0] == '"' || keyText[0] == '\'') {
            std::string_view rest;
            if (!quotedScalar(keyText, key, rest) || !trimmed(rest).empty())
                return YamlFail::LowConfidence;
        } else {
            key = std::string(keyText);
        }
        Row row;
        row.value = Value::Object; // until a scalar value says otherwise
        row.key = preview200(key, cut);
        std::size_t index = 0;
        if (!addRow(level, 0, std::move(row), index))
            return YamlFail::Broken;
        return valueInto(index, content.substr(colon + 1), indent, line);
    }

    // Where a map entry's colon is in `content`, or npos: a ": " or a
    // trailing ":", outside quotes. A quoted key's colon follows it.
    static std::size_t mapColon(std::string_view content)
    {
        if (!content.empty() && (content[0] == '"' || content[0] == '\'')) {
            std::string made;
            std::string_view rest;
            if (!quotedScalar(content, made, rest))
                return std::string_view::npos;
            rest = trimmed(rest);
            return !rest.empty() && rest[0] == ':'
                ? content.size() - rest.size()
                : std::string_view::npos;
        }
        for (std::size_t i = 0; i < content.size(); ++i) {
            if (content[i] == ':' && (i + 1 == content.size() || content[i + 1] == ' ' || content[i + 1] == '\t'))
                return i;
        }
        return std::string_view::npos;
    }

    YamlFail run()
    {
        bool started = false; // a document marker or a row seen
        bool ended = false; // the "..." marker: only blanks and comments after it
        for (std::size_t line = 0; line < lines.size(); ++line) {
            const std::string_view raw = lines[line];
            const std::size_t spaces = raw.find_first_not_of(' ');
            if (spaces == std::string_view::npos)
                continue; // blank
            if (raw[spaces] == '\t')
                return YamlFail::LowConfidence; // tabs do not indent YAML
            const int indent = static_cast<int>(spaces);
            std::string_view content = trimmed(raw.substr(spaces));
            if (content.empty() || content[0] == '#')
                continue;
            if (ended)
                return YamlFail::LowConfidence; // a second document
            if (content[0] == '%')
                return YamlFail::LowConfidence; // a directive
            if (content == "---" || content.starts_with("--- ")) {
                if (started)
                    return YamlFail::LowConfidence; // a second document
                started = true;
                content = trimmed(content.substr(3));
                if (content.empty() || content[0] == '#')
                    continue;
                if (lowConfidenceValue(content))
                    return YamlFail::LowConfidence;
                // What follows the marker is the document's first entry.
            } else if (content == "..." || content.starts_with("... ")) {
                ended = true;
                continue;
            }
            started = true;
            // Entries, with "- key: value" and "- - value" leaving a
            // synthetic entry one level in, at the content's column.
            int atIndent = indent;
            int syntheticLevel = -1;
            for (;;) {
                const bool listItem = content == "-" || content.starts_with("- ");
                if (!listItem && syntheticLevel < 0 && !out.rows.empty()) {
                    // A line indented past a scalar is its continuation
                    // (a plain scalar over lines), not a child.
                    const Row& last = out.rows.back();
                    const int lastLevel = last.level;
                    if (last.value == Value::Scalar && indent > indents[static_cast<std::size_t>(lastLevel)]
                        && mapColon(content) == std::string_view::npos) {
                        std::string made = last.text;
                        if (!made.empty())
                            made += ' ';
                        made += withoutComment(content);
                        out.rows.back().text = preview200(made, cut);
                        break;
                    }
                }
                const int level = syntheticLevel >= 0 ? syntheticLevel : levelFor(atIndent, listItem);
                if (level < 0)
                    return YamlFail::LowConfidence;
                if (syntheticLevel >= 0) {
                    if (static_cast<int>(indents.size()) <= level)
                        indents.resize(static_cast<std::size_t>(level) + 1);
                    indents[static_cast<std::size_t>(level)] = atIndent;
                    indents.resize(static_cast<std::size_t>(level) + 1);
                }
                if (listItem) {
                    // The item's index among its parent's items.
                    const std::size_t parent = level == 0 ? static_cast<std::size_t>(-1)
                                                          : lastRow[static_cast<std::size_t>(level) - 1];
                    if (static_cast<int>(listNext.size()) <= level) {
                        listNext.resize(static_cast<std::size_t>(level) + 1, 0);
                        listParent.resize(static_cast<std::size_t>(level) + 1, static_cast<std::size_t>(-1));
                    }
                    if (listParent[static_cast<std::size_t>(level)] != parent) {
                        listParent[static_cast<std::size_t>(level)] = parent;
                        listNext[static_cast<std::size_t>(level)] = 0;
                    }
                    Row row;
                    row.value = Value::Array;
                    row.key = "[" + std::to_string(listNext[static_cast<std::size_t>(level)]++) + "]";
                    std::size_t index = 0;
                    if (!addRow(level, 1, std::move(row), index))
                        return YamlFail::Broken;
                    std::string_view rest = content == "-" ? std::string_view() : trimmed(content.substr(2));
                    if (rest.empty() || rest[0] == '#') {
                        awaiting = index;
                        awaitingIndent = atIndent;
                        break;
                    }
                    if (rest == "-" || rest.starts_with("- ") || mapColon(rest) != std::string_view::npos) {
                        // A container in the item: its first entry is
                        // synthetic, the rest align under it.
                        out.rows[index].value = rest.starts_with("-") ? Value::Array : Value::Object;
                        content = rest;
                        atIndent += 2;
                        syntheticLevel = level + 1;
                        continue;
                    }
                    const YamlFail failed = valueInto(index, rest, atIndent, line);
                    if (failed != YamlFail::No)
                        return failed;
                    break;
                }
                const std::size_t colon = mapColon(content);
                if (colon != std::string_view::npos) {
                    const YamlFail failed = mapEntry(level, atIndent, content, colon, line);
                    if (failed != YamlFail::No)
                        return failed;
                    break;
                }
                // A plain scalar: the whole document, or not read lightly.
                if (!out.rows.empty() || level != 0)
                    return YamlFail::LowConfidence;
                if (lowConfidenceValue(content))
                    return YamlFail::LowConfidence;
                Row row;
                row.value = Value::Scalar;
                std::string_view value = content;
                if (value[0] == '"' || value[0] == '\'') {
                    std::string made;
                    std::string_view rest;
                    if (!quotedScalar(value, made, rest))
                        return YamlFail::LowConfidence;
                    row.text = preview200(made, cut);
                } else {
                    row.text = preview200(withoutComment(value), cut);
                }
                std::size_t index = 0;
                if (!addRow(0, 2, std::move(row), index))
                    return YamlFail::Broken;
                break;
            }
        }
        if (out.rows.empty())
            return YamlFail::Broken;
        // A container nothing followed is null; one whose children are
        // list items is an array, whatever its key said.
        for (std::size_t i = 0; i < out.rows.size(); ++i) {
            Row& row = out.rows[i];
            if (row.value == Value::Scalar)
                continue;
            if (row.children == 0) {
                row.value = Value::Scalar;
                row.text = "null";
            } else if (childKind[i] == 1) {
                row.value = Value::Array;
            } else if (childKind[i] == 0) {
                row.value = Value::Object;
            }
        }
        out.truncated = cut;
        return YamlFail::No;
    }
};

bool parseYaml(std::string_view utf8, Rows& out)
{
    YamlParser parser(splitLines(utf8), out);
    const YamlFail failed = parser.run();
    if (failed == YamlFail::LowConfidence) {
        out.rows.clear();
        out.lowConfidence = true;
        out.truncated = false;
        return true;
    }
    return failed == YamlFail::No;
}

// ---- Subtitles -------------------------------------------------------------

// The tags out of a subtitle's words (<i>, <c.class>, {\an8}), the few
// entities in, lines kept.
std::string subtitleText(std::string_view raw)
{
    std::string made;
    // Once no '>' (or '}') stands in the rest, none stands later
    // either: remembering keeps a head of bare '<' from rescanning
    // the tail at every one.
    bool noAngle = false;
    bool noBrace = false;
    for (std::size_t i = 0; i < raw.size();) {
        const char c = raw[i];
        if (c == '<' && !noAngle) {
            const std::size_t end = raw.find('>', i);
            if (end != std::string_view::npos) {
                i = end + 1;
                continue;
            }
            noAngle = true;
        }
        if (c == '{' && i + 1 < raw.size() && raw[i + 1] == '\\' && !noBrace) {
            const std::size_t end = raw.find('}', i);
            if (end != std::string_view::npos) {
                i = end + 1;
                continue;
            }
            noBrace = true;
        }
        if (c == '&') {
            const std::pair<std::string_view, char> entities[] = {
                {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
            bool matched = false;
            for (const auto& [name, ch] : entities) {
                if (raw.substr(i, name.size()) == name) {
                    made += ch;
                    i += name.size();
                    matched = true;
                    break;
                }
            }
            if (matched)
                continue;
            if (raw.substr(i, 6) == "&nbsp;") {
                made += ' ';
                i += 6;
                continue;
            }
        }
        made += c;
        ++i;
    }
    // Each line trimmed, empty lines at the ends gone.
    std::string out;
    for (const std::string_view line : splitLines(made)) {
        const std::string_view text = trimmed(line);
        if (text.empty())
            continue;
        if (!out.empty())
            out += '\n';
        out += text;
    }
    return out;
}

bool digits(std::string_view text, int& value)
{
    if (text.empty() || text.size() > 9)
        return false;
    value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    return true;
}

std::string pad(int value, std::size_t width)
{
    std::string made = std::to_string(value);
    if (made.size() < width)
        made.insert(0, width - made.size(), '0');
    return made;
}

// A timestamp as srt/vtt/ass write it (HH:MM:SS,mmm / MM:SS.mmm /
// H:MM:SS.cc), normalised to H:MM:SS.mmm (or MM:SS.mmm without hours).
bool timestamp(std::string_view token, std::string& made)
{
    token = trimmed(token);
    const std::size_t dot = token.find_last_of(".,");
    if (dot == std::string_view::npos)
        return false;
    int fraction = 0;
    const std::string_view fracText = token.substr(dot + 1);
    if (fracText.size() < 1 || fracText.size() > 3 || !digits(fracText, fraction))
        return false;
    for (std::size_t i = fracText.size(); i < 3; ++i)
        fraction *= 10;
    std::vector<int> parts;
    std::string_view rest = token.substr(0, dot);
    for (;;) {
        const std::size_t colon = rest.find(':');
        int part = 0;
        if (!digits(rest.substr(0, colon), part))
            return false;
        parts.push_back(part);
        if (colon == std::string_view::npos)
            break;
        rest = rest.substr(colon + 1);
    }
    if (parts.size() == 3) {
        if (parts[1] >= 60 || parts[2] >= 60)
            return false;
        made = std::to_string(parts[0]) + ":" + pad(parts[1], 2) + ":" + pad(parts[2], 2) + "." + pad(fraction, 3);
        return true;
    }
    if (parts.size() == 2) {
        if (parts[1] >= 60)
            return false;
        made = pad(parts[0], 2) + ":" + pad(parts[1], 2) + "." + pad(fraction, 3);
        return true;
    }
    return false;
}

// A timing line "start --> end ...": the label, or empty.
std::string timingLabel(std::string_view line)
{
    const std::size_t arrow = line.find("-->");
    if (arrow == std::string_view::npos)
        return {};
    std::string start;
    std::string end;
    std::string_view endText = trimmed(line.substr(arrow + 3));
    const std::size_t space = endText.find_first_of(" \t");
    if (!timestamp(line.substr(0, arrow), start) || !timestamp(endText.substr(0, space), end))
        return {};
    return start + " \xE2\x86\x92 " + end; // →
}

bool addEntry(Rows& out, std::string key, std::string text)
{
    if (text.empty())
        return true; // a timed entry with no words: passed over
    if (out.rows.size() >= rowsproto::kMaxSubtitleRows) {
        out.truncated = true;
        return false; // the rest is left off, and said
    }
    bool over = false;
    Row row;
    row.key = std::move(key);
    row.text = preview(text, rowsproto::kMaxSubtitleChars, over);
    out.truncated = out.truncated || over;
    out.rows.push_back(std::move(row));
    return true;
}

// srt and vtt: blocks of an optional number/id, a timing line, words.
bool parseCues(Kind kind, std::string_view utf8, Rows& out)
{
    const std::vector<std::string_view> lines = splitLines(utf8);
    std::size_t i = 0;
    if (kind == Kind::Vtt) {
        while (i < lines.size() && trimmed(lines[i]).empty())
            ++i;
        if (i >= lines.size() || !trimmed(lines[i]).starts_with("WEBVTT"))
            return false;
        ++i;
    }
    while (i < lines.size()) {
        // One block: up to the next blank line.
        std::size_t end = i;
        while (end < lines.size() && !trimmed(lines[end]).empty())
            ++end;
        if (end > i) {
            std::size_t at = i;
            const std::string_view first = trimmed(lines[at]);
            const bool skipped = kind == Kind::Vtt
                && (first == "NOTE" || first.starts_with("NOTE ") || first == "STYLE" || first == "REGION");
            if (!skipped) {
                std::string label = timingLabel(lines[at]);
                if (label.empty() && at + 1 < end) {
                    label = timingLabel(lines[at + 1]); // a number (srt) or a cue id (vtt) first
                    if (!label.empty())
                        ++at;
                }
                if (!label.empty()) {
                    std::string words;
                    for (std::size_t j = at + 1; j < end; ++j) {
                        if (!words.empty())
                            words += '\n';
                        words += lines[j];
                    }
                    if (!addEntry(out, label, subtitleText(words)))
                        return !out.rows.empty();
                }
            }
        }
        i = end + 1;
    }
    return !out.rows.empty();
}

bool parseAss(std::string_view utf8, Rows& out)
{
    // The [Events] Format line names the Dialogue fields; without one,
    // the usual order.
    std::vector<std::string> format = {"layer", "start", "end", "style", "name", "marginl", "marginr", "marginv",
        "effect", "text"};
    bool inEvents = false;
    for (const std::string_view raw : splitLines(utf8)) {
        const std::string_view line = trimmed(raw);
        if (line.starts_with("[")) {
            inEvents = line == "[Events]";
            continue;
        }
        if (!inEvents)
            continue;
        if (line.starts_with("Format:")) {
            format.clear();
            std::string_view rest = line.substr(7);
            for (;;) {
                const std::size_t comma = rest.find(',');
                std::string name(trimmed(rest.substr(0, comma)));
                std::transform(name.begin(), name.end(), name.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                format.push_back(std::move(name));
                if (comma == std::string_view::npos)
                    break;
                rest = rest.substr(comma + 1);
            }
            continue;
        }
        if (!line.starts_with("Dialogue:"))
            continue;
        // The fields, the last (the words) keeping its commas.
        std::vector<std::string_view> fields;
        std::string_view rest = line.substr(9);
        while (fields.size() + 1 < format.size()) {
            const std::size_t comma = rest.find(',');
            if (comma == std::string_view::npos)
                break;
            fields.push_back(rest.substr(0, comma));
            rest = rest.substr(comma + 1);
        }
        fields.push_back(rest);
        if (fields.size() < format.size())
            continue; // a damaged line: passed over
        std::string start;
        std::string end;
        std::string_view words;
        bool haveStart = false;
        bool haveEnd = false;
        for (std::size_t f = 0; f < format.size(); ++f) {
            if (format[f] == "start")
                haveStart = timestamp(fields[f], start);
            else if (format[f] == "end")
                haveEnd = timestamp(fields[f], end);
            else if (format[f] == "text")
                words = fields[f];
        }
        if (!haveStart || !haveEnd || words.empty())
            continue;
        // \N and \n are line breaks, \h a hard space. One pass
        // rewriting (\\N keeps its first backslash, then the break):
        // erasing one by one memmoves the tail every time.
        std::string text;
        text.reserve(words.size());
        for (std::size_t at = 0; at < words.size();) {
            if (words[at] == '\\' && at + 1 < words.size()
                && (words[at + 1] == 'N' || words[at + 1] == 'n' || words[at + 1] == 'h')) {
                text += words[at + 1] == 'h' ? ' ' : '\n';
                at += 2;
            } else {
                text += words[at];
                ++at;
            }
        }
        if (!addEntry(out, start + " \xE2\x86\x92 " + end, subtitleText(text)))
            return !out.rows.empty();
    }
    return !out.rows.empty();
}

bool parseLrc(std::string_view utf8, Rows& out)
{
    for (const std::string_view raw : splitLines(utf8)) {
        std::string_view line = trimmed(raw);
        std::vector<std::string> times;
        while (!line.empty() && line[0] == '[') {
            const std::size_t close = line.find(']');
            if (close == std::string_view::npos)
                break;
            std::string made;
            // [mm:ss] with an optional fraction; a metadata tag
            // ([ti:...], [offset:...]) is not a time.
            std::string_view token = line.substr(1, close - 1);
            if (token.find_first_of(".,") == std::string_view::npos)
                token = std::string_view(); // handled below by appending the fraction
            if (token.empty()) {
                std::string withFraction(line.substr(1, close - 1));
                withFraction += ".0";
                if (!timestamp(withFraction, made))
                    break;
            } else if (!timestamp(token, made)) {
                break;
            }
            times.push_back(std::move(made));
            line = trimmed(line.substr(close + 1));
        }
        if (times.empty())
            continue;
        const std::string words = subtitleText(line);
        for (const std::string& time : times) {
            if (!addEntry(out, time, words))
                return !out.rows.empty();
        }
    }
    return !out.rows.empty();
}

} // namespace

bool parseTextRows(Kind kind, std::string_view utf8, bool inputCut, Rows& out)
{
    out = {};
    out.kind = kind;
    out.inputCut = inputCut;
    if (utf8.starts_with("\xEF\xBB\xBF"))
        utf8.remove_prefix(3);
    if (inputCut) {
        if (kind == Kind::Json || kind == Kind::Jsonc)
            return false; // a cut JSON document is not parsed: the text face
        // The partial last line is dropped rather than read.
        const std::size_t lastBreak = utf8.rfind('\n');
        if (lastBreak == std::string_view::npos)
            return false;
        utf8 = utf8.substr(0, lastBreak + 1);
    }
    bool ok = false;
    switch (kind) {
    case Kind::Json:
    case Kind::Jsonc: ok = parseJson(kind, utf8, out); break;
    case Kind::Yaml: ok = parseYaml(utf8, out); break;
    case Kind::Srt:
    case Kind::Vtt: ok = parseCues(kind, utf8, out); break;
    case Kind::Ass: ok = parseAss(utf8, out); break;
    case Kind::Lrc: ok = parseLrc(utf8, out); break;
    }
    if (!ok) {
        out.rows.clear();
        out.lowConfidence = false;
        out.truncated = false;
    }
    out.inputCut = inputCut;
    return ok;
}

} // namespace ws::extract
