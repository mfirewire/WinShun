#pragma once

#include <QString>
#include <QStringView>

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Alternate spelling for ordinary name and content searches only. Never use
// this for file identity, path lookup, extensions or parsing the search
// syntax.
namespace ws::namefold {

// No key for an ordinary name, or for a query made up solely of characters
// that cannot participate. Chinese variants are opt-in.
std::string alternate(std::string_view name, bool chinese = false);
// Separate sparse table: only names whose Han characters actually change.
std::string chineseAlternate(std::string_view name);
std::string queryKey(std::string_view foldedLiteral, bool chinese = false);

// Both the byte scan and the UTF-16 highlighter use folded ASCII digits.
template <class Text> constexpr bool insideNumber(const Text& text, std::size_t at) noexcept
{
    const auto digit = [](auto c) { return c >= u'0' && c <= u'9'; };
    return at > 0 && at < static_cast<std::size_t>(text.size()) && digit(text[at - 1]) && digit(text[at]);
}

bool hasCircle(std::string_view text) noexcept;

// Called after the literal search missed. An empty key disables the fallback.
int score(std::string_view name, std::string_view literal, std::string_view folded, bool chinese = false);

// Offset and length in the original UTF-16 text, including combining marks.
std::optional<std::pair<qsizetype, qsizetype>> span(QStringView name, QStringView term, bool chinese = false);

// The whole text in its common spelling. `offsets`, if given, gets one entry
// per folded character (where it starts in the original) and a final entry
// for the end of the original.
QString foldText(QStringView text, bool chinese, std::vector<qsizetype>* offsets = nullptr);

// foldText one character at a time, for text that arrives in chunks: the
// characters fed through a Folder and flushed at the end come out exactly as
// foldText would have written them. A kana that a voicing mark could join
// is held back until the next character decides it.
class Folder {
public:
    // What one fed character turned into: nothing (held back, or a combining
    // mark dropped after a Latin letter), or up to four characters (a held
    // kana flushed, then a three-letter expansion such as ﬁ -> ffi).
    struct Expansion {
        std::array<char32_t, 4> chars {};
        int count = 0;
        // When a voicing mark joined the held kana: which of `chars` is the
        // joined syllable, the kana as it would stand unjoined, and the mark
        // as typed. joinIndex is -1 when nothing joined.
        int joinIndex = -1;
        char32_t joinBase = 0;
        char32_t joinMark = 0;
    };

    explicit Folder(bool chinese = false) : m_chinese(chinese) { }

    Expansion feed(char32_t c);
    // The held kana, if any, as it stands.
    Expansion flush();
    // An ASCII character went by outside feed() (a byte run): the held kana
    // first, then whether a combining mark after it would be dropped.
    Expansion noteAscii(char c);
    // The text broke here (an invalid byte, an unpaired surrogate): the held
    // kana first, and nothing joins across the break.
    Expansion breakRun();

private:
    void appendFolded(Expansion& out, char32_t c);

    bool m_chinese;
    char32_t m_pending = 0; // a kana a voicing mark could still join
    bool m_afterLatin = false; // a combining mark here would be dropped
};

// Every place `term` is in `text`, from `from` on, in order and not
// overlapping: f(start, length) in original UTF-16 units until it returns
// false. Literal places and folded places together, either in any case
// (Ωcafé finds ωcafe), the longer of the two where both start together;
// an explicitly typed spelling does
// not recognise a different one (x² does not find x₂, 髮 does not find 發)
// and a circled digit does not find part of a longer number.
void forEachSpan(QStringView text, QStringView term, bool chinese, qsizetype from,
    const std::function<bool(qsizetype, qsizetype)>& callback);

// Whether a character could fold to something else (or join, or be dropped):
// a superset test for skipping work, never for deciding a match.
bool isVariant(QChar c, bool chinese) noexcept;
// The same over UTF-8 bytes, at every byte position: false only when the
// decoded text holds no variant character at all, however malformed the
// bytes are. A variant character cut off by the end counts as present.
bool mayFold(std::string_view utf8, bool chinese) noexcept;

} // namespace ws::namefold
