#include <omf/Omf.h>
#include "OmfCli.h"

#include <cstddef>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

#if defined _WIN32
    constexpr bool IsWindowsReservedDeviceName( std::string_view const name ) noexcept {
        if ( ( name.size( ) != 3 ) && ( name.size( ) != 4 ) ) {
            return false;
        }

        char lower[4] { };
        for ( std::size_t i { 0 }; i < name.size( ); ++i ) {
            char const c { name[i] };
            lower[i] = ( ( c >= 'A' ) && ( c <= 'Z' ) )
                ? static_cast<char>( c + ( 'a' - 'A' ) )
                : c;
        }

        std::string_view const stem { lower, name.size( ) };

        if ( stem.size( ) == 3 ) {
            return ( stem == "con" )
                || ( stem == "prn" )
                || ( stem == "aux" )
                || ( stem == "nul" );
        }

        bool const isPortPrefix { stem.starts_with( "com" ) || stem.starts_with( "lpt" ) };
        bool const isPortDigit  { ( stem[3] >= '1' ) && ( stem[3] <= '9' ) };
        return isPortPrefix && isPortDigit;
    }
#else
    constexpr bool IsWindowsReservedDeviceName( std::string_view const ) noexcept {
        return false;
    }
#endif

    // Extracts a clean, portable filename stem from a DOS/Windows/Unix THEADR module name
    // Examples:
    //   "C:\\PROJ\\SRC\\VIDEO\\VIDEO.C" -> "video"
    //   "src\\mthread\\mthread.asm"     -> "mthread"
    //   "MOUSE"                         -> "mouse"
    std::string SanitizeModuleStem( std::string_view const rawModuleName, std::size_t const fallbackIndex, bool const preserveCase ) {
        // 1. Strip drive prefix (e.g., "C:") and directory separators ('\' or '/')
        std::size_t const lastSlash { rawModuleName.find_last_of( "\\/:" ) };
        std::string_view  baseName  { ( lastSlash == std::string_view::npos ) ? rawModuleName : rawModuleName.substr( lastSlash + 1u ) };

        // 2. Strip trailing extension (e.g., ".c", ".cpp", ".asm", ".obj")
        std::size_t const lastDot { baseName.find_last_of( '.' ) };
        if ( ( lastDot != std::string_view::npos ) && ( lastDot > 0 ) ) {
            baseName = baseName.substr( 0, lastDot );
        }

        // 3. Filter out illegal filename characters and apply case rule (pure ASCII)
        std::string cleanStem;
        cleanStem.reserve( baseName.size( ) );
        for ( char const ch : baseName ) {
            if ( OmfCli::IsAsciiAlnum( ch ) || ( ch == '_' ) || ( ch == '-' ) ) {
                cleanStem.push_back( preserveCase ? ch : OmfCli::ToLowerAscii( ch ) );
            } else if ( ( ch == ' ' ) || ( ch == '.' ) ) {
                cleanStem.push_back( '_' );
            } else {
                // ignore other illegal characters
            }
        }

        if ( cleanStem.empty( ) ) {
            return std::format( "module_{:03}", fallbackIndex );
        }

        if ( IsWindowsReservedDeviceName( cleanStem ) ) {
            return cleanStem + "_";
        }

        return cleanStem;
    }

    void PrintUsage( std::string_view const progName ) {
        OmfCli::WriteErr( std::format(
            "Usage:\n"
            "  {} <input.lib> [output_dir] [options]\n\n"
            "Options:\n"
            "  output_dir       Directory to write extracted .obj files (default: current directory)\n"
            "  --codepage=<cp>  OMF text code page for display (default: 437; e.g. 437, 850, 852, 858, 866, 1252, utf8)\n"
            "  --preserve-case  Keep original upper/lower case from THEADR instead of lowercasing\n"
            "  --list-only      List modules contained in the .lib without writing .obj files\n",
            progName
        ) );
    }

    int RunMain( std::span<OmfCli::ArgChar const* const> const args ) {
        std::string const progName { args.empty( ) ? std::string { "omfexplode" } : OmfCli::ArgToUtf8( args[0] ) };
        if ( args.size( ) < 2u ) {
            PrintUsage( progName );
            return 1;
        }

        std::filesystem::path inputLibPath;
        std::filesystem::path outputDir       { "." };
        OmfCli::CodePage      codePage        { };
        bool                  preserveCase    { };
        bool                  listOnly        { };
        std::size_t           positionalCount { };

        auto const addPositional = [&]( OmfCli::ArgView const value ) -> bool {
            if ( positionalCount == 0u ) {
                inputLibPath = value;
                ++positionalCount;
                return true;
            }
            if ( positionalCount == 1u ) {
                outputDir = value;
                ++positionalCount;
                return true;
            }
            OmfCli::WriteErr( std::format( "Error: Unexpected argument '{}'\n\n", OmfCli::ArgToUtf8( value ) ) );
            PrintUsage( progName );
            return false;
        };

        for ( std::size_t i { 1u }, argLimit { args.size( ) }; i < argLimit; ++i ) {
            OmfCli::ArgView const rawArg { args[i] };
            auto const            ascii  { OmfCli::TryToAscii( rawArg ) };
            if ( !ascii.has_value( ) ) {
                if ( !addPositional( rawArg ) ) {
                    return 1;
                }
                continue;
            }

            std::string_view const arg { *ascii };
            if ( arg == "--" ) {
                for ( std::size_t j { i + 1u }; j < argLimit; ++j ) {
                    if ( !addPositional( args[j] ) ) {
                        return 1;
                    }
                }
                break;
            } else if ( auto const cpRes { OmfCli::ParseCodePageOption( arg, codePage ) }; cpRes == OmfCli::CodePageArgResult::Parsed ) {
                continue;
            } else if ( cpRes == OmfCli::CodePageArgResult::InvalidValue ) {
                OmfCli::WriteErr( std::format( "Error: Invalid or unsupported code page in '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else if ( arg == "--preserve-case" ) {
                preserveCase = true;
            } else if ( arg == "--list-only" ) {
                listOnly = true;
            } else if ( OmfCli::IsHelpFlag( arg ) ) {
                PrintUsage( progName );
                return 0;
            } else if ( arg.starts_with( '-' ) ) {
                OmfCli::WriteErr( std::format( "Error: Unknown option '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else {
                if ( !addPositional( rawArg ) ) {
                    return 1;
                }
            }
        }

        if ( inputLibPath.empty( ) ) {
            PrintUsage( progName );
            return 1;
        }

        try {
            Omf::OmfLoadOptions loadOptions { };
            loadOptions.checksumValidation = Omf::ChecksumValidation::WarnCallback;
            loadOptions.onChecksumWarning  = []( Omf::OmfChecksumWarning const& warning ) {
                OmfCli::WriteErr( std::format(
                    "Warning: Record #{} (type 0x{:02X}) at file offset 0x{:X} has invalid checksum (expected 0x{:02X}, got 0x{:02X})\n",
                    warning.recordIndex,
                    static_cast<unsigned>( warning.recordType ),
                    warning.fileOffset,
                    static_cast<unsigned>( warning.expectedChecksum ),
                    static_cast<unsigned>( warning.actualChecksum )
                ) );
            };

            Omf::OmfFile const libFile { Omf::OmfFile::LoadFromFile( inputLibPath, loadOptions ) };
            auto const&        modules { libFile.GetModules( ) };

            if ( modules.empty( ) ) {
                OmfCli::WriteErr( std::format( "No object modules found in '{}'.\n", OmfCli::PathToUtf8( inputLibPath ) ) );
                return 2;
            }

            // Optional: Print library header info if this is an MS-DOS .LIB (0xF0)
            if ( !libFile.GetRecords( ).empty( ) ) {
                if ( auto const* msHdr { libFile.GetRecords( ).front( )->As<Omf::OmfMsLibHeaderRecord>( ) }; msHdr ) {
                    OmfCli::WriteOut( std::format(
                        "Library: {} (Page Size: {} bytes, Modules: {})\n",
                        OmfCli::PathToUtf8( inputLibPath ),
                        msHdr->GetPageSize( ),
                        modules.size( )
                    ) );
                }
            }

            if ( !listOnly ) {
                std::filesystem::create_directories( outputDir );
            }

            std::unordered_map<std::string, std::size_t> usedStems;
            std::size_t                                  moduleIndex { 1 };

            for ( Omf::OmfModule const& module : modules ) {
                std::string_view const rawName  { module.GetModuleName( ).value_or( "" )                   };
                std::string      const baseStem { SanitizeModuleStem( rawName, moduleIndex, preserveCase ) };

                // Disambiguate if multiple modules in the archive share the same stem
                // (case-insensitively on Win32 so --preserve-case does not collide on NTFS/FAT)
                std::string stemKey { baseStem };
#if defined _WIN32
                for ( char& ch : stemKey ) {
                    ch = OmfCli::ToLowerAscii( ch );
                }
#endif
                std::string       uniqueStem { baseStem             };
                std::size_t const count      { ++usedStems[stemKey] };
                if ( count > 1 ) {
                    uniqueStem += std::format( "_{}", count );
                }

                std::filesystem::path const  outObjPath  { outputDir / ( uniqueStem + ".obj" )                                                    };
                std::vector<std::byte> const objBytes    { module.SerializeToMemory( )                                                            };
                std::string const            displayName { rawName.empty( ) ? std::string { "<unnamed>" } : OmfCli::DecodeOmfString( rawName, codePage ) };
                std::string const            displayPath { OmfCli::PathToUtf8( outObjPath )                                                       };

                OmfCli::WriteOut( std::format(
                    "  [{:3}/{:3}] {} -> {} ({} bytes, {} records)\n",
                    moduleIndex,
                    modules.size( ),
                    OmfCli::PadRightUtf8( displayName, 24u ),
                    OmfCli::PadRightUtf8( displayPath, 20u ),
                    objBytes.size( ),
                    module.GetRecords( ).size( )
                ) );

                if ( !listOnly ) {
                    module.SaveToFile( outObjPath );
                }

                ++moduleIndex;
            }

            if ( !listOnly ) {
                OmfCli::WriteOut( std::format(
                    "Successfully extracted {} object file(s) to '{}'.\n",
                    modules.size( ),
                    OmfCli::PathToUtf8( outputDir )
                ) );
            }

            return 0;
        } catch ( Omf::OmfParseException const& ex ) {
            OmfCli::WriteErr( std::format(
                "OMF parse error at offset 0x{:X} (record type 0x{:02X}): {}\n",
                ex.GetFileOffset( ),
                static_cast<unsigned>( ex.GetRecordType( ) ),
                ex.what( )
            ) );
            return 3;
        } catch ( std::exception const& ex ) {
            OmfCli::WriteErr( std::format( "Error: {}\n", ex.what( ) ) );
            return 4;
        }
    }

} // anonymous namespace

#if defined _WIN32
int wmain( int argc, wchar_t* argv[] ) {
    return RunMain( { argv, static_cast<std::size_t>( argc ) } );
}
#else
int main( int argc, char* argv[] ) {
    return RunMain( { argv, static_cast<std::size_t>( argc ) } );
}
#endif
