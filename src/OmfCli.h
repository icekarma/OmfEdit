#pragma once

#include <cstddef>
#include <cstdint>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OmfCli {

    //=========================================================================
    // Platform CLI argument types
    //=========================================================================

#if defined _WIN32
    using ArgChar   = wchar_t;
    using ArgString = std::wstring;
    using ArgView   = std::wstring_view;
#else
    using ArgChar   = char;
    using ArgString = std::string;
    using ArgView   = std::string_view;
#endif

    //=========================================================================
    // Pure-ASCII helpers (locale-independent)
    //=========================================================================

    constexpr bool IsAsciiDigit( char const ch ) noexcept {
        return ( ch >= '0' ) && ( ch <= '9' );
    }

    constexpr bool IsAsciiAlpha( char const ch ) noexcept {
        return ( ( ch >= 'A' ) && ( ch <= 'Z' ) ) ||
               ( ( ch >= 'a' ) && ( ch <= 'z' ) );
    }

    constexpr bool IsAsciiAlnum( char const ch ) noexcept {
        return IsAsciiAlpha( ch ) || IsAsciiDigit( ch );
    }

    constexpr char ToLowerAscii( char const ch ) noexcept {
        return ( ( ch >= 'A' ) && ( ch <= 'Z' ) )
            ? static_cast<char>( ch + ( 'a' - 'A' ) )
            : ch;
    }

    std::string                ToLowerAsciiString( std::string_view const sv );
    std::optional<std::string> TryToAscii( ArgView const arg );
    bool                       IsHelpFlag( std::string_view const asciiArg ) noexcept;

    // Expands Win32 file wildcards ('*' / '?') on positional file arguments after flag parsing
    // so flags such as '/?' are never misexpanded by MSVC's wsetargv.obj.
    void AppendExpandedPath( ArgView const arg, std::vector<std::filesystem::path>& outPaths );

    //=========================================================================
    // UTF-8 / UTF-16 / path conversion & console output
    //=========================================================================

    void AppendUtf8CodePoint( std::string& out, char32_t const cp );

#if defined _WIN32
    std::string  WideToUtf8( std::wstring_view const wide );
    std::wstring Utf8ToWide( std::string_view const utf8 );
#endif

    // Non-throwing UTF-8 path representation suitable for console output, keys, and diagnostics.
    std::string PathToUtf8( std::filesystem::path const& path );
    std::string ArgToUtf8( ArgView const arg );

    std::size_t Utf8DisplayWidth( std::string_view const utf8 ) noexcept;
    std::string PadRightUtf8( std::string_view const utf8, std::size_t const targetWidth );

    void WriteOut( std::string_view const utf8Text );
    void WriteErr( std::string_view const utf8Text );

    //=========================================================================
    // Code page conversion (CP437 default, CP850/852/858/866/1252, OS fallback)
    //=========================================================================

    enum class CodePageArgResult:
        std::uint8_t
    {
        NotMatched,
        Parsed,
        InvalidValue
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

    };

    std::optional<CodePage> ParseCodePageValue( std::string_view const text );
    CodePageArgResult       ParseCodePageOption( std::string_view const arg, CodePage& outCodePage );

    // Decodes raw OMF byte strings (default CP437) into UTF-8 for display.
    std::string DecodeOmfString( std::string_view const rawBytes, CodePage const cp );

    // Encodes a CLI argument (UTF-16 on Win32, UTF-8 on Unix) into raw OMF bytes in the target code page.
    // Returns std::nullopt if any character cannot be losslessly represented in the selected code page.
    std::optional<std::string> EncodeOmfString( ArgView const cliArg, CodePage const cp );

} // namespace OmfCli
