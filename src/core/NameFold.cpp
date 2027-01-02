#include "NameFold.h"

#include "Kana.h"
#include "Pinyin.h"
#include "TextUtil.h"
#include "Wtf8.h"

#include <algorithm>
#include <array>
#include <vector>

#include <windows.h>

namespace ws::namefold {
namespace {

// Only decimal circled numbers. Similar blocks also contain parenthesized
// text, unit symbols and circled ideographs which must keep their meaning.
constexpr int circled(QChar c) noexcept
{
    const auto u = c.unicode();
    if (u == u'⓪' || u == u'⓿')
        return 0;
    if (u >= u'①' && u <= u'⑳')
        return u - u'①' + 1;
    if (u >= u'⓫' && u <= u'⓴')
        return u - u'⓫' + 11;
    if (u >= u'⓵' && u <= u'⓾')
        return u - u'⓵' + 1;
    if (u >= u'❶' && u <= u'➓')
        return (u - u'❶') % 10 + 1; // three sets of dingbats
    if (u >= u'㉑' && u <= u'㉟')
        return u - u'㉑' + 21;
    if (u >= u'㊱' && u <= u'㊿')
        return u - u'㊱' + 36;
    return -1;
}

constexpr bool circleBlock(unsigned char first, unsigned char second) noexcept
{
    return (first == 0xe2 && (second == 0x91 || second == 0x93 || second == 0x9d || second == 0x9e))
        || (first == 0xe3 && (second == 0x89 || second == 0x8a));
}

constexpr int scriptDigit(QChar c) noexcept
{
    const auto u = c.unicode();
    if (u >= u'₀' && u <= u'₉')
        return u - u'₀';
    if (u >= u'⁴' && u <= u'⁹')
        return u - u'⁰';
    switch (u) {
    case u'⁰': return 0;
    case u'¹': return 1;
    case u'²': return 2;
    case u'³': return 3;
    default: return -1;
    }
}

// Use one common spelling in both directions, including mixed-script names.
// Mapping simplified text to a single traditional spelling loses e.g. 髮 in 发.
// One NLS call on first use, never one per name or per keystroke.
QChar simplified(QChar c)
{
    if (!pinyin::isHan(c.unicode()))
        return c;
    static const auto table = [] {
        constexpr int count = pinyin::kLastHan - pinyin::kFirstHan + 1;
        std::array<wchar_t, count> source, mapped;
        for (int i = 0; i < count; ++i)
            source[i] = static_cast<wchar_t>(pinyin::kFirstHan + i);
        if (LCMapStringEx(L"zh-CN", LCMAP_SIMPLIFIED_CHINESE, source.data(), count, mapped.data(), count,
                nullptr, nullptr, 0) != count)
            return source;
        // Windows leaves these characters unchanged even in 後臺 and 關於.
        mapped[u'後' - pinyin::kFirstHan] = L'后';
        mapped[u'於' - pinyin::kFirstHan] = L'于';
        return mapped;
    }();
    return QChar(table[c.unicode() - pinyin::kFirstHan]);
}

bool changesHan(std::string_view name)
{
    for (std::size_t i = text::findFirstNonAscii(name.data(), name.size()); i + 2 < name.size(); ++i) {
        const auto first = static_cast<unsigned char>(name[i]);
        if (first < 0xe4 || first > 0xe9)
            continue;
        const QChar c(static_cast<char16_t>(((first & 15) << 12) | ((name[i + 1] & 63) << 6) | (name[i + 2] & 63)));
        if (simplified(c) != c)
            return true;
        i += 2;
    }
    return false;
}

// Limit canonical decomposition to Latin letters. A compatibility
// decomposition of the whole string would also turn e.g. xⁿ into xn.
QString latin(QChar c)
{
    switch (c.toLower().unicode()) {
    case u'ß': return QStringLiteral("ss");
    case u'æ': return QStringLiteral("ae");
    case u'œ': return QStringLiteral("oe");
    case u'ł': return QStringLiteral("l");
    case u'ø': return QStringLiteral("o");
    case u'đ': return QStringLiteral("d");
    case u'ı': return QStringLiteral("i");
    default: return QString(c.toLower());
    }
}

QStringView spelling(QChar c)
{
    if (c >= u'\ufb00' && c <= u'\ufb06') {
        static constexpr QStringView ligatures[] = {u"ff", u"fi", u"fl", u"ffi", u"ffl", u"st", u"st"};
        return ligatures[c.unicode() - 0xfb00];
    }
    if (c < u'À' || (c >= u'\u0250' && c < u'\u1e00') || c > u'\u1eff')
        return {};
    // Latin-1, Extended A/B and Extended Additional. Compute each spelling
    // once, including recursive decompositions such as Ấ and Ǽ.
    static const auto table = [] {
        std::array<QString, 0x250 + 0x100> values;
        for (std::size_t i = 0; i < values.size(); ++i) {
            const QChar ch(static_cast<char16_t>(i < 0x250 ? i : i - 0x250 + 0x1e00));
            if (ch.script() == QChar::Script_Latin)
                values[i] = latin(QString(ch).normalized(QString::NormalizationForm_D).front());
        }
        return values;
    }();
    return table[c.unicode() < 0x250 ? c.unicode() : c.unicode() - 0x1e00 + 0x250];
}

QString fold(QStringView text, bool chinese, std::vector<qsizetype>* offsets = nullptr)
{
    QString out;
    out.reserve(text.size());
    bool afterLatin = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const auto start = i;
        QChar c = text[i];
        if (afterLatin && c >= u'\u0300' && c <= u'\u036f' && c.combiningClass() != 0)
            continue;
        if ((c >= u'Ａ' && c <= u'Ｚ') || (c >= u'ａ' && c <= u'ｚ') || (c >= u'０' && c <= u'９'))
            c = QChar(static_cast<char16_t>(c.unicode() - 0xfee0));
        if (c >= u'A' && c <= u'Z')
            c = c.toLower();
        if (kana::isKana(c.unicode())) {
            const auto joined = i + 1 < text.size() ? kana::joined(c.unicode(), text[i + 1].unicode()) : char16_t {};
            c = QChar(joined ? joined : kana::katakana(c.unicode()));
            if (joined)
                ++i;
        }
        if (const int digit = scriptDigit(c); digit >= 0)
            c = QChar(static_cast<char16_t>(u'0' + digit));
        if (chinese)
            c = simplified(c);
        const QStringView mapped = spelling(c);
        afterLatin = !mapped.isEmpty() || (c >= u'a' && c <= u'z');
        if (const int n = circled(c); n >= 0) {
            if (n >= 10)
                out.append(QChar(static_cast<char16_t>(u'0' + n / 10)));
            out.append(QChar(static_cast<char16_t>(u'0' + n % 10)));
        } else if (mapped.isEmpty())
            out.append(c);
        else
            out.append(mapped);
        if (offsets)
            offsets->resize(static_cast<std::size_t>(out.size()), start);
    }
    if (offsets)
        offsets->push_back(text.size());
    return out;
}

bool mayChange(std::string_view name) noexcept
{
    // Keep ordinary ASCII and CJK names out of the sparse search table.
    for (std::size_t i = text::findFirstNonAscii(name.data(), name.size()); i + 1 < name.size(); ++i) {
        const auto a = static_cast<unsigned char>(name[i]);
        const auto b = static_cast<unsigned char>(name[i + 1]);
        if ((a == 0xc2 && (b == 0xb9 || b == 0xb2 || b == 0xb3)) || (a == 0xe2 && (b == 0x81 || b == 0x82)))
            return true; // superscript and subscript digits
        if (circleBlock(a, b))
            return true;
        if (a == 0xe3 && b >= 0x81 && b <= 0x83)
            return true; // hiragana and katakana
        if ((a >= 0xc3 && a <= 0xc9) || a == 0xcc || a == 0xcd || (a == 0xe1 && b >= 0xb8 && b <= 0xbb))
            return true;
        // Presentation ligatures and full-width alphanumerics. The exact
        // check below keeps full-width punctuation out of the table.
        if (a == 0xef && (b == 0xac || b == 0xbc || b == 0xbd || b == 0xbe))
            return true;
    }
    return false;
}

} // namespace

bool hasCircle(std::string_view text) noexcept
{
    for (std::size_t i = text::findFirstNonAscii(text.data(), text.size()); i + 2 < text.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(text[i + 1]);
        if (!circleBlock(a, b))
            continue;
        const auto c = static_cast<unsigned char>(text[i + 2]);
        const auto code = static_cast<char16_t>(((a & 15) << 12) | ((b & 63) << 6) | (c & 63));
        if (circled(QChar(code)) >= 0)
            return true;
    }
    return false;
}

std::string chineseAlternate(std::string_view input)
{
    return changesHan(input) ? wtf8::fromUtf16(wtf8::view(fold(wtf8::toQString(input), true))) : std::string();
}

std::string alternate(std::string_view input, bool chinese)
{
    if (!mayChange(input) && !(chinese && changesHan(input)))
        return {};
    auto folded = wtf8::fromUtf16(wtf8::view(fold(wtf8::toQString(input), chinese)));
    if (text::equalsFolded(input, folded))
        return {};
    return folded;
}

std::string queryKey(std::string_view literal, bool chinese)
{
    if (mayChange(literal) || (chinese && pinyin::hasHan(literal)))
        return wtf8::fromUtf16(wtf8::view(fold(wtf8::toQString(literal), chinese)));
    if (std::ranges::any_of(literal, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }))
        return std::string(literal);
    return {};
}

int score(std::string_view name, std::string_view literal, std::string_view folded, bool chinese)
{
    if (folded.empty())
        return -1;
    const auto other = alternate(name, chinese);
    if (other.empty() && literal == folded)
        return -1;
    const auto candidate = other.empty() ? name : std::string_view(other);
    for (auto pos = text::findFolded(candidate, folded); pos != text::npos;
         pos = text::findFolded(candidate, folded, pos + 1)) {
        const bool left = insideNumber(candidate, pos);
        const bool right = insideNumber(candidate, pos + folded.size());
        // When both sides changed, the shared key is only a candidate:
        // 發 and 髮 both map to 发, just as ² and ₂ both map to 2.
        if (!other.empty() && (literal != folded || ((left || right) && hasCircle(name)))) {
            const auto original = wtf8::toQString(name);
            const auto hit = span(original, wtf8::toQString(literal), chinese);
            if (!hit)
                return -1;
            return hit->first != 0 ? 1 : hit->second == original.size() ? 3 : 2;
        }
        // A circled query must not match part of a year or serial number.
        // Only check the three-byte character at the relevant edge.
        if (literal.size() >= 3 && literal != folded
            && ((left && hasCircle(literal.substr(0, 3))) || (right && hasCircle(literal.substr(literal.size() - 3)))))
            continue;
        // Below even an interior literal hit (4), above no hit.
        return pos != 0 ? 1 : candidate.size() == folded.size() ? 3 : 2;
    }
    return -1;
}

std::optional<std::pair<qsizetype, qsizetype>> span(QStringView name, QStringView term, bool chinese)
{
    const auto variant = [chinese](QChar c) {
        return (c >= u'À' && c <= u'\u036f') || (c >= u'\u1e00' && c <= u'\u1eff')
            || (c >= u'\ufb00' && c <= u'\ufb06') || (c >= u'０' && c <= u'ｚ') || circled(c) >= 0
            || scriptDigit(c) >= 0 || kana::isKana(c.unicode()) || (chinese && simplified(c) != c);
    };
    if (term.isEmpty() || (std::ranges::none_of(name, variant) && std::ranges::none_of(term, variant)))
        return std::nullopt;
    std::vector<qsizetype> offsets;
    const QString folded = fold(name, chinese, &offsets);
    std::vector<qsizetype> termOffsets;
    const QString needle = fold(term, chinese, &termOffsets);
    const auto conflicts = [&](qsizetype start) {
        for (qsizetype i = 0; i < needle.size(); ++i) {
            const QChar a = term[termOffsets[i]];
            const QChar b = name[offsets[start + i]];
            if (a == b || a == needle[i] || b == needle[i])
                continue;
            // Plain digits (including full-width) bridge different styles.
            // Preserve explicitly typed positions and distinct traditional
            // characters, even if the two share a plain spelling.
            if (chinese && pinyin::isHan(needle[i].unicode()))
                return true;
            if ((scriptDigit(a) >= 0 && (scriptDigit(b) >= 0 || circled(b) >= 0))
                || (scriptDigit(b) >= 0 && circled(a) >= 0))
                return true;
        }
        return false;
    };
    const auto splitsNumber = [&](qsizetype at, QChar edge) {
        if (!insideNumber(folded, at))
            return false;
        const auto before = offsets[at - 1];
        const auto after = offsets[at];
        if (before == after)
            return true; // between the two digits supplied by a single ⑩
        // ① should skip the 1 in 2021. Adjacent circles like ①②③
        // already delimit separate numbers, even across different styles.
        return circled(edge) >= 0 && circled(name[before]) < 0 && circled(name[after]) < 0;
    };
    for (auto start = folded.indexOf(needle); start >= 0; start = folded.indexOf(needle, start + 1)) {
        auto end = start + needle.size();
        if (splitsNumber(start, term.front()) || splitsNumber(end, term.back()) || conflicts(start))
            continue;
        const auto first = offsets[start];
        while (end < folded.size() && offsets[end] == offsets[end - 1])
            ++end; // a single ß can supply two positions
        return std::pair {first, offsets[end] - first};
    }
    return std::nullopt;
}

QString foldText(QStringView text, bool chinese, std::vector<qsizetype>* offsets)
{
    return fold(text, chinese, offsets);
}

namespace {

// A kana a following voicing mark could join, in any of its spellings:
// か, カ and ｶ all wait for the mark that would make ガ.
bool joinable(char32_t c) noexcept
{
    if (c > 0xFFFF)
        return false;
    const auto u = static_cast<char16_t>(c);
    return kana::joined(u, u'\u3099') != 0 || kana::joined(u, u'\u309a') != 0 || kana::joined(u, u'ﾞ') != 0
        || kana::joined(u, u'ﾟ') != 0;
}

} // namespace

// One character as fold() writes it, when no voicing mark is in play: the
// same steps in the same order, so the stream and the whole agree.
void Folder::appendFolded(Expansion& out, char32_t c)
{
    if (m_afterLatin && c >= 0x0300 && c <= 0x036F && QChar(static_cast<char16_t>(c)).combiningClass() != 0)
        return;
    char32_t v = c;
    if ((v >= 0xFF21 && v <= 0xFF3A) || (v >= 0xFF41 && v <= 0xFF5A) || (v >= 0xFF10 && v <= 0xFF19))
        v -= 0xFEE0;
    if (v >= U'A' && v <= U'Z')
        v += U'a' - U'A';
    if (v <= 0xFFFF && kana::isKana(static_cast<char16_t>(v)))
        v = kana::katakana(static_cast<char16_t>(v));
    if (v <= 0xFFFF) {
        if (const int digit = scriptDigit(QChar(static_cast<char16_t>(v))); digit >= 0)
            v = static_cast<char32_t>(U'0' + digit);
    }
    if (m_chinese && v <= 0xFFFF)
        v = simplified(QChar(static_cast<char16_t>(v))).unicode();
    const QStringView mapped = v <= 0xFFFF ? spelling(QChar(static_cast<char16_t>(v))) : QStringView();
    m_afterLatin = !mapped.isEmpty() || (v >= U'a' && v <= U'z');
    const auto append = [&out](char32_t ch) {
        if (out.count < static_cast<int>(out.chars.size()))
            out.chars[static_cast<std::size_t>(out.count++)] = ch;
    };
    if (v <= 0xFFFF) {
        if (const int n = circled(QChar(static_cast<char16_t>(v))); n >= 0) {
            if (n >= 10)
                append(static_cast<char32_t>(U'0' + n / 10));
            append(static_cast<char32_t>(U'0' + n % 10));
            return;
        }
    }
    if (mapped.isEmpty()) {
        append(v);
    } else {
        for (const QChar ch : mapped)
            append(ch.unicode());
    }
}

Folder::Expansion Folder::feed(char32_t c)
{
    Expansion out;
    if (m_pending != 0) {
        const char16_t joined
            = c <= 0xFFFF ? kana::joined(static_cast<char16_t>(m_pending), static_cast<char16_t>(c)) : char16_t {0};
        if (joined != 0) {
            out.chars[0] = joined;
            out.count = 1;
            out.joinIndex = 0;
            out.joinBase = kana::katakana(static_cast<char16_t>(m_pending));
            out.joinMark = c;
            m_pending = 0;
            m_afterLatin = false;
            return out;
        }
        appendFolded(out, m_pending);
        m_pending = 0;
    }
    if (joinable(c)) {
        m_pending = c;
        // Not a Latin letter, whatever came before: a combining mark after
        // the kana stands (aカ and a mark is not a with a mark).
        m_afterLatin = false;
        return out;
    }
    appendFolded(out, c);
    return out;
}

Folder::Expansion Folder::flush()
{
    Expansion out;
    if (m_pending != 0) {
        appendFolded(out, m_pending);
        m_pending = 0;
    }
    return out;
}

Folder::Expansion Folder::noteAscii(char c)
{
    Expansion out = flush();
    m_afterLatin = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    return out;
}

Folder::Expansion Folder::breakRun()
{
    Expansion out = flush();
    m_afterLatin = false;
    return out;
}

bool isVariant(QChar c, bool chinese) noexcept
{
    const char16_t u = c.unicode();
    return u == 0x00B2 || u == 0x00B3 || u == 0x00B9 // ² ³ ¹
        || (u >= 0x00C0 && u <= 0x024F) // Latin letters with a plain spelling
        || (u >= 0x0300 && u <= 0x036F) // combining marks, dropped after Latin
        || (u >= 0x1E00 && u <= 0x1EFF)
        || (u >= 0x2070 && u <= 0x2079) || (u >= 0x2080 && u <= 0x2089) // script digits
        || (u >= 0x2460 && u <= 0x24FF) || (u >= 0x2776 && u <= 0x2793) // circled numbers
        || (u >= 0x3041 && u <= 0x30FE) // kana, voicing marks among them
        || (u >= 0x3251 && u <= 0x32BF)
        || (u >= 0xFB00 && u <= 0xFB06) // ligatures
        || (u >= 0xFF10 && u <= 0xFF5A) // full-width digits and letters
        || (u >= 0xFF66 && u <= 0xFF9F) // half-width kana
        || (chinese && u >= 0x4E00 && u <= 0x9FFF);
}

bool mayFold(std::string_view utf8, bool chinese) noexcept
{
    // Every byte position is tried as a character's first byte: in malformed
    // bytes a variant character can start where a skipping scan would not
    // look (E5 41 E5 9C 96 is a replacement, an A and 圖). The second byte,
    // when there is one, must be one the character could have; a lead byte
    // cut off by the end counts, as the rest may be in the next window.
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        const auto a = static_cast<unsigned char>(utf8[i]);
        if (a < 0x80)
            continue;
        const int second = i + 1 < utf8.size() ? static_cast<unsigned char>(utf8[i + 1]) : -1;
        const bool continuation = second >= 0x80 && second <= 0xBF;
        bool lead = false;
        bool secondFits = false;
        if (a == 0xC2) {
            lead = true;
            secondFits = second == 0xB2 || second == 0xB3 || second == 0xB9;
        } else if (a >= 0xC3 && a <= 0xCD) { // Latin spellings, combining marks
            lead = true;
            secondFits = continuation;
        } else if (a == 0xE1) {
            lead = true;
            secondFits = second >= 0xB8 && second <= 0xBB;
        } else if (a == 0xE2) { // script digits, circled numbers
            lead = true;
            secondFits = second == 0x81 || second == 0x82 || (second >= 0x91 && second <= 0x93) || second == 0x9D
                || second == 0x9E;
        } else if (a == 0xE3) { // kana, circled numbers past twenty
            lead = true;
            secondFits = (second >= 0x81 && second <= 0x83) || second == 0x89 || second == 0x8A;
        } else if (chinese && a >= 0xE4 && a <= 0xE9) { // Han, U+4E00 to U+9FFF
            lead = true;
            secondFits = continuation;
        } else if (a == 0xEF) { // ligatures, full- and half-width
            lead = true;
            secondFits = second == 0xAC || second == 0xBC || second == 0xBD || second == 0xBE;
        }
        if (lead && (second < 0 || secondFits))
            return true;
    }
    return false;
}

void forEachSpan(QStringView text, QStringView term, bool chinese, qsizetype from,
    const std::function<bool(qsizetype, qsizetype)>& callback)
{
    if (term.isEmpty() || from > text.size())
        return;
    from = std::max<qsizetype>(from, 0);
    // Folding is not a substring homomorphism (カ is in ガ only literally,
    // cafe is in café only folded), so both kinds of place are gathered and
    // merged. With no variant character on either side the folded places
    // are the literal ones, and the text is not folded at all. The folded
    // search is case-insensitive too: folding leaves a non-Latin case pair
    // as typed (Ω/ω), and one word can mix the two (Ωcafé finds ωcafe);
    // case folding changes no length, so the offsets and the checks below
    // still line up character for character.
    const bool useFolded = std::ranges::any_of(text, [&](QChar c) { return isVariant(c, chinese); })
        || std::ranges::any_of(term, [&](QChar c) { return isVariant(c, chinese); });
    QString folded;
    QString needle;
    std::vector<qsizetype> offsets;
    std::vector<qsizetype> termOffsets;
    if (useFolded) {
        folded = fold(text, chinese, &offsets);
        needle = fold(term, chinese, &termOffsets);
    }
    // The conflict and number-boundary checks of span(), per place.
    const auto conflicts = [&](qsizetype start) {
        for (qsizetype i = 0; i < needle.size(); ++i) {
            const QChar a = term[termOffsets[static_cast<std::size_t>(i)]];
            const QChar b = text[offsets[static_cast<std::size_t>(start + i)]];
            if (a == b || a == needle[i] || b == needle[i])
                continue;
            if (chinese && pinyin::isHan(needle[i].unicode()))
                return true;
            if ((scriptDigit(a) >= 0 && (scriptDigit(b) >= 0 || circled(b) >= 0))
                || (scriptDigit(b) >= 0 && circled(a) >= 0))
                return true;
        }
        return false;
    };
    const auto splitsNumber = [&](qsizetype at, QChar edge) {
        if (!insideNumber(folded, at))
            return false;
        const auto before = offsets[static_cast<std::size_t>(at - 1)];
        const auto after = offsets[static_cast<std::size_t>(at)];
        if (before == after)
            return true; // between the two digits supplied by a single ⑩
        return circled(edge) >= 0 && circled(text[before]) < 0 && circled(text[after]) < 0;
    };
    struct Place {
        qsizetype start;
        qsizetype end;
    };
    qsizetype foldSearch = 0;
    std::optional<Place> rawNext;
    bool rawDone = !useFolded || needle.isEmpty();
    const auto nextRaw = [&]() -> std::optional<Place> {
        for (auto start = folded.indexOf(needle, foldSearch, Qt::CaseInsensitive); start >= 0;
            start = folded.indexOf(needle, foldSearch, Qt::CaseInsensitive)) {
            foldSearch = start + 1;
            auto end = start + needle.size();
            if (splitsNumber(start, term.front()) || splitsNumber(end, term.back()) || conflicts(start))
                continue;
            const auto first = offsets[static_cast<std::size_t>(start)];
            while (end < folded.size()
                && offsets[static_cast<std::size_t>(end)] == offsets[static_cast<std::size_t>(end - 1)])
                ++end; // a single ß can supply two positions
            return Place {first, offsets[static_cast<std::size_t>(end)]};
        }
        return std::nullopt;
    };
    // The next folded place at or after `threshold`, the longest of those
    // starting together (s in ß is found at both folded positions).
    const auto nextFolded = [&](qsizetype threshold) -> std::optional<Place> {
        std::optional<Place> best;
        for (;;) {
            if (!rawNext && !rawDone) {
                rawNext = nextRaw();
                rawDone = !rawNext.has_value();
            }
            if (!rawNext)
                return best;
            if (rawNext->start < threshold) {
                rawNext.reset();
                continue;
            }
            if (!best) {
                best = rawNext;
                rawNext.reset();
                continue;
            }
            if (rawNext->start == best->start) {
                best->end = std::max(best->end, rawNext->end);
                rawNext.reset();
                continue;
            }
            return best;
        }
    };
    qsizetype literalAt = text.indexOf(term, from, Qt::CaseInsensitive);
    std::optional<Place> foldedPlace;
    qsizetype threshold = from;
    for (;;) {
        if (literalAt >= 0 && literalAt < threshold)
            literalAt = text.indexOf(term, threshold, Qt::CaseInsensitive);
        if (!foldedPlace)
            foldedPlace = nextFolded(threshold);
        if (foldedPlace && foldedPlace->start < threshold) {
            foldedPlace.reset();
            continue;
        }
        if (literalAt < 0 && !foldedPlace)
            return;
        Place place;
        if (foldedPlace && (literalAt < 0 || foldedPlace->start < literalAt)) {
            place = *foldedPlace;
            foldedPlace.reset();
        } else if (foldedPlace && foldedPlace->start == literalAt) {
            place = {literalAt, std::max(literalAt + term.size(), foldedPlace->end)};
            foldedPlace.reset();
        } else {
            place = {literalAt, literalAt + term.size()};
        }
        if (!callback(place.start, place.end - place.start))
            return;
        threshold = place.end;
    }
}

} // namespace ws::namefold
