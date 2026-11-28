#pragma once

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined _WIN32
#    if !defined WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    if !defined NOMINMAX
        #define NOMINMAX
#    endif
    #include <Windows.h>
#else
    #include <cerrno>
    #include <iconv.h>
#endif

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

    inline std::string ToLowerAsciiString( std::string_view const sv ) {
        std::string out;
        out.reserve( sv.size( ) );
        for ( char const ch : sv ) {
            out.push_back( ToLowerAscii( ch ) );
        }
        return out;
    }

    // Attempts to narrow a CLI argument to 7-bit ASCII for flag parsing.
    // Returns std::nullopt if any character is outside 0x00..0x7F.
    inline std::optional<std::string> TryToAscii( ArgView const arg ) {
        std::string out;
        out.reserve( arg.size( ) );
        for ( ArgChar const ch : arg ) {
#if defined _WIN32
            if ( static_cast<std::uint32_t>( ch ) > 0x7Fu ) {
                return std::nullopt;
            }
            out.push_back( static_cast<char>( ch ) );
#else
            if ( static_cast<unsigned char>( ch ) > 0x7Fu ) {
                return std::nullopt;
            }
            out.push_back( ch );
#endif
        }
        return out;
    }

    inline bool IsHelpFlag( std::string_view const asciiArg ) noexcept {
        return ( asciiArg == "-h"     ) ||
               ( asciiArg == "--help" ) ||
               ( asciiArg == "/h"     ) ||
               ( asciiArg == "/H"     ) ||
               ( asciiArg == "/?"     );
    }

    // Expands Win32 file wildcards ('*' / '?') on positional file arguments after flag parsing
    // so flags such as '/?' are never misexpanded by MSVC's wsetargv.obj.
    inline void AppendExpandedPath( ArgView const arg, std::vector<std::filesystem::path>& outPaths ) {
#if defined _WIN32
        if ( ( arg.find( L'*' ) == ArgView::npos ) && ( arg.find( L'?' ) == ArgView::npos ) ) {
            outPaths.emplace_back( arg );
            return;
        }

        std::wstring const pattern    { arg };
        WIN32_FIND_DATAW   findData   { };
        HANDLE const       findHandle { FindFirstFileW( pattern.c_str( ), &findData ) };
        if ( findHandle == INVALID_HANDLE_VALUE ) {
            outPaths.emplace_back( arg );
            return;
        }

        std::filesystem::path const        parentDir { std::filesystem::path { arg }.parent_path( ) };
        std::vector<std::filesystem::path> matched;

        do {
            std::wstring_view const name { findData.cFileName };
            if ( ( name == L"." ) || ( name == L".." ) ) {
                continue;
            }
            if ( ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0u ) {
                continue;
            }
            matched.push_back( parentDir.empty( ) ? std::filesystem::path { name } : ( parentDir / name ) );
        } while ( FindNextFileW( findHandle, &findData ) != 0 );

        FindClose( findHandle );

        if ( matched.empty( ) ) {
            outPaths.emplace_back( arg );
            return;
        }

        std::ranges::sort( matched );
        for ( auto& p : matched ) {
            outPaths.push_back( std::move( p ) );
        }
#else
        outPaths.emplace_back( arg );
#endif
    }

    //=========================================================================
    // UTF-8 / UTF-16 / path conversion & console output
    //=========================================================================

    inline void AppendUtf8CodePoint( std::string& out, char32_t const cp ) {
        if ( cp <= 0x7Fu ) {
            out.push_back( static_cast<char>( cp ) );
        } else if ( cp <= 0x7FFu ) {
            out.push_back( static_cast<char>( 0xC0u | ( ( cp >> 6u ) & 0x1Fu ) ) );
            out.push_back( static_cast<char>( 0x80u | (   cp         & 0x3Fu ) ) );
        } else if ( cp <= 0xFFFFu ) {
            out.push_back( static_cast<char>( 0xE0u | ( ( cp >> 12u ) & 0x0Fu ) ) );
            out.push_back( static_cast<char>( 0x80u | ( ( cp >>  6u ) & 0x3Fu ) ) );
            out.push_back( static_cast<char>( 0x80u | (   cp          & 0x3Fu ) ) );
        } else if ( cp <= 0x10FFFFu ) {
            out.push_back( static_cast<char>( 0xF0u | ( ( cp >> 18u ) & 0x07u ) ) );
            out.push_back( static_cast<char>( 0x80u | ( ( cp >> 12u ) & 0x3Fu ) ) );
            out.push_back( static_cast<char>( 0x80u | ( ( cp >>  6u ) & 0x3Fu ) ) );
            out.push_back( static_cast<char>( 0x80u | (   cp          & 0x3Fu ) ) );
        } else {
            // U+FFFD replacement character
            out.append( "\xEF\xBF\xBD" );
        }
    }

#if defined _WIN32
    inline std::string WideToUtf8( std::wstring_view const wide ) {
        if ( wide.empty( ) ) {
            return { };
        }
        if ( wide.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
            return "<string too long>";
        }
        int const wideLen { static_cast<int>( wide.size( ) ) };
        int const utf8Len { WideCharToMultiByte( CP_UTF8, 0, wide.data( ), wideLen, nullptr, 0, nullptr, nullptr ) };
        if ( utf8Len <= 0 ) {
            return "<unrepresentable>";
        }
        std::string utf8( static_cast<std::size_t>( utf8Len ), '\0' );
        if ( WideCharToMultiByte( CP_UTF8, 0, wide.data( ), wideLen, utf8.data( ), utf8Len, nullptr, nullptr ) <= 0 ) {
            return "<unrepresentable>";
        }
        return utf8;
    }

    inline std::wstring Utf8ToWide( std::string_view const utf8 ) {
        if ( utf8.empty( ) ) {
            return { };
        }
        if ( utf8.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
            return L"<string too long>";
        }
        int const utf8Len { static_cast<int>( utf8.size( ) ) };
        int const wideLen { MultiByteToWideChar( CP_UTF8, 0, utf8.data( ), utf8Len, nullptr, 0 ) };
        if ( wideLen <= 0 ) {
            return { };
        }
        std::wstring wide( static_cast<std::size_t>( wideLen ), L'\0' );
        if ( MultiByteToWideChar( CP_UTF8, 0, utf8.data( ), utf8Len, wide.data( ), wideLen ) <= 0 ) {
            return { };
        }
        return wide;
    }
#endif

    // Non-throwing UTF-8 path representation suitable for console output, keys, and diagnostics.
    inline std::string PathToUtf8( std::filesystem::path const& path ) {
#if defined _WIN32
        return WideToUtf8( path.native( ) );
#else
        return path.string( );
#endif
    }

    inline std::string ArgToUtf8( ArgView const arg ) {
#if defined _WIN32
        return WideToUtf8( arg );
#else
        return std::string { arg };
#endif
    }

    inline std::size_t Utf8DisplayWidth( std::string_view const utf8 ) noexcept {
        std::size_t count { };
        for ( char const ch : utf8 ) {
            unsigned char const b { static_cast<unsigned char>( ch ) };
            if ( ( b & 0xC0u ) != 0x80u ) {
                ++count;
            }
        }
        return count;
    }

    inline std::string PadRightUtf8( std::string_view const utf8, std::size_t const targetWidth ) {
        std::size_t const width { Utf8DisplayWidth( utf8 ) };
        std::string       out   { utf8 };
        if ( width < targetWidth ) {
            out.append( targetWidth - width, ' ' );
        }
        return out;
    }

#if defined _WIN32
    inline void WriteToWin32HandleOrStream( DWORD const stdHandleId, std::ostream& fallbackStream, std::string_view const utf8Text ) {
        if ( utf8Text.empty( ) ) {
            return;
        }
        HANDLE const handle { GetStdHandle( stdHandleId ) };
        DWORD        mode   { };
        if ( ( handle != nullptr ) && ( handle != INVALID_HANDLE_VALUE ) && ( GetConsoleMode( handle, &mode ) != 0 ) ) {
            std::wstring const wide { Utf8ToWide( utf8Text ) };
            constexpr std::size_t kChunkChars { 16384u };
            std::size_t offset { };
            while ( offset < wide.size( ) ) {
                std::size_t const remaining { wide.size( ) - offset };
                DWORD const       toWrite   { static_cast<DWORD>( ( remaining < kChunkChars ) ? remaining : kChunkChars ) };
                DWORD             written   { };
                if ( WriteConsoleW( handle, wide.data( ) + offset, toWrite, &written, nullptr ) == 0 ) {
                    break;
                }
                offset += toWrite;
            }
            return;
        }
        fallbackStream.write( utf8Text.data( ), static_cast<std::streamsize>( utf8Text.size( ) ) );
    }
#endif

    inline void WriteOut( std::string_view const utf8Text ) {
#if defined _WIN32
        WriteToWin32HandleOrStream( STD_OUTPUT_HANDLE, std::cout, utf8Text );
#else
        std::cout.write( utf8Text.data( ), static_cast<std::streamsize>( utf8Text.size( ) ) );
#endif
    }

    inline void WriteErr( std::string_view const utf8Text ) {
#if defined _WIN32
        WriteToWin32HandleOrStream( STD_ERROR_HANDLE, std::cerr, utf8Text );
#else
        std::cerr.write( utf8Text.data( ), static_cast<std::streamsize>( utf8Text.size( ) ) );
#endif
    }

    //=========================================================================
    // Code page tables & OS fallback (CP437 default, CP850/852/858/866/1252)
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

    namespace Detail {

        // 0x80..0xFF -> Unicode BMP code point (0x0000 = undefined slot)
        constexpr std::array<char16_t, 128> kTableCp437 { {
            0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
            0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
            0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
            0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
            0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
            0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
            0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
            0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
            0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
            0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
            0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
            0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
            0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
            0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
            0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
            0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0
        } };

        constexpr std::array<char16_t, 128> kTableCp850 { {
            0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
            0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
            0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
            0x00FF, 0x00D6, 0x00DC, 0x00F8, 0x00A3, 0x00D8, 0x00D7, 0x0192,
            0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
            0x00BF, 0x00AE, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
            0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x00C0,
            0x00A9, 0x2563, 0x2551, 0x2557, 0x255D, 0x00A2, 0x00A5, 0x2510,
            0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x00E3, 0x00C3,
            0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
            0x00F0, 0x00D0, 0x00CA, 0x00CB, 0x00C8, 0x0131, 0x00CD, 0x00CE,
            0x00CF, 0x2518, 0x250C, 0x2588, 0x2584, 0x00A6, 0x00CC, 0x2580,
            0x00D3, 0x00DF, 0x00D4, 0x00D2, 0x00F5, 0x00D5, 0x00B5, 0x00FE,
            0x00DE, 0x00DA, 0x00DB, 0x00D9, 0x00FD, 0x00DD, 0x00AF, 0x00B4,
            0x00AD, 0x00B1, 0x2017, 0x00BE, 0x00B6, 0x00A7, 0x00F7, 0x00B8,
            0x00B0, 0x00A8, 0x00B7, 0x00B9, 0x00B3, 0x00B2, 0x25A0, 0x00A0
        } };

        constexpr std::array<char16_t, 128> kTableCp852 { {
            0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x016F, 0x0107, 0x00E7,
            0x0142, 0x00EB, 0x0150, 0x0151, 0x00EE, 0x0179, 0x00C4, 0x0106,
            0x00C9, 0x0139, 0x013A, 0x00F4, 0x00F6, 0x013D, 0x013E, 0x015A,
            0x015B, 0x00D6, 0x00DC, 0x0164, 0x0165, 0x0141, 0x00D7, 0x010D,
            0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x0104, 0x0105, 0x017D, 0x017E,
            0x0118, 0x0119, 0x00AC, 0x017A, 0x010C, 0x015F, 0x00AB, 0x00BB,
            0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x011A,
            0x015E, 0x2563, 0x2551, 0x2557, 0x255D, 0x017B, 0x017C, 0x2510,
            0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x0102, 0x0103,
            0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
            0x0111, 0x0110, 0x010E, 0x00CB, 0x010F, 0x0147, 0x00CD, 0x00CE,
            0x011B, 0x2518, 0x250C, 0x2588, 0x2584, 0x0162, 0x016E, 0x2580,
            0x00D3, 0x00DF, 0x00D4, 0x0143, 0x0144, 0x0148, 0x0160, 0x0161,
            0x0154, 0x00DA, 0x0155, 0x0170, 0x00FD, 0x00DD, 0x0163, 0x00B4,
            0x00AD, 0x02DD, 0x02DB, 0x02C7, 0x02D8, 0x00A7, 0x00F7, 0x00B8,
            0x00B0, 0x00A8, 0x02D9, 0x0171, 0x0158, 0x0159, 0x25A0, 0x00A0
        } };

        constexpr std::array<char16_t, 128> kTableCp858 { {
            0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
            0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
            0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
            0x00FF, 0x00D6, 0x00DC, 0x00F8, 0x00A3, 0x00D8, 0x00D7, 0x0192,
            0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
            0x00BF, 0x00AE, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
            0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x00C0,
            0x00A9, 0x2563, 0x2551, 0x2557, 0x255D, 0x00A2, 0x00A5, 0x2510,
            0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x00E3, 0x00C3,
            0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
            0x00F0, 0x00D0, 0x00CA, 0x00CB, 0x00C8, 0x20AC, 0x00CD, 0x00CE,
            0x00CF, 0x2518, 0x250C, 0x2588, 0x2584, 0x00A6, 0x00CC, 0x2580,
            0x00D3, 0x00DF, 0x00D4, 0x00D2, 0x00F5, 0x00D5, 0x00B5, 0x00FE,
            0x00DE, 0x00DA, 0x00DB, 0x00D9, 0x00FD, 0x00DD, 0x00AF, 0x00B4,
            0x00AD, 0x00B1, 0x2017, 0x00BE, 0x00B6, 0x00A7, 0x00F7, 0x00B8,
            0x00B0, 0x00A8, 0x00B7, 0x00B9, 0x00B3, 0x00B2, 0x25A0, 0x00A0
        } };

        constexpr std::array<char16_t, 128> kTableCp866 { {
            0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
            0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
            0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
            0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
            0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
            0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
            0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
            0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
            0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
            0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
            0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
            0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
            0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
            0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
            0x0401, 0x0451, 0x0404, 0x0454, 0x0407, 0x0457, 0x040E, 0x045E,
            0x00B0, 0x2219, 0x00B7, 0x221A, 0x2116, 0x00A4, 0x25A0, 0x00A0
        } };

        constexpr std::array<char16_t, 128> kTableCp1252 { {
            0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
            0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x0000, 0x017D, 0x0000,
            0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
            0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178,
            0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7,
            0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
            0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7,
            0x00B8, 0x00B9, 0x00BA, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
            0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7,
            0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF,
            0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00D7,
            0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF,
            0x00E0, 0x00E1, 0x00E2, 0x00E3, 0x00E4, 0x00E5, 0x00E6, 0x00E7,
            0x00E8, 0x00E9, 0x00EA, 0x00EB, 0x00EC, 0x00ED, 0x00EE, 0x00EF,
            0x00F0, 0x00F1, 0x00F2, 0x00F3, 0x00F4, 0x00F5, 0x00F6, 0x00F7,
            0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF
        } };

        constexpr std::array<char16_t, 128> const* GetBuiltInTable( CodePage::Kind const kind ) noexcept {
            switch ( kind ) {
                case CodePage::Kind::Cp437:  return &kTableCp437;
                case CodePage::Kind::Cp850:  return &kTableCp850;
                case CodePage::Kind::Cp852:  return &kTableCp852;
                case CodePage::Kind::Cp858:  return &kTableCp858;
                case CodePage::Kind::Cp866:  return &kTableCp866;
                case CodePage::Kind::Cp1252: return &kTableCp1252;
                default:                     return nullptr;
            }
        }

#if !defined _WIN32
        inline iconv_t OpenUnixCodePageConverter( char const* const toEncoding, std::uint32_t const cpNumeric, bool const cpIsSource ) noexcept {
            std::string const cpName      { "CP"       + std::to_string( cpNumeric ) };
            std::string const ibmName     { "IBM"      + std::to_string( cpNumeric ) };
            std::string const windowsName { "WINDOWS-" + std::to_string( cpNumeric ) };

            char const* const candidates[3] { cpName.c_str( ), ibmName.c_str( ), windowsName.c_str( ) };
            for ( char const* const candidate : candidates ) {
                iconv_t const cd {
                    cpIsSource
                        ? iconv_open( toEncoding, candidate )
                        : iconv_open( candidate, toEncoding )
                };
                if ( cd != reinterpret_cast<iconv_t>( -1 ) ) {
                    return cd;
                }
            }
            return reinterpret_cast<iconv_t>( -1 );
        }

        inline std::optional<std::string> RunIconv( iconv_t const cd, std::string_view const input, bool const allowLossyReplace ) {
            if ( input.empty( ) ) {
                return std::string { };
            }
            std::vector<char> inBuf( input.begin( ), input.end( ) );
            char*             inPtr   { inBuf.data( ) };
            std::size_t       inLeft  { inBuf.size( ) };
            std::string       output;
            output.reserve( input.size( ) * 2u );

            char chunk[256];
            while ( inLeft > 0u ) {
                char*       outPtr  { chunk         };
                std::size_t outLeft { sizeof( chunk ) };
                std::size_t const res { iconv( cd, &inPtr, &inLeft, &outPtr, &outLeft ) };
                output.append( chunk, sizeof( chunk ) - outLeft );
                if ( res == static_cast<std::size_t>( -1 ) ) {
                    if ( errno == E2BIG ) {
                        continue;
                    }
                    if ( allowLossyReplace && ( ( errno == EILSEQ ) || ( errno == EINVAL ) ) ) {
                        output.append( "\xEF\xBF\xBD" );
                        ++inPtr;
                        --inLeft;
                        continue;
                    }
                    return std::nullopt;
                }
            }

            // Flush shift state if any
            char*       outPtr  { chunk           };
            std::size_t outLeft { sizeof( chunk ) };
            if ( iconv( cd, nullptr, nullptr, &outPtr, &outLeft ) != static_cast<std::size_t>( -1 ) ) {
                output.append( chunk, sizeof( chunk ) - outLeft );
            }
            return output;
        }
#endif

        inline bool IsValidOsCodePage( std::uint32_t const cpNumeric ) noexcept {
            if ( ( cpNumeric == 0u ) || ( cpNumeric > 65535u ) ) {
                return false;
            }
#if defined _WIN32
            return IsValidCodePage( static_cast<UINT>( cpNumeric ) ) != 0;
#else
            iconv_t const cd { OpenUnixCodePageConverter( "UTF-8", cpNumeric, true ) };
            if ( cd == reinterpret_cast<iconv_t>( -1 ) ) {
                return false;
            }
            iconv_close( cd );
            return true;
#endif
        }

        inline std::optional<char32_t> NextUtf8CodePoint( std::string_view const utf8, std::size_t& pos ) noexcept {
            if ( pos >= utf8.size( ) ) {
                return std::nullopt;
            }
            unsigned char const b0 { static_cast<unsigned char>( utf8[pos] ) };
            if ( b0 <= 0x7Fu ) {
                ++pos;
                return static_cast<char32_t>( b0 );
            }
            if ( ( b0 & 0xE0u ) == 0xC0u ) {
                if ( ( pos + 1u ) >= utf8.size( ) ) {
                    return std::nullopt;
                }
                unsigned char const b1 { static_cast<unsigned char>( utf8[pos + 1u] ) };
                if ( ( b1 & 0xC0u ) != 0x80u ) {
                    return std::nullopt;
                }
                char32_t const cp {
                    ( static_cast<char32_t>( b0 & 0x1Fu ) << 6u ) |
                      static_cast<char32_t>( b1 & 0x3Fu )
                };
                if ( cp < 0x80u ) {
                    return std::nullopt;
                }
                pos += 2u;
                return cp;
            }
            if ( ( b0 & 0xF0u ) == 0xE0u ) {
                if ( ( pos + 2u ) >= utf8.size( ) ) {
                    return std::nullopt;
                }
                unsigned char const b1 { static_cast<unsigned char>( utf8[pos + 1u] ) };
                unsigned char const b2 { static_cast<unsigned char>( utf8[pos + 2u] ) };
                if ( ( ( b1 & 0xC0u ) != 0x80u ) || ( ( b2 & 0xC0u ) != 0x80u ) ) {
                    return std::nullopt;
                }
                char32_t const cp {
                    ( static_cast<char32_t>( b0 & 0x0Fu ) << 12u ) |
                    ( static_cast<char32_t>( b1 & 0x3Fu ) <<  6u ) |
                      static_cast<char32_t>( b2 & 0x3Fu )
                };
                if ( ( cp < 0x800u ) || ( ( cp >= 0xD800u ) && ( cp <= 0xDFFFu ) ) ) {
                    return std::nullopt;
                }
                pos += 3u;
                return cp;
            }
            if ( ( b0 & 0xF8u ) == 0xF0u ) {
                if ( ( pos + 3u ) >= utf8.size( ) ) {
                    return std::nullopt;
                }
                unsigned char const b1 { static_cast<unsigned char>( utf8[pos + 1u] ) };
                unsigned char const b2 { static_cast<unsigned char>( utf8[pos + 2u] ) };
                unsigned char const b3 { static_cast<unsigned char>( utf8[pos + 3u] ) };
                if ( ( ( b1 & 0xC0u ) != 0x80u ) || ( ( b2 & 0xC0u ) != 0x80u ) || ( ( b3 & 0xC0u ) != 0x80u ) ) {
                    return std::nullopt;
                }
                char32_t const cp {
                    ( static_cast<char32_t>( b0 & 0x07u ) << 18u ) |
                    ( static_cast<char32_t>( b1 & 0x3Fu ) << 12u ) |
                    ( static_cast<char32_t>( b2 & 0x3Fu ) <<  6u ) |
                      static_cast<char32_t>( b3 & 0x3Fu )
                };
                if ( ( cp < 0x10000u ) || ( cp > 0x10FFFFu ) ) {
                    return std::nullopt;
                }
                pos += 4u;
                return cp;
            }
            return std::nullopt;
        }

    } // namespace Detail

    inline std::optional<CodePage> ParseCodePageValue( std::string_view const text ) {
        if ( text.empty( ) ) {
            return std::nullopt;
        }

        std::string const lower { ToLowerAsciiString( text ) };
        if ( ( lower == "437"  ) || ( lower == "cp437"  ) || ( lower == "ibm437"  ) ) { return CodePage { CodePage::Kind::Cp437,  437u   }; }
        if ( ( lower == "850"  ) || ( lower == "cp850"  ) || ( lower == "ibm850"  ) ) { return CodePage { CodePage::Kind::Cp850,  850u   }; }
        if ( ( lower == "852"  ) || ( lower == "cp852"  ) || ( lower == "ibm852"  ) ) { return CodePage { CodePage::Kind::Cp852,  852u   }; }
        if ( ( lower == "858"  ) || ( lower == "cp858"  ) || ( lower == "ibm858"  ) ) { return CodePage { CodePage::Kind::Cp858,  858u   }; }
        if ( ( lower == "866"  ) || ( lower == "cp866"  ) || ( lower == "ibm866"  ) ) { return CodePage { CodePage::Kind::Cp866,  866u   }; }
        if ( ( lower == "1252" ) || ( lower == "cp1252" ) || ( lower == "windows-1252" ) ) { return CodePage { CodePage::Kind::Cp1252, 1252u }; }
        if ( ( lower == "utf8" ) || ( lower == "utf-8"  ) || ( lower == "65001" ) || ( lower == "raw" ) ) { return CodePage { CodePage::Kind::Utf8, 65001u }; }

        // Strip optional "cp" / "ibm" / "windows-" prefix for arbitrary numeric OS code pages
        std::string_view digits { lower };
        if ( digits.starts_with( "cp" ) ) {
            digits.remove_prefix( 2u );
        } else if ( digits.starts_with( "ibm" ) ) {
            digits.remove_prefix( 3u );
        } else if ( digits.starts_with( "windows-" ) ) {
            digits.remove_prefix( 8u );
        }

        if ( digits.empty( ) || ( digits.size( ) > 5u ) ) {
            return std::nullopt;
        }
        std::uint32_t value { };
        for ( char const ch : digits ) {
            if ( !IsAsciiDigit( ch ) ) {
                return std::nullopt;
            }
            value = ( value * 10u ) + static_cast<std::uint32_t>( ch - '0' );
        }

        if ( !Detail::IsValidOsCodePage( value ) ) {
            return std::nullopt;
        }
        return CodePage { CodePage::Kind::OsCodePage, value };
    }

    inline CodePageArgResult ParseCodePageOption( std::string_view const arg, CodePage& outCodePage ) {
        constexpr std::string_view kPrefix { "--codepage=" };
        if ( !arg.starts_with( kPrefix ) ) {
            return CodePageArgResult::NotMatched;
        }
        auto const parsed { ParseCodePageValue( arg.substr( kPrefix.size( ) ) ) };
        if ( !parsed.has_value( ) ) {
            return CodePageArgResult::InvalidValue;
        }
        outCodePage = *parsed;
        return CodePageArgResult::Parsed;
    }

    // Decodes raw OMF byte strings (default CP437) into UTF-8 for display.
    inline std::string DecodeOmfString( std::string_view const rawBytes, CodePage const cp ) {
        if ( rawBytes.empty( ) ) {
            return { };
        }

        if ( cp.kind == CodePage::Kind::Utf8 ) {
            // Pass through valid UTF-8, replacing malformed bytes with U+FFFD
            std::string out;
            out.reserve( rawBytes.size( ) );
            std::size_t pos { };
            while ( pos < rawBytes.size( ) ) {
                std::size_t const nextPosStart { pos };
                if ( auto const codePoint { Detail::NextUtf8CodePoint( rawBytes, pos ) }; codePoint.has_value( ) ) {
                    out.append( rawBytes.substr( nextPosStart, pos - nextPosStart ) );
                } else {
                    out.append( "\xEF\xBF\xBD" );
                    ++pos;
                }
            }
            return out;
        }

        if ( auto const* table { Detail::GetBuiltInTable( cp.kind ) }; table != nullptr ) {
            std::string out;
            out.reserve( rawBytes.size( ) );
            for ( char const ch : rawBytes ) {
                unsigned char const byteVal { static_cast<unsigned char>( ch ) };
                if ( byteVal < 0x80u ) {
                    out.push_back( ch );
                } else {
                    char16_t const mapped { ( *table )[byteVal - 0x80u] };
                    if ( mapped == 0x0000u ) {
                        out.append( "\xEF\xBF\xBD" );
                    } else {
                        AppendUtf8CodePoint( out, static_cast<char32_t>( mapped ) );
                    }
                }
            }
            return out;
        }

        // OS fallback for arbitrary numeric code pages
#if defined _WIN32
        if ( rawBytes.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
            return "<string too long>";
        }
        int const rawLen  { static_cast<int>( rawBytes.size( ) ) };
        int const wideLen { MultiByteToWideChar( static_cast<UINT>( cp.osNumeric ), 0, rawBytes.data( ), rawLen, nullptr, 0 ) };
        if ( wideLen <= 0 ) {
            return std::string { rawBytes };
        }
        std::wstring wide( static_cast<std::size_t>( wideLen ), L'\0' );
        if ( MultiByteToWideChar( static_cast<UINT>( cp.osNumeric ), 0, rawBytes.data( ), rawLen, wide.data( ), wideLen ) <= 0 ) {
            return std::string { rawBytes };
        }
        return WideToUtf8( wide );
#else
        iconv_t const cd { Detail::OpenUnixCodePageConverter( "UTF-8", cp.osNumeric, true ) };
        if ( cd == reinterpret_cast<iconv_t>( -1 ) ) {
            return std::string { rawBytes };
        }
        auto const converted { Detail::RunIconv( cd, rawBytes, true ) };
        iconv_close( cd );
        return converted.value_or( std::string { rawBytes } );
#endif
    }

    // Encodes a CLI argument (UTF-16 on Win32, UTF-8 on Unix) into raw OMF bytes in the target code page.
    // Returns std::nullopt if any character cannot be losslessly represented in the selected code page.
    inline std::optional<std::string> EncodeOmfString( ArgView const cliArg, CodePage const cp ) {
        if ( cliArg.empty( ) ) {
            return std::string { };
        }

        if ( cp.kind == CodePage::Kind::Utf8 ) {
#if defined _WIN32
            if ( cliArg.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
                return std::nullopt;
            }
            int const wideLen { static_cast<int>( cliArg.size( ) ) };
            int const utf8Len { WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, cliArg.data( ), wideLen, nullptr, 0, nullptr, nullptr ) };
            if ( utf8Len <= 0 ) {
                return std::nullopt;
            }
            std::string utf8( static_cast<std::size_t>( utf8Len ), '\0' );
            if ( WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, cliArg.data( ), wideLen, utf8.data( ), utf8Len, nullptr, nullptr ) <= 0 ) {
                return std::nullopt;
            }
            return utf8;
#else
            return std::string { cliArg };
#endif
        }

        if ( auto const* table { Detail::GetBuiltInTable( cp.kind ) }; table != nullptr ) {
            std::string out;
            out.reserve( cliArg.size( ) );
#if defined _WIN32
            for ( wchar_t const wc : cliArg ) {
                std::uint32_t const cpVal { static_cast<std::uint32_t>( wc ) };
                if ( cpVal < 0x80u ) {
                    out.push_back( static_cast<char>( cpVal ) );
                    continue;
                }
                if ( ( cpVal >= 0xD800u ) && ( cpVal <= 0xDFFFu ) ) {
                    return std::nullopt;
                }
                bool found { false };
                for ( std::size_t idx { }; idx < table->size( ); ++idx ) {
                    if ( ( *table )[idx] == static_cast<char16_t>( cpVal ) ) {
                        out.push_back( static_cast<char>( 0x80u + idx ) );
                        found = true;
                        break;
                    }
                }
                if ( !found ) {
                    return std::nullopt;
                }
            }
#else
            std::size_t pos { };
            while ( pos < cliArg.size( ) ) {
                auto const codePoint { Detail::NextUtf8CodePoint( cliArg, pos ) };
                if ( !codePoint.has_value( ) ) {
                    return std::nullopt;
                }
                if ( *codePoint < 0x80u ) {
                    out.push_back( static_cast<char>( *codePoint ) );
                    continue;
                }
                if ( *codePoint > 0xFFFFu ) {
                    return std::nullopt;
                }
                bool found { false };
                for ( std::size_t idx { }; idx < table->size( ); ++idx ) {
                    if ( ( *table )[idx] == static_cast<char16_t>( *codePoint ) ) {
                        out.push_back( static_cast<char>( 0x80u + idx ) );
                        found = true;
                        break;
                    }
                }
                if ( !found ) {
                    return std::nullopt;
                }
            }
#endif
            return out;
        }

        // OS fallback for arbitrary numeric code pages
#if defined _WIN32
        if ( cliArg.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
            return std::nullopt;
        }
        int const   wideLen         { static_cast<int>( cliArg.size( ) ) };
        UINT const  winCp           { static_cast<UINT>( cp.osNumeric )  };
        BOOL        usedDefaultChar { FALSE                              };
        BOOL*       usedDefPtr      { &usedDefaultChar                   };
        DWORD       flags           { WC_NO_BEST_FIT_CHARS               };

        int encodedLen { WideCharToMultiByte( winCp, flags, cliArg.data( ), wideLen, nullptr, 0, nullptr, usedDefPtr ) };
        DWORD const lastErr { ( encodedLen <= 0 ) ? GetLastError( ) : 0u };
        if ( ( encodedLen <= 0 ) && ( ( lastErr == ERROR_INVALID_FLAGS ) || ( lastErr == ERROR_INVALID_PARAMETER ) ) ) {
            // Some Windows code pages (e.g., UTF / 50xxx / 54936) reject WC_NO_BEST_FIT_CHARS or lpUsedDefaultChar
            flags      = 0;
            usedDefPtr = nullptr;
            encodedLen = WideCharToMultiByte( winCp, flags, cliArg.data( ), wideLen, nullptr, 0, nullptr, usedDefPtr );
        }
        if ( ( encodedLen <= 0 ) || ( usedDefaultChar != FALSE ) ) {
            return std::nullopt;
        }
        std::string encoded( static_cast<std::size_t>( encodedLen ), '\0' );
        if ( WideCharToMultiByte( winCp, flags, cliArg.data( ), wideLen, encoded.data( ), encodedLen, nullptr, usedDefPtr ) <= 0 ) {
            return std::nullopt;
        }
        if ( usedDefaultChar != FALSE ) {
            return std::nullopt;
        }
        return encoded;
#else
        iconv_t const cd { Detail::OpenUnixCodePageConverter( "UTF-8", cp.osNumeric, false ) };
        if ( cd == reinterpret_cast<iconv_t>( -1 ) ) {
            return std::nullopt;
        }
        auto const converted { Detail::RunIconv( cd, cliArg, false ) };
        iconv_close( cd );
        return converted;
#endif
    }

} // namespace OmfCli
