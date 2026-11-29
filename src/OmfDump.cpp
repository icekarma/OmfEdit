#include <omf/Omf.h>
#include "OmfCli.h"

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

    struct DumpOptions {
        bool               showRawPayload { false                    };
        bool               expandLidata   { false                    };
        bool               summaryOnly    { false                    };
        Omf::DemangleStyle demangleStyle  { Omf::DemangleStyle::None };
        OmfCli::CodePage   codePage       {                          };
    };

    // Tracks 1-based OMF tables within the current module so indices in SEGDEF,
    // GRPDEF, PUBDEF, COMDAT, and FIXUPP can be printed with resolved names.
    class ModuleContext {

    public:

        explicit ModuleContext(
            Omf::DemangleStyle const demangleStyle = Omf::DemangleStyle::None,
            OmfCli::CodePage const   codePage      = { }
        ) noexcept:
            _demangleStyle { demangleStyle },
            _codePage      { codePage      }
        {
            /*empty*/
        }

        void Reset( ) {
            _lnames   .clear( );
            _segments .clear( );
            _groups   .clear( );
            _externals.clear( );
            for ( auto& t : _targetThreads ) {
                t.reset( );
            }
            for ( auto& f : _frameThreads ) {
                f.reset( );
            }
        }

        std::size_t AddLname( std::string_view const name ) {
            _lnames.emplace_back( name );
            return _lnames.size( );
        }

        std::size_t AddSegment( Omf::NameIndex const segNameIdx, Omf::NameIndex const classNameIdx ) {
            std::string label { OmfCli::DecodeOmfString( ResolveNameRaw(   segNameIdx ), _codePage ) };
            std::string cls   { OmfCli::DecodeOmfString( ResolveNameRaw( classNameIdx ), _codePage ) };
            if ( !cls.empty( ) ) {
                label += " [class " + cls + "]";
            }
            _segments.push_back( std::move( label ) );
            return _segments.size( );
        }

        std::size_t AddGroup( Omf::NameIndex const groupNameIdx ) {
            _groups.push_back( OmfCli::DecodeOmfString( ResolveNameRaw( groupNameIdx ), _codePage ) );
            return _groups.size( );
        }

        std::size_t AddExternal( std::string_view const name ) {
            _externals.emplace_back( name );
            return _externals.size( );
        }

        std::size_t AddComdatExternal( Omf::NameIndex const logicalNameIdx ) {
            _externals.push_back( ResolveNameRaw( logicalNameIdx ) );
            return _externals.size( );
        }

        void SetThread( Omf::OmfFixuppRecord::ThreadSubrecord const& trd ) {
            std::uint8_t const num { static_cast<std::uint8_t>( trd.threadNumber & 0x03u ) };
            if ( trd.isFrameThread ) {
                _frameThreads[num] = trd;
            } else {
                _targetThreads[num] = trd;
            }
        }

        std::optional<Omf::OmfFixuppRecord::ThreadSubrecord> GetTargetThread( std::uint8_t const num ) const {
            return _targetThreads[num & 0x03u];
        }

        std::optional<Omf::OmfFixuppRecord::ThreadSubrecord> GetFrameThread( std::uint8_t const num ) const {
            return _frameThreads[num & 0x03u];
        }

        std::string ResolveNameRaw( Omf::NameIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "";
            }
            if ( idx.value <= _lnames.size( ) ) {
                return _lnames[idx.value - 1u];
            }
            return "<out-of-range>";
        }

        std::string FormatNameIndex( Omf::NameIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "0 (none)";
            }
            if ( idx.value <= _lnames.size( ) ) {
                return std::format( "#{} (\"{}\")", idx.value, OmfCli::DecodeOmfString( _lnames[idx.value - 1u], _codePage ) );
            }
            return std::format( "#{} (\"<out-of-range>\")", idx.value );
        }

        std::string FormatSymbolNameIndex( Omf::NameIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "0 (none)";
            }
            if ( idx.value <= _lnames.size( ) ) {
                return std::format(
                    "#{} (\"{}\")",
                    idx.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( _lnames[idx.value - 1u], _demangleStyle ), _codePage )
                );
            }
            return std::format( "#{} (\"<out-of-range>\")", idx.value );
        }

        std::string FormatSegmentIndex( Omf::SegmentIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "0 (none)";
            }
            if ( idx.value <= _segments.size( ) ) {
                return std::format( "#{} ({})", idx.value, _segments[idx.value - 1u] );
            }
            return std::format( "#{} (<unresolved segment>)", idx.value );
        }

        std::string FormatGroupIndex( Omf::GroupIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "0 (none)";
            }
            if ( idx.value <= _groups.size( ) ) {
                return std::format( "#{} ({})", idx.value, _groups[idx.value - 1u] );
            }
            return std::format( "#{} (<unresolved group>)", idx.value );
        }

        std::string FormatExternalIndex( Omf::ExternalIndex const idx ) const {
            if ( !idx.IsValid( ) ) {
                return "0 (none)";
            }
            if ( idx.value <= _externals.size( ) ) {
                return std::format(
                    "#{} (\"{}\")",
                    idx.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( _externals[idx.value - 1u], _demangleStyle ), _codePage )
                );
            }
            return std::format( "#{} (<unresolved ext>)", idx.value );
        }

    private:

        Omf::DemangleStyle                                   _demangleStyle;
        OmfCli::CodePage                                     _codePage;
        std::vector<std::string>                             _lnames;
        std::vector<std::string>                             _segments;
        std::vector<std::string>                             _groups;
        std::vector<std::string>                             _externals;
        std::optional<Omf::OmfFixuppRecord::ThreadSubrecord> _targetThreads[4];
        std::optional<Omf::OmfFixuppRecord::ThreadSubrecord> _frameThreads[4];

    };

    //=========================================================================
    // Formatting helpers
    //=========================================================================

    constexpr bool IsTextComentClass( std::uint8_t const cls ) noexcept {
        switch ( cls ) {
            case 0x00: // Translator / Compiler Identification
            case 0x01: // Intel Copyright Notice
            case 0x81: // Library Specifier
            case 0x9F: // Default Library Search Name
            case 0xA3: // Library Module Name (LIBMOD)
            case 0xA4: // Executable String (EXESTR)
            case 0xE9: // Borland Dependency File
                return true;
            default:
                return false;
        }
    }

    bool IsPrintable( std::span<std::byte const> const bytes, bool const allowHighBytes ) {
        for ( std::byte const b : bytes ) {
            unsigned char const c { std::to_integer<unsigned char>( b ) };
            bool const isAsciiPrint { ( c >= 0x20u ) && ( c <= 0x7Eu ) };
            bool const isHighPrint  { allowHighBytes && ( c >= 0x80u ) && ( c <= 0xFEu ) };
            if ( !isAsciiPrint && !isHighPrint && ( c != '\t' ) && ( c != '\r' ) && ( c != '\n' ) ) {
                return false;
            }
        }
        return true;
    }

    // Collapses DOS CRLF (\r\n) and standalone CR (\r) to LF (\n) so Windows text-mode
    // output does not double-emit \r\r\n when dumping DOS COMENT strings.
    std::string NormalizeLineEndings( std::string_view const text ) {
        std::string out;
        out.reserve( text.size( ) );
        for ( std::size_t i { }, limit { text.size( ) }; i < limit; ++i ) {
            if ( text[i] == '\r' ) {
                if ( ( ( i + 1u ) < limit ) && ( text[i + 1u] == '\n' ) ) {
                    ++i;
                }
                out.push_back( '\n' );
            } else {
                out.push_back( text[i] );
            }
        }
        return out;
    }

    std::string Hex8( std::uint8_t const val ) {
        return std::format( "0x{:02X}", static_cast<unsigned>( val ) );
    }

    std::string Hex16( std::uint16_t const val ) {
        return std::format( "0x{:04X}", static_cast<unsigned>( val ) );
    }

    std::string Hex32( std::uint32_t const val ) {
        return std::format( "0x{:08X}", val );
    }

    std::string HexOffset( std::uint32_t const val, bool const is32Bit ) {
        return is32Bit ? Hex32( val ) : Hex16( static_cast<std::uint16_t>( val ) );
    }

    std::string_view GetRecordTypeName( Omf::RecordType const type ) noexcept {
        using Omf::RecordType;
        switch ( type ) {
            case RecordType::Rheadr:      return "RHEADR";
            case RecordType::Regint:      return "REGINT";
            case RecordType::Redata:      return "REDATA";
            case RecordType::Ridata:      return "RIDATA";
            case RecordType::Ovldef:      return "OVLDEF";
            case RecordType::Endrec:      return "ENDREC";
            case RecordType::Blkdef:      return "BLKDEF";
            case RecordType::Blkdef32:    return "BLKDEF32";
            case RecordType::Blkend:      return "BLKEND";
            case RecordType::Blkend32:    return "BLKEND32";
            case RecordType::Debsym:      return "DEBSYM";
            case RecordType::Theadr:      return "THEADR";
            case RecordType::Lheadr:      return "LHEADR";
            case RecordType::Pedata:      return "PEDATA";
            case RecordType::Pidata:      return "PIDATA";
            case RecordType::Coment:      return "COMENT";
            case RecordType::Modend:      return "MODEND";
            case RecordType::Modend32:    return "MODEND32";
            case RecordType::Extdef:      return "EXTDEF";
            case RecordType::Typdef:      return "TYPDEF";
            case RecordType::Pubdef:      return "PUBDEF";
            case RecordType::Pubdef32:    return "PUBDEF32";
            case RecordType::Locsym:      return "LOCSYM";
            case RecordType::Locsym32:    return "LOCSYM32";
            case RecordType::Linnum:      return "LINNUM";
            case RecordType::Linnum32:    return "LINNUM32";
            case RecordType::Lnames:      return "LNAMES";
            case RecordType::Segdef:      return "SEGDEF";
            case RecordType::Segdef32:    return "SEGDEF32";
            case RecordType::Grpdef:      return "GRPDEF";
            case RecordType::Fixupp:      return "FIXUPP";
            case RecordType::Fixupp32:    return "FIXUPP32";
            case RecordType::Ledata:      return "LEDATA";
            case RecordType::Ledata32:    return "LEDATA32";
            case RecordType::Lidata:      return "LIDATA";
            case RecordType::Lidata32:    return "LIDATA32";
            case RecordType::Libhed:      return "LIBHED";
            case RecordType::Libnam:      return "LIBNAM";
            case RecordType::Libloc:      return "LIBLOC";
            case RecordType::Libdic:      return "LIBDIC";
            case RecordType::Comdef:      return "COMDEF";
            case RecordType::Bakpat:      return "BAKPAT";
            case RecordType::Bakpat32:    return "BAKPAT32";
            case RecordType::Lextdef:     return "LEXTDEF";
            case RecordType::Lextdef32:   return "LEXTDEF32";
            case RecordType::Lpubdef:     return "LPUBDEF";
            case RecordType::Lpubdef32:   return "LPUBDEF32";
            case RecordType::Lcomdef:     return "LCOMDEF";
            case RecordType::Cextdef:     return "CEXTDEF";
            case RecordType::Comdat:      return "COMDAT";
            case RecordType::Comdat32:    return "COMDAT32";
            case RecordType::Linsym:      return "LINSYM";
            case RecordType::Linsym32:    return "LINSYM32";
            case RecordType::Alias:       return "ALIAS";
            case RecordType::Nbkpat:      return "NBKPAT";
            case RecordType::Nbkpat32:    return "NBKPAT32";
            case RecordType::Llnames:     return "LLNAMES";
            case RecordType::Vernum:      return "VERNUM";
            case RecordType::Vendext:     return "VENDEXT";
            case RecordType::MsLibHeader: return "MSLIBHDR";
            case RecordType::MsLibEnd:    return "MSLIBEND";
            default:                      return "UNKNOWN";
        }
    }

    std::string_view GetComentClassDescription( std::uint8_t const cls ) noexcept {
        switch ( cls ) {
            case 0x00: return "Translator / Compiler Identification";
            case 0x01: return "Intel Copyright Notice";
            case 0x81: return "Library Specifier ( Deprecated )";
            case 0x9C: return "MS-DOS Version ( Deprecated )";
            case 0x9D: return "Memory Model & Processor Options";
            case 0x9E: return "DOSSEG Segment Ordering Directive";
            case 0x9F: return "Default Library Search Name";
            case 0xA0: return "OMF Extension ( IMPDEF / EXPDEF / INCDEF / LNKDIR )";
            case 0xA1: return "Symbolic Debug Information ( New OMF / CodeView )";
            case 0xA2: return "Linker Pass 2 Marker";
            case 0xA3: return "Library Module Name ( LIBMOD )";
            case 0xA4: return "Executable String ( EXESTR )";
            case 0xA6: return "Incremental Compilation Error ( INCERR )";
            case 0xA7: return "No Segment Padding ( NOPAD )";
            case 0xA8: return "Weak External ( WKEXT )";
            case 0xA9: return "Lazy External ( LZEXT )";
            case 0xAA: return "Phar Lap Comment";
            case 0xDA: return "Comment / Pragmas";
            case 0xDB: return "Compiler Timestamp / Options";
            case 0xDC: return "User / Date Stamp";
            case 0xDD: return "Timestamp / Dependencies";
            case 0xDF: return "QuickC / CodeView Options";
            case 0xE9: return "Borland Dependency File";
            default:   return "Vendor / Custom Comment Class";
        }
    }

    std::string_view GetAlignmentName( Omf::OmfSegdefRecord::Alignment const align ) noexcept {
        using Alignment = Omf::OmfSegdefRecord::Alignment;
        switch ( align ) {
            case Alignment::Absolute:             return "Absolute (A=0)";
            case Alignment::ByteRelocatable:      return "Byte / 1-byte (A=1)";
            case Alignment::WordRelocatable:      return "Word / 2-byte (A=2)";
            case Alignment::ParagraphRelocatable: return "Paragraph / 16-byte (A=3)";
            case Alignment::PageRelocatable:      return "Page / 256-byte (A=4)";
            case Alignment::DwordRelocatable:     return "Dword / 4-byte (A=5)";
            case Alignment::LoadTimeParagraph:    return "Load-Time Paragraph / LTL (A=6)";
            default:                              return "Unknown Alignment";
        }
    }

    std::string_view GetCombinationName( Omf::OmfSegdefRecord::Combination const comb ) noexcept {
        using Combination = Omf::OmfSegdefRecord::Combination;
        switch ( comb ) {
            case Combination::Private: return "Private (C=0)";
            case Combination::Public:  return "Public (C=2)";
            case Combination::Public4: return "Public (C=4)";
            case Combination::Stack:   return "Stack (C=5)";
            case Combination::Common:  return "Common (C=6)";
            case Combination::Public7: return "Public (C=7)";
            default:                   return "Reserved/Unknown";
        }
    }

    std::string_view GetFixupLocationName( Omf::FixupLocationType const loc ) noexcept {
        using Omf::FixupLocationType;
        switch ( loc ) {
            case FixupLocationType::LowByte:          return "LowByte (8-bit lobyte, loc=0)";
            case FixupLocationType::Offset16:         return "Offset16 (16-bit offset, loc=1)";
            case FixupLocationType::SegmentBase:      return "SegmentBase (16-bit base, loc=2)";
            case FixupLocationType::FarPointer16_16:  return "FarPtr16:16 (32-bit far ptr, loc=3)";
            case FixupLocationType::HighByte:         return "HighByte (8-bit hibyte, loc=4)";
            case FixupLocationType::LoaderResolved16: return "LoaderResolved16 (16-bit offset, loc=5)";
            case FixupLocationType::Offset32:         return "Offset32 (32-bit offset, loc=9)";
            case FixupLocationType::FarPointer16_32:  return "FarPtr16:32 (48-bit far ptr, loc=11)";
            case FixupLocationType::LoaderResolved32: return "LoaderResolved32 (32-bit offset, loc=13)";
            default:                                  return "Unknown Location Type";
        }
    }

    std::string FormatFrameMethod( std::uint8_t const method, std::uint16_t const datum, ModuleContext const& ctx ) {
        switch ( method & 0x07u ) {
            case 0:  return "F0: Segment "  + ctx.FormatSegmentIndex( Omf::SegmentIndex { datum } );
            case 1:  return "F1: Group "    + ctx.FormatGroupIndex( Omf::GroupIndex { datum } );
            case 2:  return "F2: External " + ctx.FormatExternalIndex( Omf::ExternalIndex { datum } );
            case 3:  return "F3: Explicit Frame " + Hex16( datum );
            case 4:  return "F4: Location Segment (inferred from data record)";
            case 5:  return "F5: Target's Frame (determined by target)";
            default: return std::format( "F{}: Reserved", method );
        }
    }

    std::string FormatTargetMethod( std::uint8_t const method, std::uint16_t const datum, ModuleContext const& ctx ) {
        switch ( method & 0x03u ) {
            case 0:  return std::format( "T{}: Segment {}",        method, ctx.FormatSegmentIndex( Omf::SegmentIndex { datum } ) );
            case 1:  return std::format( "T{}: Group {}",          method, ctx.FormatGroupIndex( Omf::GroupIndex { datum } ) );
            case 2:  return std::format( "T{}: External {}",       method, ctx.FormatExternalIndex( Omf::ExternalIndex { datum } ) );
            case 3:  return std::format( "T{}: Explicit Frame {}", method, Hex16( datum ) );
            default: return "Unknown Target";
        }
    }

    void PrintFixupTargetSpec( Omf::FixupTargetSpec const& spec, bool const is32Bit, ModuleContext const& ctx, std::string_view const indent ) {
        OmfCli::WriteOut( std::format( "{}Frame  : ", indent ) );
        if ( spec.frameUsesThread ) {
            std::uint8_t const tNum { static_cast<std::uint8_t>( spec.frameMethodOrThread & 0x03u ) };
            if ( auto const trd { ctx.GetFrameThread( tNum ) }; trd ) {
                OmfCli::WriteOut( std::format( "Thread #{} -> [{}]\n", static_cast<unsigned>( tNum ), FormatFrameMethod( trd->method, trd->index, ctx ) ) );
            } else {
                OmfCli::WriteOut( std::format( "Thread #{} -> [<unset frame thread>]\n", static_cast<unsigned>( tNum ) ) );
            }
        } else {
            OmfCli::WriteOut( std::format( "{}\n", FormatFrameMethod( spec.frameMethodOrThread, spec.frameDatum.value_or( 0 ), ctx ) ) );
        }

        OmfCli::WriteOut( std::format( "{}Target : ", indent ) );
        if ( spec.targetUsesThread ) {
            std::uint8_t const tNum { static_cast<std::uint8_t>( spec.targetMethodOrThread & 0x03u ) };
            if ( auto const trd { ctx.GetTargetThread( tNum ) }; trd ) {
                OmfCli::WriteOut( std::format( "Thread #{} -> [{}]", static_cast<unsigned>( tNum ), FormatTargetMethod( trd->method, trd->index, ctx ) ) );
            } else {
                OmfCli::WriteOut( std::format( "Thread #{} -> [<unset target thread>]", static_cast<unsigned>( tNum ) ) );
            }
        } else {
            OmfCli::WriteOut( FormatTargetMethod( spec.targetMethodOrThread, spec.targetDatum.value_or( 0 ), ctx ) );
        }

        if ( spec.targetDisplacement.has_value( ) ) {
            OmfCli::WriteOut( std::format( " + Disp {}\n", HexOffset( *spec.targetDisplacement, is32Bit ) ) );
        } else {
            OmfCli::WriteOut( " (No Displacement, P=1)\n" );
        }
    }

    void PrintHexDump( std::span<std::byte const> const data, std::uint32_t const startOffset = 0, std::string_view const indent = "      " ) {
        if ( data.empty( ) ) {
            OmfCli::WriteOut( std::format( "{}<empty data>\n", indent ) );
            return;
        }

        std::string line;
        line.reserve( 96u );
        for ( std::size_t i { }, limit { data.size( ) }; i < limit; i += 16u ) {
            std::size_t const lineCount { std::min<std::size_t>( 16u, data.size( ) - i ) };
            line.clear( );
            line.append( indent );
            line.append( Hex32( startOffset + static_cast<std::uint32_t>( i ) ) );
            line.append( " : " );

            for ( std::size_t j { }; j < 16u; ++j ) {
                if ( j == 8u ) {
                    line.push_back( ' ' );
                }
                if ( j < lineCount ) {
                    line.append( std::format( "{:02X} ", std::to_integer<unsigned>( data[i + j] ) ) );
                } else {
                    line.append( "   " );
                }
            }

            line.append( " |" );
            for ( std::size_t j { }; j < lineCount; ++j ) {
                unsigned char const ch { std::to_integer<unsigned char>( data[i + j] ) };
                line.push_back( ( ( ch >= 0x20u ) && ( ch <= 0x7Eu ) ) ? static_cast<char>( ch ) : '.' );
            }
            line.append( "|\n" );
            OmfCli::WriteOut( line );
        }
    }

    void PrintIteratedDataBlocks( std::vector<Omf::OmfLidataRecord::IteratedDataBlock> const& blocks, std::string const& indent = "      " ) {
        std::string const newIndent { indent + "  " };
        for ( std::size_t i { }, limit { blocks.size( ) }; i < limit; ++i ) {
            auto const& block { blocks[i] };
            if ( std::holds_alternative<std::vector<std::byte>>( block.content ) ) {
                auto const& bytes { std::get<std::vector<std::byte>>( block.content ) };
                OmfCli::WriteOut( std::format( "{}Block [{}]: Repeat={}, leaf bytes ({} bytes):\n", indent, i, block.repeatCount, bytes.size( ) ) );
                PrintHexDump( bytes, 0, newIndent );
            } else {
                auto const& nested { std::get<std::vector<Omf::OmfLidataRecord::IteratedDataBlock>>( block.content ) };
                OmfCli::WriteOut( std::format( "{}Block [{}]: Repeat={}, nested blocks ({}):\n", indent, i, block.repeatCount, nested.size( ) ) );
                PrintIteratedDataBlocks( nested, newIndent );
            }
        }
    }

    //=========================================================================
    // Per-record verbose printer
    //=========================================================================

    void DumpRecordDetails( Omf::OmfRecord const& rec, ModuleContext& ctx, DumpOptions const& opts ) {
        bool const is32 { rec.Is32Bit( ) };

        if ( auto const* hdr { rec.As<Omf::OmfHeaderRecord>( ) }; hdr ) {
            ctx.Reset( );
            OmfCli::WriteOut( std::format(
                "    Header kind : {}\n"
                "    Module name : \"{}\"\n",
                hdr->IsLibraryHeader( ) ? "LHEADR (Library Module)" : "THEADR (Translator Module)",
                OmfCli::DecodeOmfString( hdr->GetModuleName( ), opts.codePage )
            ) );
        } else if ( auto const* rhdr { rec.As<Omf::OmfRheadrRecord>( ) }; rhdr ) {
            ctx.Reset( );
            OmfCli::WriteOut( std::format(
                "    Module name : \"{}\"\n"
                "    Module type : {}\n",
                OmfCli::DecodeOmfString( rhdr->GetModuleName( ), opts.codePage ),
                Hex8( rhdr->GetModuleType( ) )
            ) );
            if ( !rhdr->GetTrailingAttributes( ).empty( ) ) {
                OmfCli::WriteOut( std::format( "    Attributes  : {} byte(s)\n", rhdr->GetTrailingAttributes( ).size( ) ) );
                PrintHexDump( rhdr->GetTrailingAttributes( ), 0, "      " );
            }
        } else if ( auto const* coment { rec.As<Omf::OmfComentRecord>( ) }; coment ) {
            std::uint8_t const cls  { coment->GetCommentClass( ) };
            auto const         data { coment->GetCommentData( )  };

            OmfCli::WriteOut( std::format(
                "    Flags       : NoPurge={}, NoList={}\n"
                "    Class       : {} ({})\n",
                ( coment->IsNoPurge( ) ? "true" : "false" ), ( coment->IsNoList( ) ? "true" : "false" ),
                Hex8( cls ), GetComentClassDescription( cls )
            ) );

            // Print comment data as text when printable (allowing high-bit code page bytes on known text classes)
            if ( IsPrintable( data, IsTextComentClass( cls ) ) ) {
                std::string_view const rawText( reinterpret_cast<char const*>( data.data( ) ), data.size( ) );
                std::string const      text { NormalizeLineEndings( OmfCli::DecodeOmfString( rawText, opts.codePage ) ) };
                OmfCli::WriteOut( std::format( "    Text        : \"{}\"\n", text ) );
            }
            if ( !data.empty( ) ) {
                OmfCli::WriteOut( std::format( "    Data bytes  : {} byte(s)\n", data.size( ) ) );
                PrintHexDump( data, 0, "      " );
            }
        } else if ( auto const* lnames { rec.As<Omf::OmfLnamesRecord>( ) }; lnames ) {
            auto const& names { lnames->GetNames( ) };
            OmfCli::WriteOut( std::format(
                "    Scope       : {}\n"
                "    Name count  : {}\n",
                ( lnames->IsLocal( ) ? "LLNAMES (Local)" : "LNAMES (Global)" ),
                names.size( )
            ) );
            for ( auto const& name : names ) {
                std::size_t const oneBasedIdx { ctx.AddLname( name ) };
                OmfCli::WriteOut( std::format( "      Name #{:3} : \"{}\"\n", oneBasedIdx, OmfCli::DecodeOmfString( name, opts.codePage ) ) );
            }
        } else if ( auto const* seg { rec.As<Omf::OmfSegdefRecord>( ) }; seg ) {
            std::size_t const segNumber { ctx.AddSegment( seg->GetSegmentNameIndex( ), seg->GetClassNameIndex( ) ) };
            OmfCli::WriteOut( std::format(
                "    Segment #   : {}\n"
                "    Segment name: {}\n"
                "    Class name  : {}\n"
                "    Overlay name: {}\n"
                "    Alignment   : {}\n"
                "    Combination : {}\n"
                "    Attributes  : Big/MaxLength={}, Use32={}\n"
                "    Seg length  : {} ({})\n",
                segNumber,
                ctx.FormatNameIndex( seg->GetSegmentNameIndex( ) ),
                ctx.FormatNameIndex( seg->  GetClassNameIndex( ) ),
                ctx.FormatNameIndex( seg->GetOverlayNameIndex( ) ),
                GetAlignmentName( seg->GetAlignment( ) ),
                GetCombinationName( seg->GetCombination( ) ),
                seg->IsMaxLength( ) ? "true (64K/4G)" : "false",
                seg->IsUse32( ) ? "true (32-bit)" : "false (16-bit)",
                HexOffset( seg->GetSegmentLength( ), is32 ),
                seg->GetSegmentLength( )
            ) );
            if ( seg->GetAlignment( ) == Omf::OmfSegdefRecord::Alignment::Absolute ) {
                OmfCli::WriteOut( std::format(
                    "    Abs address : Frame={}, Offset={}\n",
                    Hex16( seg->GetAbsoluteFrame( ).value_or( 0 ) ),
                    Hex8( seg->GetAbsoluteOffset( ).value_or( 0 ) )
                ) );
            }
        } else if ( auto const* grp { rec.As<Omf::OmfGrpdefRecord>( ) }; grp ) {
            std::size_t const grpNumber { ctx.AddGroup( grp->GetGroupNameIndex( ) ) };
            auto const&       comps     { grp->GetComponents( )                     };
            OmfCli::WriteOut( std::format(
                "    Group #     : {}\n"
                "    Group name  : {}\n"
                "    Components  : {}\n",
                grpNumber,
                ctx.FormatNameIndex( grp->GetGroupNameIndex( ) ),
                comps.size( )
            ) );
            for ( std::size_t i { }, limit { comps.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{}] Descriptor={}, Segment={}\n",
                    i,
                    Hex8( comps[i].descriptor ),
                    ctx.FormatSegmentIndex( comps[i].segmentIndex )
                ) );
            }
        } else if ( auto const* pub { rec.As<Omf::OmfPubdefRecord>( ) }; pub ) {
            auto const& syms { pub->GetSymbols( ) };
            OmfCli::WriteOut( std::format(
                "    Visibility  : {}\n"
                "    Base group  : {}\n"
                "    Base segment: {}\n",
                pub->IsLocal( ) ? "Local (LPUBDEF)" : "Public (PUBDEF)",
                ctx.FormatGroupIndex( pub->GetBaseGroup( ) ),
                ctx.FormatSegmentIndex( pub->GetBaseSegment( ) )
            ) );
            if ( pub->GetBaseFrame( ).has_value( ) ) {
                OmfCli::WriteOut( std::format( "    Base frame  : {}\n", Hex16( *pub->GetBaseFrame( ) ) ) );
            }
            OmfCli::WriteOut( std::format( "    Symbol count: {}\n", syms.size( ) ) );
            for ( std::size_t i { }, limit { syms.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Offset={}, Type=#{}, Name=\"{}\"\n",
                    i,
                    HexOffset( syms[i].offset, is32 ),
                    syms[i].typeIndex.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( syms[i].name, opts.demangleStyle ), opts.codePage )
                ) );
            }
        } else if ( auto const* ext { rec.As<Omf::OmfExtdefRecord>( ) }; ext ) {
            auto const& syms { ext->GetSymbols( ) };
            OmfCli::WriteOut( std::format(
                "    Visibility  : {}\n"
                "    Symbol count: {}\n",
                ext->IsLocal( ) ? "Local (LEXTDEF)" : "Global (EXTDEF)",
                syms.size( )
            ) );
            for ( auto const& sym : syms ) {
                std::size_t const extIdx { ctx.AddExternal( sym.name ) };
                OmfCli::WriteOut( std::format(
                    "      Ext #{:3} : Type=#{}, Name=\"{}\"\n",
                    extIdx,
                    sym.typeIndex.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( sym.name, opts.demangleStyle ), opts.codePage )
                ) );
            }
        } else if ( auto const* cext { rec.As<Omf::OmfCextdefRecord>( ) }; cext ) {
            auto const& exts { cext->GetExternals( ) };
            OmfCli::WriteOut( std::format( "    External Cnt: {}\n", exts.size( ) ) );
            for ( auto const& e : exts ) {
                std::size_t const extIdx { ctx.AddComdatExternal( e.logicalNameIndex ) };
                OmfCli::WriteOut( std::format(
                    "      Ext #{:3} : LogicalName={}, Type=#{}\n",
                    extIdx,
                    ctx.FormatSymbolNameIndex( e.logicalNameIndex ),
                    e.typeIndex.value
                ) );
            }
        } else if ( auto const* typ { rec.As<Omf::OmfTypdefRecord>( ) }; typ ) {
            OmfCli::WriteOut( std::format(
                "    Type name   : \"{}\"\n"
                "    Descriptor  : {} byte(s)\n",
                OmfCli::DecodeOmfString( typ->GetTypeName( ), opts.codePage ),
                typ->GetRawTypeDescriptor( ).size( )
            ) );
            PrintHexDump( typ->GetRawTypeDescriptor( ), 0, "      " );
        } else if ( auto const* loc { rec.As<Omf::OmfLocsymRecord>( ) }; loc ) {
            auto const& syms { loc->GetSymbols( ) };
            OmfCli::WriteOut( std::format(
                "    Base group  : {}\n"
                "    Base segment: {}\n",
                ctx.FormatGroupIndex( loc->GetBaseGroup( ) ),
                ctx.FormatSegmentIndex( loc->GetBaseSegment( ) )
            ) );
            if ( loc->GetBaseFrame( ).has_value( ) ) {
                OmfCli::WriteOut( std::format( "    Base frame  : {}\n", Hex16( *loc->GetBaseFrame( ) ) ) );
            }
            OmfCli::WriteOut( std::format( "    Symbol count: {}\n", syms.size( ) ) );
            for ( std::size_t i { }, limit { syms.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Offset={}, Type=#{}, Name=\"{}\"\n",
                    i,
                    HexOffset( syms[i].offset, is32 ),
                    syms[i].typeIndex.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( syms[i].name, opts.demangleStyle ), opts.codePage )
                ) );
            }
        } else if ( auto const* lin { rec.As<Omf::OmfLinnumRecord>( ) }; lin ) {
            auto const& entries { lin->GetEntries( ) };
            OmfCli::WriteOut( std::format(
                "    Base group  : {}\n"
                "    Base segment: {}\n"
                "    Line entries: {}\n",
                ctx.FormatGroupIndex( lin->GetBaseGroup( ) ),
                ctx.FormatSegmentIndex( lin->GetBaseSegment( ) ),
                entries.size( )
            ) );
            for ( std::size_t i { }, limit { entries.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Line {:5} -> Offset {}\n",
                    i,
                    entries[i].lineNumber,
                    HexOffset( entries[i].offset, is32 )
                ) );
            }
        } else if ( auto const* linsym { rec.As<Omf::OmfLinsymRecord>( ) }; linsym ) {
            auto const& entries { linsym->GetEntries( ) };
            OmfCli::WriteOut( std::format(
                "    Flags       : {} ({})\n"
                "    Symbol name : {}\n"
                "    Line entries: {}\n",
                Hex8( linsym->GetFlags( ) ),
                linsym->IsContinuation( ) ? "Continuation" : "First/Primary",
                ctx.FormatSymbolNameIndex( linsym->GetSymbolNameIndex( ) ),
                entries.size( )
            ) );
            for ( std::size_t i { }, limit { entries.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Line {:5} -> Offset {}\n",
                    i,
                    entries[i].lineNumber,
                    HexOffset( entries[i].offset, is32 )
                ) );
            }
        } else if ( auto const* ledata { rec.As<Omf::OmfLedataRecord>( ) }; ledata ) {
            auto const data { ledata->GetData( ) };
            OmfCli::WriteOut( std::format(
                "    Segment     : {}\n"
                "    Data offset : {}\n"
                "    Data length : {} byte(s)\n",
                ctx.FormatSegmentIndex( ledata->GetSegmentIndex( ) ),
                HexOffset( ledata->GetDataOffset( ), is32 ),
                data.size( )
            ) );
            PrintHexDump( data, ledata->GetDataOffset( ), "      " );
        } else if ( auto const* lidata { rec.As<Omf::OmfLidataRecord>( ) }; lidata ) {
            OmfCli::WriteOut( std::format(
                "    Segment     : {}\n"
                "    Data offset : {}\n"
                "    Top blocks  : {}\n",
                ctx.FormatSegmentIndex( lidata->GetSegmentIndex( ) ),
                HexOffset( lidata->GetDataOffset( ), is32 ),
                lidata->GetBlocks( ).size( )
            ) );
            PrintIteratedDataBlocks( lidata->GetBlocks( ), "      " );
            if ( opts.expandLidata ) {
                auto const expanded { lidata->ExpandData( ) };
                OmfCli::WriteOut( std::format( "    Expanded    : {} byte(s)\n", expanded.size( ) ) );
                PrintHexDump( expanded, lidata->GetDataOffset( ), "      " );
            }
        } else if ( auto const* fixupp { rec.As<Omf::OmfFixuppRecord>( ) }; fixupp ) {
            auto const& subs { fixupp->GetSubrecords( ) };
            OmfCli::WriteOut( std::format( "    Subrecords  : {}\n", subs.size( ) ) );
            for ( std::size_t i { }, limit { subs.size( ) }; i < limit; ++i ) {
                if ( std::holds_alternative<Omf::OmfFixuppRecord::ThreadSubrecord>( subs[i] ) ) {
                    auto const& trd { std::get<Omf::OmfFixuppRecord::ThreadSubrecord>( subs[i] ) };
                    ctx.SetThread( trd );
                    OmfCli::WriteOut( std::format(
                        "      [{:3}] THREAD ({} Thread #{}): {}\n",
                        i,
                        trd.isFrameThread ? "Frame" : "Target",
                        static_cast<unsigned>( trd.threadNumber ),
                        trd.isFrameThread
                            ? FormatFrameMethod( trd.method, trd.index, ctx )
                            : FormatTargetMethod( trd.method, trd.index, ctx )
                    ) );
                } else {
                    auto const& fix { std::get<Omf::OmfFixuppRecord::FixupSubrecord>( subs[i] ) };
                    OmfCli::WriteOut( std::format(
                        "      [{:3}] FIXUP at DataRecordOffset={} ({}):\n"
                        "            Mode   : {}\n"
                        "            Loc    : {}\n",
                        i,
                        Hex16( fix.dataRecordOffset ),
                        fix.dataRecordOffset,
                        fix.isSegmentRelative ? "Segment-Relative (M=1)" : "Self-Relative (M=0)",
                        GetFixupLocationName( fix.location )
                    ) );
                    PrintFixupTargetSpec( fix.target, is32, ctx, "            " );
                }
            }
        } else if ( auto const* comdef { rec.As<Omf::OmfComdefRecord>( ) }; comdef ) {
            auto const& syms { comdef->GetSymbols( ) };
            OmfCli::WriteOut( std::format(
                "    Visibility  : {}\n"
                "    Symbol count: {}\n",
                comdef->IsLocal( ) ? "Local (LCOMDEF)" : "Global (COMDEF)",
                syms.size( )
            ) );
            for ( auto const& sym : syms ) {
                std::size_t const extIdx { ctx.AddExternal( sym.name ) };
                bool const        isFar  { sym.dataSegmentType == static_cast<std::uint8_t>( Omf::OmfComdefRecord::DataSegmentType::FarComm )  };
                bool const        isNear { sym.dataSegmentType == static_cast<std::uint8_t>( Omf::OmfComdefRecord::DataSegmentType::NearComm ) };
                OmfCli::WriteOut( std::format(
                    "      Ext #{:3} : Name=\"{}\", Type=#{}, SegType={} ({})",
                    extIdx,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( sym.name, opts.demangleStyle ), opts.codePage ),
                    sym.typeIndex.value,
                    Hex8( sym.dataSegmentType ),
                    isFar ? "FAR_COMM" : ( isNear ? "NEAR_COMM" : "SegIdx" )
                ) );
                if ( isFar ) {
                    OmfCli::WriteOut( std::format(
                        ", Elements={}, ElemSize={} (Total={} bytes)\n",
                        sym.elementCount,
                        sym.elementSize,
                        sym.elementCount * sym.elementSize
                    ) );
                } else {
                    OmfCli::WriteOut( std::format( ", Size={} byte(s)\n", sym.elementCount ) );
                }
            }
        } else if ( auto const* comdat { rec.As<Omf::OmfComdatRecord>( ) }; comdat ) {
            OmfCli::WriteOut( std::format(
                "    Symbol name : {}\n"
                "    Flags       : {} [Continuation={}, Iterated={}, Local={}, CodeSeg={}]\n"
                "    Selection   : {}\n"
                "    Allocation  : {}\n"
                "    Alignment   : {}\n"
                "    Data offset : {}\n"
                "    Type index  : #{}\n",
                ctx.FormatSymbolNameIndex( comdat->GetPublicNameIndex( ) ),
                Hex8( comdat->GetFlags( ) ),
                comdat->IsContinuation( )    ? "yes" : "no",
                comdat->IsIteratedData( )    ? "yes" : "no",
                comdat->IsLocalSymbol( )     ? "yes" : "no",
                comdat->IsCodeSegmentData( ) ? "yes" : "no",
                Hex8( static_cast<std::uint8_t>( comdat->GetSelectionCriteria( ) ) ),
                Hex8( static_cast<std::uint8_t>( comdat->GetAllocationType( ) ) ),
                GetAlignmentName( comdat->GetAlignment( ) ),
                HexOffset( comdat->GetDataOffset( ), is32 ),
                comdat->GetTypeIndex( ).value
            ) );

            if ( comdat->GetAllocationType( ) == Omf::OmfComdatRecord::AllocationType::Explicit ) {
                OmfCli::WriteOut( std::format(
                    "    Base group  : {}\n"
                    "    Base segment: {}\n",
                    ctx.FormatGroupIndex( comdat->GetPublicBaseGroup( ) ),
                    ctx.FormatSegmentIndex( comdat->GetPublicBaseSegment( ) )
                ) );
                if ( comdat->GetPublicBaseFrame( ).has_value( ) ) {
                    OmfCli::WriteOut( std::format( "    Base frame  : {}\n", Hex16( *comdat->GetPublicBaseFrame( ) ) ) );
                }
            }

            auto const& payload { comdat->GetDataPayload( ) };
            if ( std::holds_alternative<std::vector<std::byte>>( payload ) ) {
                auto const& bytes { std::get<std::vector<std::byte>>( payload ) };
                OmfCli::WriteOut( std::format( "    Data bytes  : {} byte(s)\n", bytes.size( ) ) );
                PrintHexDump( bytes, comdat->GetDataOffset( ), "      " );
            } else {
                auto const& blocks { std::get<std::vector<Omf::OmfLidataRecord::IteratedDataBlock>>( payload ) };
                OmfCli::WriteOut( std::format( "    Iterated blk: {}\n", blocks.size( ) ) );
                PrintIteratedDataBlocks( blocks, "      " );
            }
        } else if ( auto const* bakpat { rec.As<Omf::OmfBakpatRecord>( ) }; bakpat ) {
            auto const& entries { bakpat->GetEntries( ) };
            OmfCli::WriteOut( std::format(
                "    Segment     : {}\n"
                "    Location    : {}\n"
                "    Patch count : {}\n",
                ctx.FormatSegmentIndex( bakpat->GetSegmentIndex( ) ),
                GetFixupLocationName( bakpat->GetLocationType( ) ),
                entries.size( )
            ) );
            for ( std::size_t i { }, limit { entries.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Offset={} <- Value={}\n",
                    i,
                    HexOffset( entries[i].offset, is32 ),
                    HexOffset( entries[i].value, is32 )
                ) );
            }
        } else if ( auto const* nbkpat { rec.As<Omf::OmfNbkpatRecord>( ) }; nbkpat ) {
            auto const& entries { nbkpat->GetEntries( ) };
            OmfCli::WriteOut( std::format(
                "    COMDAT name : {}\n"
                "    Location    : {}\n"
                "    Patch count : {}\n",
                ctx.FormatSymbolNameIndex( nbkpat->GetPublicNameIndex( ) ),
                GetFixupLocationName( nbkpat->GetLocationType( ) ),
                entries.size( )
            ) );
            for ( std::size_t i { }, limit { entries.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Offset={} <- Value={}\n",
                    i,
                    HexOffset( entries[i].offset, is32 ),
                    HexOffset( entries[i].value, is32 )
                ) );
            }
        } else if ( auto const* alias { rec.As<Omf::OmfAliasRecord>( ) }; alias ) {
            auto const& aliases { alias->GetAliases( ) };
            OmfCli::WriteOut( std::format( "    Alias count : {}\n", aliases.size( ) ) );
            for ( std::size_t i { }, limit { aliases.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{}] \"{}\" -> \"{}\"\n",
                    i,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( aliases[i].aliasName, opts.demangleStyle ), opts.codePage ),
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( aliases[i].substituteName, opts.demangleStyle ), opts.codePage )
                ) );
            }
        } else if ( auto const* vernum { rec.As<Omf::OmfVernumRecord>( ) }; vernum ) {
            OmfCli::WriteOut( std::format( "    OMF version : \"{}\"\n", OmfCli::DecodeOmfString( vernum->GetVersion( ), opts.codePage ) ) );
        } else if ( auto const* vendext { rec.As<Omf::OmfVendextRecord>( ) }; vendext ) {
            OmfCli::WriteOut( std::format(
                "    Subtype     : {}\n"
                "    Ext data    : {} byte(s)\n",
                Hex16( vendext->GetSubtype( ) ),
                vendext->GetExtensionData( ).size( )
            ) );
            PrintHexDump( vendext->GetExtensionData( ), 0, "      " );
        } else if ( auto const* modend { rec.As<Omf::OmfModendRecord>( ) }; modend ) {
            OmfCli::WriteOut( std::format(
                "    Main module : {}\n"
                "    Has start   : {}\n",
                modend->IsMainModule( )     ? "true" : "false",
                modend->HasStartAddress( )  ? "true" : "false"
            ) );
            if ( modend->HasStartAddress( ) ) {
                auto const& start { modend->GetStartAddress( ) };
                if ( std::holds_alternative<Omf::FixupTargetSpec>( start ) ) {
                    OmfCli::WriteOut( "    Start kind  : Relocatable Entry Point\n" );
                    PrintFixupTargetSpec( std::get<Omf::FixupTargetSpec>( start ), is32, ctx, "      " );
                } else if ( std::holds_alternative<Omf::OmfModendRecord::AbsoluteStartAddress>( start ) ) {
                    auto const& absAddr { std::get<Omf::OmfModendRecord::AbsoluteStartAddress>( start ) };
                    OmfCli::WriteOut( std::format(
                        "    Start kind  : Physical / Absolute Entry Point\n"
                        "      Frame     : {}\n"
                        "      Offset    : {}\n",
                        Hex16( absAddr.frameNumber ),
                        HexOffset( absAddr.offset, is32 )
                    ) );
                }
            }
        } else if ( auto const* regint { rec.As<Omf::OmfRegintRecord>( ) }; regint ) {
            auto const& entries { regint->GetEntries( ) };
            OmfCli::WriteOut( std::format( "    Reg entries : {}\n", entries.size( ) ) );
            for ( std::size_t i { }, limit { entries.size( ) }; i < limit; ++i ) {
                char const* regName { "Unknown" };
                switch ( entries[i].registerId ) {
                    case Omf::OmfRegintRecord::RegisterId::CsAndIp: regName = "CS:IP"; break;
                    case Omf::OmfRegintRecord::RegisterId::SsAndSp: regName = "SS:SP"; break;
                    case Omf::OmfRegintRecord::RegisterId::Ds:      regName = "DS";    break;
                    case Omf::OmfRegintRecord::RegisterId::Es:      regName = "ES";    break;
                }
                OmfCli::WriteOut( std::format(
                    "      [{}] Register={}, Relocatable={}\n",
                    i,
                    regName,
                    entries[i].isRelocatable ? "true" : "false"
                ) );
                if ( entries[i].isRelocatable ) {
                    PrintFixupTargetSpec( entries[i].relocTarget, false, ctx, "            " );
                } else if ( entries[i].explicitOffset.has_value( ) ) {
                    OmfCli::WriteOut( std::format(
                        "            Frame={}, Offset={}\n",
                        Hex16( entries[i].explicitFrame ),
                        Hex16( *entries[i].explicitOffset )
                    ) );
                } else {
                    OmfCli::WriteOut( std::format( "            Frame={}\n", Hex16( entries[i].explicitFrame ) ) );
                }
            }
        } else if ( auto const* redata { rec.As<Omf::OmfRedataRecord>( ) }; redata ) {
            OmfCli::WriteOut( "    Base spec   :\n" );
            PrintFixupTargetSpec( redata->GetBaseSpec( ), false, ctx, "      " );
            OmfCli::WriteOut( std::format( "    Data bytes  : {} byte(s)\n", redata->GetData( ).size( ) ) );
            PrintHexDump( redata->GetData( ), 0, "      " );
        } else if ( auto const* ridata { rec.As<Omf::OmfRidataRecord>( ) }; ridata ) {
            OmfCli::WriteOut( "    Base spec   :\n" );
            PrintFixupTargetSpec( ridata->GetBaseSpec( ), false, ctx, "      " );
            PrintIteratedDataBlocks( ridata->GetBlocks( ), "      " );
        } else if ( auto const* ovldef { rec.As<Omf::OmfOvldefRecord>( ) }; ovldef ) {
            OmfCli::WriteOut( std::format(
                "    Overlay name: \"{}\"\n"
                "    Location    : Block={}, ByteOffset={}\n"
                "    Attributes  : {}, SharedIdx=#{}, AdjacentIdx=#{}\n",
                OmfCli::DecodeOmfString( ovldef->GetOverlayName( ), opts.codePage ),
                ovldef->GetLocationBlock( ),
                Hex16( ovldef->GetLocationByteOffset( ) ),
                Hex8( ovldef->GetOverlayAttributes( ) ),
                ovldef->GetSharedOverlayIndex( ).value,
                ovldef->GetAdjacentOverlayIndex( ).value
            ) );
        } else if ( auto const* endrec { rec.As<Omf::OmfEndrecRecord>( ) }; endrec ) {
            OmfCli::WriteOut( std::format(
                "    End type    : {}\n",
                endrec->GetEndType( ) == Omf::OmfEndrecRecord::EndType::Overlay ? "Overlay" : "Block"
            ) );
        } else if ( auto const* blkdef { rec.As<Omf::OmfBlkdefRecord>( ) }; blkdef ) {
            OmfCli::WriteOut( std::format(
                "    Block name  : \"{}\"\n"
                "    Base group  : {}\n"
                "    Base segment: {}\n"
                "    Block offset: {}\n"
                "    Block length: {}\n"
                "    Proc flags  : {}\n"
                "    Type index  : #{}\n",
                OmfCli::DecodeOmfString( Omf::DemangleSymbol( blkdef->GetBlockName( ), opts.demangleStyle ), opts.codePage ),
                ctx.FormatGroupIndex( blkdef->GetBaseGroup( ) ),
                ctx.FormatSegmentIndex( blkdef->GetBaseSegment( ) ),
                HexOffset( blkdef->GetBlockOffset( ), is32 ),
                HexOffset( blkdef->GetBlockLength( ), is32 ),
                Hex8( blkdef->GetProcedureFlags( ) ),
                blkdef->GetTypeIndex( ).value
            ) );
        } else if ( rec.As<Omf::OmfBlkendRecord>( ) ) {
            OmfCli::WriteOut( "    <Block End>\n" );
        } else if ( auto const* debsym { rec.As<Omf::OmfDebsymRecord>( ) }; debsym ) {
            auto const& syms { debsym->GetSymbols( ) };
            OmfCli::WriteOut( std::format( "    Frame method: {}\n", Hex8( debsym->GetFrameMethod( ) ) ) );
            PrintFixupTargetSpec( debsym->GetBaseSpec( ), false, ctx, "      " );
            OmfCli::WriteOut( std::format( "    Symbol count: {}\n", syms.size( ) ) );
            for ( std::size_t i { }, limit { syms.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Offset={}, Type=#{}, Name=\"{}\"\n",
                    i,
                    Hex16( static_cast<std::uint16_t>( syms[i].offset ) ),
                    syms[i].typeIndex.value,
                    OmfCli::DecodeOmfString( Omf::DemangleSymbol( syms[i].name, opts.demangleStyle ), opts.codePage )
                ) );
            }
        } else if ( auto const* pedata { rec.As<Omf::OmfPedataRecord>( ) }; pedata ) {
            OmfCli::WriteOut( std::format(
                "    Frame number: {}\n"
                "    Offset      : {}\n"
                "    Data bytes  : {} byte(s)\n",
                Hex16( pedata->GetFrameNumber( ) ),
                Hex8( pedata->GetOffset( ) ),
                pedata->GetData( ).size( )
            ) );
            PrintHexDump( pedata->GetData( ), pedata->GetOffset( ), "      " );
        } else if ( auto const* pidata { rec.As<Omf::OmfPidataRecord>( ) }; pidata ) {
            OmfCli::WriteOut( std::format(
                "    Frame number: {}\n"
                "    Offset      : {}\n",
                Hex16( pidata->GetFrameNumber( ) ),
                Hex8( pidata->GetOffset( ) )
            ) );
            PrintIteratedDataBlocks( pidata->GetBlocks( ), "      " );
        } else if ( auto const* libhed { rec.As<Omf::OmfLibhedRecord>( ) }; libhed ) {
            OmfCli::WriteOut( std::format(
                "    Module count: {}\n"
                "    Dictionary  : Block={}, ByteOffset={}\n"
                "    Flags       : {}\n",
                libhed->GetModuleCount( ),
                libhed->GetDictionaryBlockNumber( ),
                Hex16( libhed->GetDictionaryByteOffset( ) ),
                Hex8( libhed->GetFlags( ) )
            ) );
        } else if ( auto const* libnam { rec.As<Omf::OmfLibnamRecord>( ) }; libnam ) {
            auto const& names { libnam->GetModuleNames( ) };
            OmfCli::WriteOut( std::format( "    Module names: {}\n", names.size( ) ) );
            for ( std::size_t i { }, limit { names.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format( "      [{:3}] \"{}\"\n", i, OmfCli::DecodeOmfString( names[i], opts.codePage ) ) );
            }
        } else if ( auto const* libloc { rec.As<Omf::OmfLiblocRecord>( ) }; libloc ) {
            auto const& locs { libloc->GetLocations( ) };
            OmfCli::WriteOut( std::format( "    Locations   : {}\n", locs.size( ) ) );
            for ( std::size_t i { }, limit { locs.size( ) }; i < limit; ++i ) {
                OmfCli::WriteOut( std::format(
                    "      [{:3}] Block={}, ByteOffset={}\n",
                    i,
                    locs[i].blockNumber,
                    Hex16( locs[i].byteOffset )
                ) );
            }
        } else if ( auto const* libdic { rec.As<Omf::OmfLibdicRecord>( ) }; libdic ) {
            auto const& groups { libdic->GetModulePublicGroups( ) };
            OmfCli::WriteOut( std::format( "    Module groups : {}\n", groups.size( ) ) );
            for ( std::size_t g { }, limit { groups.size( ) }; g < limit; ++g ) {
                OmfCli::WriteOut( std::format( "      Module [{}] ({} symbol(s)):\n", g, groups[g].size( ) ) );
                for ( auto const& sym : groups[g] ) {
                    OmfCli::WriteOut( std::format(
                        "        - \"{}\"\n",
                        OmfCli::DecodeOmfString( Omf::DemangleSymbol( sym, opts.demangleStyle ), opts.codePage )
                    ) );
                }
            }
        } else if ( auto const* mshdr { rec.As<Omf::OmfMsLibHeaderRecord>( ) }; mshdr ) {
            OmfCli::WriteOut( std::format(
                "    Page size   : {} bytes\n"
                "    Dict offset : {} ({})\n"
                "    Dict blocks : {} (512-byte blocks)\n"
                "    Flags       : {} ({})\n",
                mshdr->GetPageSize( ),
                Hex32( mshdr->GetDictionaryFileOffset( ) ),
                mshdr->GetDictionaryFileOffset( ),
                mshdr->GetDictionaryBlockCount( ),
                Hex8( mshdr->GetFlags( ) ),
                mshdr->IsCaseSensitive( ) ? "case-sensitive" : "case-insensitive"
            ) );
        } else if ( auto const* msend { rec.As<Omf::OmfMsLibEndRecord>( ) }; msend ) {
            OmfCli::WriteOut( std::format( "    Padding     : {} byte(s)\n", msend->GetPaddingBytes( ).size( ) ) );
        } else if ( auto const* unk { rec.As<Omf::OmfUnknownRecord>( ) }; unk ) {
            OmfCli::WriteOut( std::format( "    Unknown rec : {} payload byte(s)\n", unk->GetRawPayload( ).size( ) ) );
            PrintHexDump( unk->GetRawPayload( ), 0, "      " );
        }

        if ( opts.showRawPayload && !rec.As<Omf::OmfUnknownRecord>( ) ) {
            OmfCli::WriteOut( std::format( "    Raw payload ({} bytes):\n", rec.GetRawPayload( ).size( ) ) );
            PrintHexDump( rec.GetRawPayload( ), 0, "      " );
        }
    }

    void PrintUsage( std::string_view const progName ) {
        OmfCli::WriteErr( std::format(
            "Usage:\n"
            "  {} <input.obj|input.lib>... [options]\n\n"
            "Options:\n"
            "  --demangle[=msc|bc|ow]  Demangle C++ symbol names (default: auto-detect when flag is given)\n"
            "  --codepage=<cp>         OMF text code page for display (default: 437; e.g. 437, 850, 852, 858, 866, 1252, utf8)\n"
            "  --raw                   Hex-dump the raw interior payload bytes of every record\n"
            "  --expand-lidata         Expand repeating LIDATA blocks and hex-dump the expanded bytes\n"
            "  --summary               Print only the 1-line header summary for each record\n",
            progName
        ) );
    }

    int RunMain( std::span<OmfCli::ArgChar const* const> const args ) {
        std::string const progName { args.empty( ) ? std::string { "omfdump" } : OmfCli::ArgToUtf8( args[0] ) };
        if ( args.size( ) < 2u ) {
            PrintUsage( progName );
            return 1;
        }

        std::vector<std::filesystem::path> inputPaths;
        DumpOptions                        opts { };

        for ( std::size_t i { 1u }, argLimit { args.size( ) }; i < argLimit; ++i ) {
            OmfCli::ArgView const rawArg { args[i] };
            auto const            ascii  { OmfCli::TryToAscii( rawArg ) };
            if ( !ascii.has_value( ) ) {
                OmfCli::AppendExpandedPath( rawArg, inputPaths );
                continue;
            }

            std::string_view const arg { *ascii };
            if ( arg == "--" ) {
                for ( std::size_t j { i + 1u }; j < argLimit; ++j ) {
                    OmfCli::AppendExpandedPath( args[j], inputPaths );
                }
                break;
            } else if ( auto const res { Omf::ParseDemangleOption( arg, opts.demangleStyle ) }; res == Omf::DemangleArgResult::Parsed ) {
                continue;
            } else if ( res == Omf::DemangleArgResult::InvalidValue ) {
                OmfCli::WriteErr( std::format( "Error: Invalid demangle style in '{}' (expected msc, bc, or ow)\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else if ( auto const cpRes { OmfCli::ParseCodePageOption( arg, opts.codePage ) }; cpRes == OmfCli::CodePageArgResult::Parsed ) {
                continue;
            } else if ( cpRes == OmfCli::CodePageArgResult::InvalidValue ) {
                OmfCli::WriteErr( std::format( "Error: Invalid or unsupported code page in '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else if ( arg == "--raw" ) {
                opts.showRawPayload = true;
            } else if ( arg == "--expand-lidata" ) {
                opts.expandLidata = true;
            } else if ( arg == "--summary" ) {
                opts.summaryOnly = true;
            } else if ( OmfCli::IsHelpFlag( arg ) ) {
                PrintUsage( progName );
                return 0;
            } else if ( arg.starts_with( '-' ) ) {
                OmfCli::WriteErr( std::format( "Error: Unknown option '{}'\n\n", arg ) );
                PrintUsage( progName );
                return 1;
            } else {
                OmfCli::AppendExpandedPath( rawArg, inputPaths );
            }
        }

        if ( inputPaths.empty( ) ) {
            PrintUsage( progName );
            return 1;
        }

        int  exitCode    { };
        bool skipNewLine { };

        for ( std::size_t fileIdx { }, fileLimit { inputPaths.size( ) }; fileIdx < fileLimit; ++fileIdx ) {
            std::filesystem::path const& inputPath        { inputPaths[fileIdx]              };
            std::string const            inputPathDisplay { OmfCli::PathToUtf8( inputPath )  };

            if ( ( fileIdx > 0 ) && !skipNewLine ) {
                OmfCli::WriteOut( "\n" );
            }
            skipNewLine = false;

            try {
                Omf::OmfFile const  omfFile { Omf::OmfFile::LoadFromFile( inputPath ) };
                auto         const  records { omfFile.GetRecords( ) };
                auto         const& modules { omfFile.GetModules( ) };

                OmfCli::WriteOut( std::format(
                    "=============================================================================\n"
                    "File:        {}\n"
                    "Records:     {}\n"
                    "Modules:     {}\n"
                    "=============================================================================\n\n",
                    inputPathDisplay,
                    records.size( ),
                    modules.size( )
                ) );

                ModuleContext ctx         { opts.demangleStyle, opts.codePage };
                std::size_t   fileOffset  { };
                std::size_t   moduleIndex { };

                for ( std::size_t i { }, recLimit { records.size( ) }; i < recLimit; ++i ) {
                    Omf::OmfRecord  const& rec          { *records[i]                  };
                    Omf::RecordType const  type         { rec.GetRecordType( )         };
                    std::size_t     const  payloadLen   { rec.GetRawPayload( ).size( ) };
                    std::size_t     const  recordLen    { payloadLen + 1u              };
                    std::size_t     const  totalBytes   {  recordLen + 3u              };
                    std::uint8_t    const  origChecksum { rec.GetOriginalChecksum( )   };
                    std::uint8_t    const  calcChecksum { rec.ComputeChecksum( )       };
                    bool            const  isMsLib      { ( type == Omf::RecordType::MsLibHeader ) || ( type == Omf::RecordType::MsLibEnd ) };

                    OmfCli::WriteOut( std::format(
                        "[{:4}] {}  {:<10} ({})  Len={:5} (Payload={:5})  ",
                        i,
                        Hex32( static_cast<std::uint32_t>( fileOffset ) ),
                        GetRecordTypeName( type ),
                        Hex8( static_cast<std::uint8_t>( type ) ),
                        recordLen,
                        payloadLen
                    ) );

                    if ( isMsLib ) {
                        OmfCli::WriteOut( std::format( "PadByte={}\n", Hex8( origChecksum ) ) );
                    } else if ( origChecksum == 0u ) {
                        OmfCli::WriteOut( "Chksum=0x00 (unchecked)\n" );
                    } else if ( rec.HasValidChecksum( ) ) {
                        OmfCli::WriteOut( std::format( "Chksum={} (OK)\n", Hex8( origChecksum ) ) );
                    } else {
                        OmfCli::WriteOut( std::format( "Chksum={} (BAD: expected {})\n", Hex8( origChecksum ), Hex8( calcChecksum ) ) );
                    }

                    if ( !opts.summaryOnly ) {
                        DumpRecordDetails( rec, ctx, opts );
                        OmfCli::WriteOut( "\n" );
                    }

                    fileOffset += totalBytes;

                    // Advance fileOffset past any .LIB inter-module page alignment padding
                    if ( ( ( type == Omf::RecordType::Modend ) || ( type == Omf::RecordType::Modend32 ) ) &&
                        ( moduleIndex < modules.size( ) ) ) {
                        auto const padding { modules[moduleIndex].GetTrailingLibraryPadding( ) };
                        if ( !padding.empty( ) ) {
                            if ( !opts.summaryOnly ) {
                                OmfCli::WriteOut( std::format(
                                    "[{}] {}  <.LIB page alignment padding: {} byte(s)>\n\n",
                                    ( i < 10000 ) ? "----" : "-----",
                                    Hex32( static_cast<std::uint32_t>( fileOffset ) ),
                                    padding.size( )
                                ) );
                            }
                            fileOffset += padding.size( );
                        }
                        ++moduleIndex;
                    }
                }

                auto const trailingDict { omfFile.GetTrailingLibraryDictionary( ) };
                if ( !trailingDict.empty( ) ) {
                    OmfCli::WriteOut( std::format(
                        "Trailing MS-DOS .LIB hashed dictionary at {} ({} bytes, {} block(s))\n",
                        Hex32( static_cast<std::uint32_t>( fileOffset ) ),
                        trailingDict.size( ),
                        trailingDict.size( ) / 512u
                    ) );
                    if ( opts.showRawPayload && !opts.summaryOnly ) {
                        PrintHexDump( trailingDict, static_cast<std::uint32_t>( fileOffset ), "  " );
                    }
                }
            } catch ( Omf::OmfParseException const& ex ) {
                OmfCli::WriteErr( std::format(
                    "OMF parse error in '{}' at offset 0x{:X} (record type 0x{:02X}): {}\n",
                    inputPathDisplay,
                    ex.GetFileOffset( ),
                    static_cast<unsigned>( ex.GetRecordType( ) ),
                    ex.what( )
                ) );
                if ( exitCode == 0 ) {
                    exitCode = 2;
                }
                skipNewLine = true;
            } catch ( std::exception const& ex ) {
                OmfCli::WriteErr( std::format( "Error in '{}': {}\n", inputPathDisplay, ex.what( ) ) );
                if ( exitCode == 0 ) {
                    exitCode = 3;
                }
                skipNewLine = true;
            }
        }

        return exitCode;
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
