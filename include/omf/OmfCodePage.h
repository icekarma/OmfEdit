#pragma once

#include <cstdint>

#include <optional>
#include <string>
#include <string_view>

namespace Omf {

    //=========================================================================
    // OMF text code page conversion (CP437 default, CP850/852/858/866/1252,
    // UTF-8/raw, and arbitrary numeric OS code pages)
    //=========================================================================

    enum class CodePageArgResult:
        std::uint8_t
    {
        NotMatched,  // Argument does not begin with "--codepage="
        Parsed,      // Valid "--codepage=<cp>"
        InvalidValue // Recognized "--codepage=" prefix, but invalid or unsupported code page
    };

    struct CodePage {

        enum class Kind:
            std::uint8_t
        {
            Cp437,
            Cp850,
            Cp852,
            Cp858,
            Cp866,
            Cp1252,
            Utf8,
            OsCodePage
        };

        Kind          kind      { Kind::Cp437 };
        std::uint32_t osNumeric { 437u        };

        constexpr bool operator==( CodePage const& ) const noexcept = default;

    };

    // Parses a code page name or number ("437", "cp850", "ibm852", "windows-1252", "utf8", "raw", etc.).
    std::optional<CodePage> ParseCodePageValue( std::string_view const text );

    // Parses a CLI "--codepage=<cp>" option.
    CodePageArgResult ParseCodePageOption( std::string_view const arg, CodePage& outCodePage );

    // Formats a CodePage as a canonical identifier ("437", "850", "852", "858", "866", "1252", "utf8", or numeric).
    std::string ToString( CodePage const cp );

    // Appends a single Unicode scalar value encoded as UTF-8 (or U+FFFD if out of range).
    void AppendUtf8CodePoint( std::string& out, char32_t const cp );

    // Decodes raw OMF byte strings (default CP437) into UTF-8 for display.
    std::string DecodeOmfString( std::string_view const rawBytes, CodePage const cp = { } );

    // Losslessly encodes UTF-8 text into raw OMF bytes in the target code page.
    // Returns std::nullopt if the input contains invalid UTF-8 or any character that cannot be
    // losslessly represented in the selected code page.
    std::optional<std::string> EncodeOmfStringUtf8( std::string_view const utf8Text, CodePage const cp = { } );

#if defined _WIN32
    // Losslessly encodes UTF-16 text into raw OMF bytes in the target code page (Windows).
    std::optional<std::string> EncodeOmfStringWide( std::wstring_view const wideText, CodePage const cp = { } );
#endif

} // namespace Omf

