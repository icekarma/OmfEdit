#include <omf/Omf.h>
#include "OmfCli.h"

#include <cstddef>

#include <exception>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

    void PrintUsage( std::string_view const progName ) {
        OmfCli::WriteErr( std::format(
            "Usage:\n"
            "  {} [options] <input.obj> <output.obj> old_symbol new_symbol\n\n"
            "Options:\n"
            "  --demangle[=msc|bc|ow]  Demangle C++ symbol names in status output (default: auto-detect when flag is given)\n"
            "  --codepage=<cp>         OMF text code page for symbol arguments and output (default: 437; e.g. 437, 850, 1252, utf8)\n",
            progName
        ) );
    }

    int RunMain( std::span<OmfCli::ArgChar const* const> const args ) {
        std::string const progName { args.empty( ) ? std::string { "omfrename" } : OmfCli::ArgToUtf8( args[0] ) };
        if ( args.size( ) < 2u ) {
            PrintUsage( progName );
            return 1;
        }

        Omf::DemangleStyle           demangleStyle { Omf::DemangleStyle::None };
        OmfCli::CodePage             codePage      { };
        std::vector<OmfCli::ArgView> positional;

        for ( std::size_t i { 1u }, argLimit { args.size( ) }; i < argLimit; ++i ) {
            OmfCli::ArgView const rawArg { args[i] };
            auto const            ascii  { OmfCli::TryToAscii( rawArg ) };
            if ( !ascii.has_value( ) ) {
                positional.push_back( rawArg );
                continue;
            }

            std::string_view const arg { *ascii };
            if ( arg == "--" ) {
                for ( std::size_t j { i + 1u }; j < argLimit; ++j ) {
                    positional.emplace_back( args[j] );
                }
                break;
            } else if ( auto const res { Omf::ParseDemangleOption( arg, demangleStyle ) }; res == Omf::DemangleArgResult::Parsed ) {
                continue;
            } else if ( res == Omf::DemangleArgResult::InvalidValue ) {
                OmfCli::WriteErr( std::format( "Error: Invalid demangle style in '{}' (expected msc, bc, or ow)\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else if ( auto const cpRes { OmfCli::ParseCodePageOption( arg, codePage ) }; cpRes == OmfCli::CodePageArgResult::Parsed ) {
                continue;
            } else if ( cpRes == OmfCli::CodePageArgResult::InvalidValue ) {
                OmfCli::WriteErr( std::format( "Error: Invalid or unsupported code page in '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else if ( OmfCli::IsHelpFlag( arg ) ) {
                PrintUsage( progName );
                return 0;
            } else if ( arg.starts_with( '-' ) ) {
                OmfCli::WriteErr( std::format( "Error: Unknown option '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else {
                positional.push_back( rawArg );
            }
        }

        if ( positional.size( ) != 4u ) {
            PrintUsage( progName );
            return 1;
        }

        std::filesystem::path const inputPath  { positional[0] };
        std::filesystem::path const outputPath { positional[1] };

        auto const oldSymbol { OmfCli::EncodeOmfString( positional[2], codePage ) };
        if ( !oldSymbol.has_value( ) ) {
            OmfCli::WriteErr( std::format(
                "Error: Symbol '{}' cannot be encoded in the selected code page (use --codepage=<cp> to choose another)\n",
                OmfCli::ArgToUtf8( positional[2] )
            ) );
            return 1;
        }

        auto const newSymbol { OmfCli::EncodeOmfString( positional[3], codePage ) };
        if ( !newSymbol.has_value( ) ) {
            OmfCli::WriteErr( std::format(
                "Error: Symbol '{}' cannot be encoded in the selected code page (use --codepage=<cp> to choose another)\n",
                OmfCli::ArgToUtf8( positional[3] )
            ) );
            return 1;
        }

        try {
            Omf::OmfLoadOptions loadOpts { };
            loadOpts.checksumValidation = Omf::ChecksumValidation::WarnCallback;
            loadOpts.onChecksumWarning  = []( Omf::OmfChecksumWarning const& w ) {
                OmfCli::WriteErr( std::format(
                    "Warning: Record #{} (type 0x{:02X}) at offset 0x{:X} has bad checksum (expected 0x{:02X}, got 0x{:02X})\n",
                    w.recordIndex,
                    static_cast<unsigned>( w.recordType ),
                    w.fileOffset,
                    static_cast<unsigned>( w.expectedChecksum ),
                    static_cast<unsigned>( w.actualChecksum )
                ) );
            };

            Omf::OmfFile       objFile { Omf::OmfFile::LoadFromFile( inputPath, loadOpts ) };
            std::size_t  const count   { objFile.RenameSymbol( *oldSymbol, *newSymbol )    };
            OmfCli::WriteOut( std::format(
                "Renamed {} occurrence(s) of '{}' -> '{}'.\n",
                count,
                OmfCli::DecodeOmfString( Omf::DemangleSymbol( *oldSymbol, demangleStyle ), codePage ),
                OmfCli::DecodeOmfString( Omf::DemangleSymbol( *newSymbol, demangleStyle ), codePage )
            ) );

            objFile.SaveToFile( outputPath );
            OmfCli::WriteOut( std::format(
                "Saved {} OMF record(s) to {}.\n",
                objFile.GetRecords( ).size( ),
                OmfCli::PathToUtf8( outputPath )
            ) );
            return 0;
        } catch ( Omf::OmfParseException const& ex ) {
            OmfCli::WriteErr( std::format(
                "OMF parse error at offset 0x{:X} (record 0x{:02X}): {}\n",
                ex.GetFileOffset( ),
                static_cast<unsigned>( ex.GetRecordType( ) ),
                ex.what( )
            ) );
            return 2;
        } catch ( std::exception const& ex ) {
            OmfCli::WriteErr( std::format( "Error: {}\n", ex.what( ) ) );
            return 3;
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
