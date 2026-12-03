#include "OmfCli.h"

#include <omf/OmfCodePage.h>

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined _WIN32
    #if !defined WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #if !defined NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

namespace OmfCli {

    namespace {

#if defined _WIN32
        void WriteToWin32HandleOrStream( DWORD const stdHandleId, std::ostream& fallbackStream, std::string_view const utf8Text ) {
            if ( utf8Text.empty( ) ) {
                return;
            }
            HANDLE const handle { GetStdHandle( stdHandleId ) };
            DWORD        mode   { };
            if ( ( handle != nullptr ) && ( handle != INVALID_HANDLE_VALUE ) && ( GetConsoleMode( handle, &mode ) != 0 ) ) {
                std::wstring const    wide        { Utf8ToWide( utf8Text ) };
                constexpr std::size_t kChunkChars { 16384u                 };
                std::size_t           offset      { };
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

    } // anonymous namespace

    //=========================================================================
    // Pure-ASCII helpers & argument utilities
    //=========================================================================

    std::string ToLowerAsciiString( std::string_view const sv ) {
        std::string out;
        out.reserve( sv.size( ) );
        for ( char const ch : sv ) {
            out.push_back( ToLowerAscii( ch ) );
        }
        return out;
    }

    std::optional<std::string> TryToAscii( ArgView const arg ) {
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

    bool IsHelpFlag( std::string_view const asciiArg ) noexcept {
        return ( asciiArg == "-h"     ) ||
               ( asciiArg == "--help" ) ||
               ( asciiArg == "/h"     ) ||
               ( asciiArg == "/H"     ) ||
               ( asciiArg == "/?"     );
    }

    void AppendExpandedPath( ArgView const arg, std::vector<std::filesystem::path>& outPaths ) {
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

    void AppendUtf8CodePoint( std::string& out, char32_t const cp ) {
        Omf::AppendUtf8CodePoint( out, cp );
    }

#if defined _WIN32
    std::string WideToUtf8( std::wstring_view const wide ) {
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

    std::wstring Utf8ToWide( std::string_view const utf8 ) {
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

    std::string PathToUtf8( std::filesystem::path const& path ) {
#if defined _WIN32
        return WideToUtf8( path.native( ) );
#else
        return path.string( );
#endif
    }

    std::string ArgToUtf8( ArgView const arg ) {
#if defined _WIN32
        return WideToUtf8( arg );
#else
        return std::string { arg };
#endif
    }

    std::size_t Utf8DisplayWidth( std::string_view const utf8 ) noexcept {
        std::size_t count { };
        for ( char const ch : utf8 ) {
            unsigned char const b { static_cast<unsigned char>( ch ) };
            if ( ( b & 0xC0u ) != 0x80u ) {
                ++count;
            }
        }
        return count;
    }

    std::string PadRightUtf8( std::string_view const utf8, std::size_t const targetWidth ) {
        std::size_t const width { Utf8DisplayWidth( utf8 ) };
        std::string       out   { utf8 };
        if ( width < targetWidth ) {
            out.append( targetWidth - width, ' ' );
        }
        return out;
    }

    void WriteOut( std::string_view const utf8Text ) {
#if defined _WIN32
        WriteToWin32HandleOrStream( STD_OUTPUT_HANDLE, std::cout, utf8Text );
#else
        std::cout.write( utf8Text.data( ), static_cast<std::streamsize>( utf8Text.size( ) ) );
#endif
    }

    void WriteErr( std::string_view const utf8Text ) {
#if defined _WIN32
        WriteToWin32HandleOrStream( STD_ERROR_HANDLE, std::cerr, utf8Text );
#else
        std::cerr.write( utf8Text.data( ), static_cast<std::streamsize>( utf8Text.size( ) ) );
#endif
    }

    //=========================================================================
    // Code page parsing & conversion (delegates to Omf::)
    //=========================================================================

    std::optional<CodePage> ParseCodePageValue( std::string_view const text ) {
        return Omf::ParseCodePageValue( text );
    }

    CodePageArgResult ParseCodePageOption( std::string_view const arg, CodePage& outCodePage ) {
        return Omf::ParseCodePageOption( arg, outCodePage );
    }

    std::string DecodeOmfString( std::string_view const rawBytes, CodePage const cp ) {
        return Omf::DecodeOmfString( rawBytes, cp );
    }

    std::optional<std::string> EncodeOmfString( ArgView const cliArg, CodePage const cp ) {
#if defined _WIN32
        return Omf::EncodeOmfStringWide( cliArg, cp );
#else
        return Omf::EncodeOmfStringUtf8( cliArg, cp );
#endif
    }

} // namespace OmfCli
