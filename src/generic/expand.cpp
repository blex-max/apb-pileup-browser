#include "expand.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <memory_resource>
#include <string>
#include <vector>

#ifdef STDERR_DEBUG
#include <iostream>
#define CERR_DEBUG(msg) std::cerr << msg << std::endl;
#else
#define CERR_DEBUG(msg)
#endif

namespace pmr = std::pmr;

namespace {

using Arena = pmr::monotonic_buffer_resource;
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using usize = size_t;
using i8 = int8_t;
using i16 = int16_t;
using i32 = int32_t;
using i64 = int64_t;

enum class MacroType : u8 {
    Error,

    Tag,
    Flag,
};

struct Macro {
    MacroType type;
    std::string_view source;
    usize sourcePos;
    std::string_view expression;
    pmr::string expansion;
};

struct Parser {
    Arena& arena;
    std::string_view source;
    usize pos;
};

enum class FlagType : u16 {
    None = 0,

    ReadPaired = 1,
    ReadProperPair = 2,
    ReadUnmapped = 4,
    MateUnmapped = 8,
    ReadReverseStrand = 16,
    MateReverseStrand = 32,
    FirstInPair = 64,
    SecondInPair = 128,
    NotPrimaryAlignment = 256,
    QCFail = 512,
    Duplicate = 1024,
    SupplementaryAlignment = 2048,
};

struct Flag {
    bool negated = false;
    FlagType type = FlagType::None;
};

FlagType flag_for(char ch)
{
    // clang-format off
    switch (ch) {
        case 'A': return FlagType::ReadPaired;
        case 'B': return FlagType::ReadProperPair;
        case 'C': return FlagType::ReadUnmapped;
        case 'D': return FlagType::MateUnmapped;
        case 'E': return FlagType::ReadReverseStrand;
        case 'F': return FlagType::MateReverseStrand;
        case 'G': return FlagType::FirstInPair;
        case 'H': return FlagType::SecondInPair;
        case 'I': return FlagType::NotPrimaryAlignment;
        case 'J': return FlagType::QCFail;
        case 'K': return FlagType::Duplicate;
        case 'L': return FlagType::SupplementaryAlignment;
        default:  return FlagType::None;
    }
    // clang-format on
}

char to_char(FlagType flagType)
{
    // clang-format off
    switch (flagType) {
        case FlagType::ReadPaired:             return 'A';
        case FlagType::ReadProperPair:         return 'B';
        case FlagType::ReadUnmapped:           return 'C';
        case FlagType::MateUnmapped:           return 'D';
        case FlagType::ReadReverseStrand:      return 'E';
        case FlagType::MateReverseStrand:      return 'F';
        case FlagType::FirstInPair:            return 'G';
        case FlagType::SecondInPair:           return 'H';
        case FlagType::NotPrimaryAlignment:    return 'I';
        case FlagType::QCFail:                 return 'J';
        case FlagType::Duplicate:              return 'K';
        case FlagType::SupplementaryAlignment: return 'L';
        default:                               return 0;
    }
    // clang-format on
}

bool is_in_bounds(std::string_view source, usize pos)
{
    const bool result = (pos < source.size());
    return result;
}

bool is_whitespace(std::string_view source, usize pos)
{
    if (is_in_bounds(source, pos)) {
        const char val = source.at(pos);
        return (val == ' ' || val == '\n' || val == '\t' || val == '\r');
    }
    return false;
}

bool is_escaped(std::string_view source, usize pos)
{
    bool escaped = false;
    usize at = pos - 1;

    // NOTE: An odd number of preceding backslashes means the token is escaped.
    while (is_in_bounds(source, at) && source.at(at) == '\\') {
        escaped = !escaped;
        --at;
    }

    return escaped;
}

void parse_macro(Parser& parser, std::string_view macroStr, MacroType macroType, Macro& result)
{
    const usize macroStart = parser.pos;
    const usize tagLen = macroStr.size();
    const usize tagEnd = macroStart + tagLen - 1;

    if (is_in_bounds(parser.source, tagEnd)) {
        const std::string_view check = parser.source.substr(macroStart, tagLen);
        if (check != macroStr) {
            parser.pos += 1;
            return;
        }
        parser.pos += tagLen;
    }

    // Read macro body.
    const usize closeBracketPos = parser.source.find(')', parser.pos);
    if (closeBracketPos == std::string_view::npos) {
        return;
    }
    const usize exprStart = parser.pos;
    const usize exprLen = closeBracketPos - exprStart;
    parser.pos = closeBracketPos + 1;

    result.type = macroType;
    result.source = parser.source.substr(macroStart, parser.pos - macroStart);
    result.sourcePos = macroStart;
    result.expression = parser.source.substr(exprStart, exprLen);
}

pmr::vector<Macro> find_macros(Parser& parser)
{
    const std::string_view source = parser.source;
    pmr::vector<Macro> macros{ &parser.arena };

    while (parser.pos < source.size()) {
        // Find the next occurrence of '@' token in input string.
        // NOTE: No attempt is made to check if the macro is within a quoted string.
        parser.pos = source.find('@', parser.pos);
        if (parser.pos == std::string_view::npos) {
            break;
        }

        // Skip escaped tokens and tokens not preceded by whitespace.
        if (is_escaped(source, parser.pos) || !is_whitespace(source, parser.pos - 1)
            || !is_in_bounds(source, parser.pos + 1)) {
            ++parser.pos;
            continue;
        }

        const char peek = source.at(parser.pos + 1);
        Macro macro{};
        macro.type = MacroType::Error;

        switch (peek) {
            case 't': {
                parse_macro(parser, "@tag(", MacroType::Tag, macro);
            } break;

            case 'f': {
                parse_macro(parser, "@flag(", MacroType::Flag, macro);
            } break;

            default: {
                ++parser.pos;
                continue;
            }
        }

        if (macro.type != MacroType::Error) {
            macros.push_back(macro);
        }
    }

    return macros;
}

pmr::string expand_tag_macro(Arena& arena, Macro& macro)
{
    usize pos = 0;
    pmr::string expansion{ &arena };

    // TODO: Allow matched quotation marks in macro body e.g. `@tag('XY')`.
    const bool hasSingleQuote = macro.expression.find('\'', pos) != std::string_view::npos;
    const bool hasDoubleQuote = macro.expression.find('"', pos) != std::string_view::npos;
    if (hasSingleQuote || hasDoubleQuote) {
        macro.type = MacroType::Error;
        return expansion;
    }

    expansion += fmt::format("tags ->> '$.{}'", macro.expression);

    return expansion;
}

pmr::string expand_flag_macro(Arena& arena, Macro& macro)
{
    usize pos = 0;
    pmr::string expansion{ &arena };
    pmr::vector<Flag> flags{ &arena };
    Flag currentFlag{};

    while (is_in_bounds(macro.expression, pos)) {
        switch (char val = macro.expression.at(pos); val) {
            case ' ':
            case '\n':
            case '\t':
            case '\r':
                break; // ignore whitespace

            case '!': {
                currentFlag.negated = !currentFlag.negated;
            } break;

            case ',': {
                if (currentFlag.type == FlagType::None) {
                    // Unexpected comma: no preceding flag name.
                    macro.type = MacroType::Error;
                    return expansion;
                }
                flags.push_back(currentFlag);
                currentFlag = {};
            } break;

            default: {
                if (currentFlag.type != FlagType::None) {
                    // NOTE: Only single-character flag names are supported.
                    macro.type = MacroType::Error;
                    return expansion;
                }
                currentFlag.type = flag_for(val);
            } break;
        }
        ++pos;
    }

    if (currentFlag.type != FlagType::None) {
        flags.push_back(currentFlag);
    }

    if (!flags.empty()) {
        bool first = true;
        for (Flag flag : flags) {
            if (first) {
                first = false;
            } else {
                expansion += " AND ";
            }
            expansion += fmt::format("(flag & {}) = {}", (u16)flag.type, flag.negated ? 0 : 1);
        }
    }

    return expansion;
}

} // namespace

std::string apb_expand_macros(std::string_view source)
{
    std::byte storage[16 * 1024];
    Arena arena{ storage, sizeof storage };

    Parser parser{ .arena = arena, .source = source, .pos = 0 };
    pmr::vector<Macro> macros = find_macros(parser);

    pmr::string temp{ &arena };
    temp.reserve(source.size() * 2);

    usize sourcePos = 0;
    for (Macro& macro : macros) {
        switch (macro.type) {
            case MacroType::Error:
                continue;

            case MacroType::Tag: {
                macro.expansion = expand_tag_macro(parser.arena, macro);
            } break;

            case MacroType::Flag: {
                macro.expansion = expand_flag_macro(parser.arena, macro);
            } break;
        }

        if (macro.type == MacroType::Error) {
            // Macro could not be expanded (invalid syntax).
            continue;
        }

        const usize start = macro.sourcePos;
        const usize end = start + macro.source.size();

        temp += source.substr(sourcePos, start - sourcePos);
        temp += macro.expansion;
        sourcePos = end;
    }

    temp += source.substr(sourcePos, source.size() - sourcePos);

    return std::string(temp.data(), temp.size());
}

#ifndef DOCTEST_CONFIG_DISABLE

#include "doctest.h"

TEST_CASE("@flag macro expands to SQL bitmask")
{
    SUBCASE(R"txt( `@flag(A)` -> `(flag & 1) = 1` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A);)txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 1;)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( `@flag(!A)` -> `(flag & 1) = 0` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(!A);)txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 0;)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( `@flag(A, B)` -> `(flag & 1) = 1 AND (flag & 2) = 1` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A, B);)txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 1 AND (flag & 2) = 1;)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( `@flag(!A, !B)` -> `(flag & 1) = 0 AND (flag & 2) = 0` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(!A, !B);)txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 0 AND (flag & 2) = 0;)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( `@flag(A, !B)` -> `(flag & 1) = 1 AND (flag & 2) = 0` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A, !B))txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 1 AND (flag & 2) = 0)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( `@flag(A, !B, !C)` -> `(flag & 1) = 1 AND (flag & 2) = 0 AND (flag & 4) = 0` )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A, !B, !C))txt";
        constexpr std::string_view expected
            = R"txt(WHERE (flag & 1) = 1 AND (flag & 2) = 0 AND (flag & 4) = 0)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE(R"txt( edge case: double negation has logical behaviour )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(!!A);)txt";
        constexpr std::string_view expected = R"txt(WHERE (flag & 1) = 1;)txt";
        CHECK(apb_expand_macros(input) == expected);
    }
}

TEST_CASE("@flag macro invalid usage")
{
    SUBCASE(R"txt( `@flag(A, !A)` invalid - conflicting flags )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A, !A))txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE(R"txt( `@flag(A, B, !A)` invalid - non-sequential conflicting flags )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag(A, B, !A))txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE(R"txt( whitespace before @flag body is not allowed )txt")
    {
        constexpr std::string_view input = R"txt(WHERE @flag (A))txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE("@ prefix mandatory")
    {
        constexpr std::string_view input = R"txt(WHERE flag(A);)txt";
        CHECK(apb_expand_macros(input) == input);
    }
}

TEST_CASE("@tag macro expands to SQLite JSON subcomponent extraction")
{
    SUBCASE("single-character tag body")
    {
        constexpr std::string_view expected = R"txt(WHERE tags ->> '$.X' IS 'sample1';)txt";
        constexpr std::string_view input = R"txt(WHERE @tag(X) IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE("multi-character tag body")
    {
        constexpr std::string_view expected = R"txt(WHERE tags ->> '$.RG' IS 'sample1';)txt";
        constexpr std::string_view input = R"txt(WHERE @tag(RG) IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE("matched single quotes in tag body are ignored")
    {
        constexpr std::string_view expected = R"txt(WHERE tags ->> '$.RG' IS 'sample1';)txt";
        constexpr std::string_view input = R"txt(WHERE @tag('RG') IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == expected);
    }

    SUBCASE("matched double quotes in tag body are ignored")
    {
        constexpr std::string_view expected = R"txt(WHERE tags ->> '$.RG' IS 'sample1';)txt";
        constexpr std::string_view input = R"txt(WHERE @tag("RG") IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == expected);
    }
}

TEST_CASE("@tag macro invalid usage")
{
    SUBCASE("whitespace before @tag body is not allowed")
    {
        constexpr std::string_view input = R"txt(WHERE @tag  (RG) IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE("@ prefix mandatory")
    {
        constexpr std::string_view input = R"txt(WHERE tag(RG) IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE("empty tag body not allowed")
    {
        constexpr std::string_view input = R"txt(WHERE tag() IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE("unmatched single quotes in tag body are not allowed")
    {
        constexpr std::string_view input = R"txt(WHERE @tag('RG) IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == input);
    }

    SUBCASE("unmatched double quotes in tag body are not allowed")
    {
        constexpr std::string_view input = R"txt(WHERE @tag(RG") IS 'sample1';)txt";
        CHECK(apb_expand_macros(input) == input);
    }
}

TEST_CASE("is_escaped matches escaped characters")
{
    SUBCASE(R"txt( single backslash escape )txt")
    {
        constexpr std::string_view input = R"txt(\@)txt";
        CHECK(is_escaped(input, 1) == true);
    }

    SUBCASE(R"txt( double backslash non-escape )txt")
    {
        constexpr std::string_view input = R"txt(\\@)txt";
        CHECK(is_escaped(input, 2) == false);
    }

    SUBCASE(R"txt( triple backslash escape )txt")
    {
        constexpr std::string_view input = R"txt(\\\@)txt";
        CHECK(is_escaped(input, 3) == true);
    }

    SUBCASE(R"txt( quadruple backslash non-escape )txt")
    {
        constexpr std::string_view input = R"txt(\\\\@)txt";
        CHECK(is_escaped(input, 4) == false);
    }

    SUBCASE(R"txt( no backslash non-escape )txt")
    {
        constexpr std::string_view input = R"txt(@)txt";
        CHECK(is_escaped(input, 0) == false);
    }

    SUBCASE(R"txt( whitespace after backslash non-escape )txt")
    {
        constexpr std::string_view input = R"txt(\ @)txt";
        CHECK(is_escaped(input, 2) == false);
    }
}

#endif // DOCTEST_CONFIG_DISABLE
