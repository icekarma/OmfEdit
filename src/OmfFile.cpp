#include <omf/Omf.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <algorithm>
#include <array>
#include <bit>
#include <exception>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

#if defined _WIN32
    #if !defined WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #if !defined NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

namespace Omf {

    namespace {

        //=====================================================================
        // Internal binary reader for OMF-86 primitives
        //=====================================================================

        class OmfBinaryReader {

        public:

            OmfBinaryReader( std::span<std::byte const> const buffer, RecordType const recordType, std::size_t const baseFileOffset = 0 ) noexcept:
                _buffer         { buffer         },
                _position       { 0              },
                _recordType     { recordType     },
                _baseFileOffset { baseFileOffset }
            {
                /*empty*/
            }

            bool        IsAtEnd( )           const noexcept { return _position >= _buffer.size( ); }
            std::size_t GetRemainingCount( ) const noexcept { return _buffer.size( ) - _position;  }
            std::size_t GetPosition( )       const noexcept { return _position;                    }

            std::uint8_t PeekUInt8( ) const {
                _EnsureAvailable( 1 );
                return static_cast<std::uint8_t>( _buffer[_position] );
            }

            std::uint8_t ReadUInt8( ) {
                _EnsureAvailable( 1 );
                return static_cast<std::uint8_t>( _buffer[_position++] );
            }

            std::uint16_t ReadUInt16( ) {
                _EnsureAvailable( 2 );
                std::uint16_t const lo { static_cast<std::uint8_t>( _buffer[_position]     ) };
                std::uint16_t const hi { static_cast<std::uint8_t>( _buffer[_position + 1] ) };
                _position += 2;
                return static_cast<std::uint16_t>( lo | ( hi << 8 ) );
            }

            std::uint32_t ReadUInt24( ) {
                _EnsureAvailable( 3 );
                std::uint32_t const b0 { static_cast<std::uint8_t>( _buffer[_position]     ) };
                std::uint32_t const b1 { static_cast<std::uint8_t>( _buffer[_position + 1] ) };
                std::uint32_t const b2 { static_cast<std::uint8_t>( _buffer[_position + 2] ) };
                _position += 3;
                return b0 | ( b1 << 8 ) | ( b2 << 16 );
            }

            std::uint32_t ReadUInt32( ) {
                _EnsureAvailable( 4 );
                std::uint32_t const b0 { static_cast<std::uint8_t>( _buffer[_position]     ) };
                std::uint32_t const b1 { static_cast<std::uint8_t>( _buffer[_position + 1] ) };
                std::uint32_t const b2 { static_cast<std::uint8_t>( _buffer[_position + 2] ) };
                std::uint32_t const b3 { static_cast<std::uint8_t>( _buffer[_position + 3] ) };
                _position += 4;
                return b0 | ( b1 << 8 ) | ( b2 << 16 ) | ( b3 << 24 );
            }

            std::uint32_t ReadOffset( bool const is32Bit ) {
                return is32Bit ? ReadUInt32( ) : static_cast<std::uint32_t>( ReadUInt16( ) );
            }

            // OMF variable-length index: 1 byte if 0..0x7F, 2 bytes (big-endian with 0x80 flag) if >= 0x80
            std::uint16_t ReadRawIndex( ) {
                std::uint8_t const first { ReadUInt8( ) };
                if ( ( first & 0x80u ) == 0 ) {
                    return first;
                }
                std::uint8_t const second { ReadUInt8( ) };
                return static_cast<std::uint16_t>( ( ( first & 0x7Fu ) << 8 ) | second );
            }

            template <typename Tag>
            OmfIndex<Tag> ReadIndex( ) {
                return OmfIndex<Tag> { ReadRawIndex( ) };
            }

            // OMF 1-byte length-prefixed string
            std::string ReadString( ) {
                std::uint8_t const length { ReadUInt8( ) };
                _EnsureAvailable( length );
                std::string result( reinterpret_cast<char const*>( _buffer.data( ) + _position ), length );
                _position += length;
                return result;
            }

            // OMF COMDEF communal variable length encoding
            std::uint32_t ReadCommunalNumber( ) {
                std::uint8_t const indicator { ReadUInt8( ) };
                if ( indicator <= 0x80u ) {
                    return indicator;
                }
                switch ( indicator ) {
                    case 0x81u: return ReadUInt16( );
                    case 0x84u: return ReadUInt24( );
                    case 0x88u: return ReadUInt32( );
                    default:
                        throw OmfParseException( "Invalid COMDEF communal number indicator byte", _baseFileOffset + _position - 1, _recordType );
                }
            }

            std::vector<std::byte> ReadBytes( std::size_t const count ) {
                _EnsureAvailable( count );
                std::vector<std::byte> result(
                    _buffer.begin( ) + static_cast<std::ptrdiff_t>( _position ),
                    _buffer.begin( ) + static_cast<std::ptrdiff_t>( _position + count )
                );
                _position += count;
                return result;
            }

            std::vector<std::byte> ReadRemainingBytes( ) {
                return ReadBytes( GetRemainingCount( ) );
            }

            FixupTargetSpec ReadFixupTargetSpec( bool const is32Bit ) {
                FixupTargetSpec    spec   { };
                std::uint8_t const fixdat { ReadUInt8( ) };

                spec.frameUsesThread      = ( fixdat & 0x80u ) != 0;
                spec.frameMethodOrThread  = static_cast<std::uint8_t>( ( fixdat >> 4 ) & 0x07u );
                spec.targetUsesThread     = ( fixdat & 0x08u ) != 0;
                spec.targetMethodOrThread = static_cast<std::uint8_t>( fixdat & 0x07u );

                // Frame Datum is present if Frame does not use a thread and method is F0..F3
                if ( !spec.frameUsesThread ) {
                    if ( spec.frameMethodOrThread <= 2u ) {
                        spec.frameDatum = ReadRawIndex( );
                    } else if ( spec.frameMethodOrThread == 3u ) {
                        spec.frameDatum = ReadUInt16( );
                    }
                }

                // Target Datum is present if Target does not use a thread
                if ( !spec.targetUsesThread ) {
                    std::uint8_t const baseTargetMethod { static_cast<std::uint8_t>( spec.targetMethodOrThread & 0x03u ) };
                    if ( baseTargetMethod <= 2u ) {
                        spec.targetDatum = ReadRawIndex( );
                    } else {
                        spec.targetDatum = ReadUInt16( );
                    }
                }

                // Target Displacement is present if the P bit (bit 2 of fixdat) is 0
                bool const hasDisplacement { ( fixdat & 0x04u ) == 0 };
                if ( hasDisplacement ) {
                    spec.targetDisplacement = ReadOffset( is32Bit );
                }

                return spec;
            }

            OmfLidataRecord::IteratedDataBlock ReadIteratedDataBlock( bool const is32Bit ) {
                OmfLidataRecord::IteratedDataBlock block { };
                block.repeatCount = is32Bit ? ReadUInt32( ) : static_cast<std::uint32_t>( ReadUInt16( ) );
                std::uint16_t const blockCount { ReadUInt16( ) };

                if ( blockCount == 0 ) {
                    std::uint8_t const byteCount { ReadUInt8( ) };
                    block.content = ReadBytes( byteCount );
                } else {
                    std::vector<OmfLidataRecord::IteratedDataBlock> nestedBlocks;
                    nestedBlocks.reserve( blockCount );
                    for ( std::uint16_t i { }; i < blockCount; ++i ) {
                        nestedBlocks.push_back( ReadIteratedDataBlock( is32Bit ) );
                    }
                    block.content = std::move( nestedBlocks );
                }
                return block;
            }

        private:

            void _EnsureAvailable( std::size_t const byteCount ) const {
                if ( ( _position + byteCount ) > _buffer.size( ) ) {
                    throw OmfParseException( "Unexpected end of OMF record payload", _baseFileOffset + _position, _recordType );
                }
            }

            std::span<std::byte const> _buffer;
            std::size_t                _position;
            RecordType                 _recordType;
            std::size_t                _baseFileOffset;

        };

        //=====================================================================
        // Internal binary writer for OMF-86 primitives
        //=====================================================================

        class OmfBinaryWriter {

        public:

            OmfBinaryWriter( ) = default;

            void WriteUInt8( std::uint8_t const value ) {
                _buffer.push_back( static_cast<std::byte>( value ) );
            }

            void WriteUInt16( std::uint16_t const value ) {
                _buffer.push_back( static_cast<std::byte>(   value        & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >> 8 ) & 0xFFu ) );
            }

            void WriteUInt24( std::uint32_t const value ) {
                _buffer.push_back( static_cast<std::byte>(   value         & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >>  8 ) & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >> 16 ) & 0xFFu ) );
            }

            void WriteUInt32( std::uint32_t const value ) {
                _buffer.push_back( static_cast<std::byte>(   value         & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >>  8 ) & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >> 16 ) & 0xFFu ) );
                _buffer.push_back( static_cast<std::byte>( ( value >> 24 ) & 0xFFu ) );
            }

            void WriteOffset( std::uint32_t const value, bool const is32Bit ) {
                if ( is32Bit ) {
                    WriteUInt32( value );
                } else {
                    WriteUInt16( static_cast<std::uint16_t>( value ) );
                }
            }

            void WriteRawIndex( std::uint16_t const index ) {
                if ( index > 0x7FFFu ) {
                    throw OmfException( "OMF index exceeds maximum 15-bit value (32767)" );
                }
                if ( index <= 0x7Fu ) {
                    WriteUInt8( static_cast<std::uint8_t>( index ) );
                } else {
                    WriteUInt8( static_cast<std::uint8_t>( 0x80u | ( ( index >> 8 ) & 0x7Fu ) ) );
                    WriteUInt8( static_cast<std::uint8_t>( index & 0xFFu ) );
                }
            }

            template <typename Tag>
            void WriteIndex( OmfIndex<Tag> const index ) {
                WriteRawIndex( index.value );
            }

            void WriteString( std::string_view const str ) {
                if ( str.size( ) > 255u ) {
                    throw OmfException( "OMF string length exceeds 255 bytes" );
                }
                WriteUInt8( static_cast<std::uint8_t>( str.size( ) ) );
                auto const* ptr { reinterpret_cast<std::byte const*>( str.data( ) ) };
                _buffer.insert( _buffer.end( ), ptr, ptr + str.size( ) );
            }

            void WriteCommunalNumber( std::uint32_t const value ) {
                if ( value <= 0x80u ) {
                    WriteUInt8( static_cast<std::uint8_t>( value ) );
                } else if ( value <= 0xFFFFu ) {
                    WriteUInt8( 0x81u );
                    WriteUInt16( static_cast<std::uint16_t>( value ) );
                } else if ( value <= 0xFFFFFFu ) {
                    WriteUInt8( 0x84u );
                    WriteUInt24( value );
                } else {
                    WriteUInt8( 0x88u );
                    WriteUInt32( value );
                }
            }

            void WriteBytes( std::span<std::byte const> const bytes ) {
                _buffer.insert( _buffer.end( ), bytes.begin( ), bytes.end( ) );
            }

            void WriteFixupTargetSpec( FixupTargetSpec const& spec, bool const is32Bit ) {
                std::uint8_t targetField { static_cast<std::uint8_t>( spec.targetMethodOrThread & 0x07u ) };
                if ( spec.targetDisplacement.has_value( ) ) {
                    targetField &= ~0x04u; // Clear P bit: displacement present
                } else {
                    targetField |= 0x04u;  // Set P bit: no displacement
                }

                std::uint8_t const fixdat {
                    static_cast<std::uint8_t>(
                        ( spec.frameUsesThread ? 0x80u : 0x00u ) |
                        ( ( spec.frameMethodOrThread & 0x07u ) << 4 ) |
                        ( spec.targetUsesThread ? 0x08u : 0x00u ) |
                        targetField
                    )
                };

                WriteUInt8( fixdat );

                if ( !spec.frameUsesThread ) {
                    if ( spec.frameMethodOrThread <= 2u ) {
                        WriteRawIndex( spec.frameDatum.value_or( 0 ) );
                    } else if ( spec.frameMethodOrThread == 3u ) {
                        WriteUInt16( spec.frameDatum.value_or( 0 ) );
                    }
                }

                if ( !spec.targetUsesThread ) {
                    std::uint8_t const baseTargetMethod { static_cast<std::uint8_t>( targetField & 0x03u ) };
                    if ( baseTargetMethod <= 2u ) {
                        WriteRawIndex( spec.targetDatum.value_or( 0 ) );
                    } else {
                        WriteUInt16( spec.targetDatum.value_or( 0 ) );
                    }
                }

                if ( spec.targetDisplacement.has_value( ) ) {
                    WriteOffset( *spec.targetDisplacement, is32Bit );
                }
            }

            void WriteIteratedDataBlock( OmfLidataRecord::IteratedDataBlock const& block, bool const is32Bit ) {
                WriteOffset( block.repeatCount, is32Bit );
                if ( std::holds_alternative<std::vector<std::byte>>( block.content ) ) {
                    auto const& rawBytes { std::get<std::vector<std::byte>>( block.content ) };
                    if ( rawBytes.size( ) > 255u ) {
                        throw OmfException( "LIDATA leaf block exceeds maximum 255 bytes" );
                    }
                    WriteUInt16( 0 );
                    WriteUInt8( static_cast<std::uint8_t>( rawBytes.size( ) ) );
                    WriteBytes( rawBytes );
                } else {
                    auto const& nested { std::get<std::vector<OmfLidataRecord::IteratedDataBlock>>( block.content ) };
                    WriteUInt16( static_cast<std::uint16_t>( nested.size( ) ) );
                    for ( auto const& child : nested ) {
                        WriteIteratedDataBlock( child, is32Bit );
                    }
                }
            }

            std::vector<std::byte> TakeBuffer( ) noexcept {
                return std::move( _buffer );
            }

        private:

            std::vector<std::byte> _buffer;

        };

        void ExpandIteratedBlockRecursive( OmfLidataRecord::IteratedDataBlock const& block, std::vector<std::byte>& output ) {
            for ( std::uint32_t r { }; r < block.repeatCount; ++r ) {
                if ( std::holds_alternative<std::vector<std::byte>>( block.content ) ) {
                    auto const& bytes { std::get<std::vector<std::byte>>( block.content ) };
                    output.insert( output.end( ), bytes.begin( ), bytes.end( ) );
                } else {
                    auto const& nested { std::get<std::vector<OmfLidataRecord::IteratedDataBlock>>( block.content ) };
                    for ( auto const& child : nested ) {
                        ExpandIteratedBlockRecursive( child, output );
                    }
                }
            }
        }

        // Non-throwing UTF-8 path formatter safe for exception messages on Win32
        // (avoids MSVC std::filesystem::path::string() throwing std::system_error on non-ACP paths).
        std::string PathToDisplayString( std::filesystem::path const& filePath ) {
#if defined _WIN32
            std::wstring const& wide { filePath.native( ) };
            if ( wide.empty( ) ) {
                return { };
            }
            if ( wide.size( ) > static_cast<std::size_t>( std::numeric_limits<int>::max( ) ) ) {
                return "<path too long>";
            }
            int const wideLen { static_cast<int>( wide.size( ) ) };
            int const utf8Len { WideCharToMultiByte( CP_UTF8, 0, wide.data( ), wideLen, nullptr, 0, nullptr, nullptr ) };
            if ( utf8Len <= 0 ) {
                return "<unrepresentable path>";
            }
            std::string utf8( static_cast<std::size_t>( utf8Len ), '\0' );
            if ( WideCharToMultiByte( CP_UTF8, 0, wide.data( ), wideLen, utf8.data( ), utf8Len, nullptr, nullptr ) <= 0 ) {
                return "<unrepresentable path>";
            }
            return utf8;
#else
            return filePath.string( );
#endif
        }

    } // anonymous namespace

    //=========================================================================
    // OmfChecksumException
    //=========================================================================

    OmfChecksumException::OmfChecksumException( std::size_t const fileOffset, RecordType const recordType, std::uint8_t const expectedChecksum, std::uint8_t const actualChecksum ):
        OmfParseException { std::format( "OMF record checksum mismatch at offset {}", fileOffset ), fileOffset, recordType },
        _expectedChecksum { expectedChecksum                                                                               },
        _actualChecksum   { actualChecksum                                                                                 }
    {
        /*empty*/
    }

    //=========================================================================
    // OmfRecord (base class)
    //=========================================================================

    OmfRecord::OmfRecord( RecordType const type ) noexcept:
        _recordType       { type  },
        _isDirty          { true  },
        _originalChecksum { 0     },
        _hadValidChecksum { true  }
    {
        /*empty*/
    }

    OmfRecord::OmfRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        _recordType       { type                                   },
        _isDirty          { false                                  },
        _originalChecksum { originalChecksum                       },
        _hadValidChecksum { hadValidChecksum                       },
        _rawPayloadCache  { rawPayload.begin( ), rawPayload.end( ) }
    {
        /*empty*/
    }

    void OmfRecord::SetRecordTypeProtected( RecordType const newType ) noexcept {
        if ( _recordType != newType ) {
            _recordType = newType;
            MarkDirty( );
        }
    }

    std::span<std::byte const> OmfRecord::GetRawPayload( ) const {
        _RebuildPayloadCacheIfNeeded( );
        return _rawPayloadCache;
    }

    void OmfRecord::_RebuildPayloadCacheIfNeeded( ) const {
        if ( _isDirty ) {
            _rawPayloadCache = SerializePayload( );
        }
    }

    std::uint8_t OmfRecord::_ComputeChecksumForPayload( std::span<std::byte const> const payload ) const noexcept {
        std::size_t const recordLength { payload.size( ) + 1u                     };
        std::uint8_t      sum          { static_cast<std::uint8_t>( _recordType ) };
        sum = static_cast<std::uint8_t>( sum + ( recordLength & 0xFFu )          );
        sum = static_cast<std::uint8_t>( sum + ( ( recordLength >> 8 ) & 0xFFu ) );
        for ( std::byte const b : payload ) {
            sum = static_cast<std::uint8_t>( sum + static_cast<std::uint8_t>( b ) );
        }
        return static_cast<std::uint8_t>( ( ~sum ) + 1u );
    }

    std::uint8_t OmfRecord::ComputeChecksum( ) const {
        return _ComputeChecksumForPayload( GetRawPayload( ) );
    }

    bool OmfRecord::HasValidChecksum( ) const noexcept {
        if ( _isDirty ) {
            return true;
        }
        return _hadValidChecksum;
    }

    std::vector<std::byte> OmfRecord::SerializeRecord( ChecksumPolicy const policy ) const {
        std::span<std::byte const> const payload      { GetRawPayload( )     };
        std::size_t const                recordLength { payload.size( ) + 1u };
        if ( recordLength > 0xFFFFu ) {
            throw OmfException( "OMF record length exceeds 65535 bytes" );
        }

        std::vector<std::byte> framed;
        framed.reserve( 3u + recordLength );
        framed.push_back( static_cast<std::byte>(   _recordType                 ) );
        framed.push_back( static_cast<std::byte>(   recordLength        & 0xFFu ) );
        framed.push_back( static_cast<std::byte>( ( recordLength >> 8 ) & 0xFFu ) );
        framed.insert( framed.end( ), payload.begin( ), payload.end( ) );

        std::uint8_t checksumByte { };
        if ( ( _recordType == RecordType::MsLibHeader ) || ( _recordType == RecordType::MsLibEnd ) ) {
            // MS .LIB 0xF0 / 0xF1 records use the final byte as zero padding rather than a checksum
            checksumByte = _isDirty ? 0u : _originalChecksum;
        } else {
            switch ( policy ) {
                case ChecksumPolicy::PreserveOriginal:
                    if ( !_isDirty ) {
                        checksumByte = _originalChecksum;
                    } else if ( _originalChecksum == 0u ) {
                        checksumByte = 0u;
                    } else {
                        checksumByte = _ComputeChecksumForPayload( payload );
                    }
                    break;
                case ChecksumPolicy::AlwaysCompute:
                    checksumByte = _isDirty ? _ComputeChecksumForPayload( payload ) : _originalChecksum;
                    break;
                case ChecksumPolicy::RepairAll:
                    checksumByte = _ComputeChecksumForPayload( payload );
                    break;
                case ChecksumPolicy::AlwaysZero:
                    checksumByte = _isDirty ? 0u : _originalChecksum;
                    break;
            }
        }

        framed.push_back( static_cast<std::byte>( checksumByte ) );
        return framed;
    }

    //=========================================================================
    // 1. OmfUnknownRecord
    //=========================================================================

    OmfUnknownRecord::OmfUnknownRecord( RecordType const type, std::vector<std::byte> const payload ):
        OmfRecord { type                 },
        _payload  { std::move( payload ) }
    {
        /*empty*/
    }

    OmfUnknownRecord::OmfUnknownRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum },
        _payload  { rawPayload.begin( ), rawPayload.end( )               }
    {
        /*empty*/
    }

    void OmfUnknownRecord::SetRecordType( RecordType const newType ) noexcept {
        SetRecordTypeProtected( newType );
    }

    void OmfUnknownRecord::SetRawPayload( std::vector<std::byte> const newPayload ) {
        _payload = std::move( newPayload );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfUnknownRecord::Clone( ) const {
        return std::make_unique<OmfUnknownRecord>( *this );
    }

    std::vector<std::byte> OmfUnknownRecord::SerializePayload( ) const {
        return _payload;
    }

    //=========================================================================
    // 2. OmfHeaderRecord (THEADR 0x80 / LHEADR 0x82)
    //=========================================================================

    OmfHeaderRecord::OmfHeaderRecord( std::string const moduleName, bool const isLibraryHeader ):
        OmfRecord   { isLibraryHeader ? RecordType::Lheadr : RecordType::Theadr },
        _moduleName { std::move( moduleName )                                   }
    {
        /*empty*/
    }

    OmfHeaderRecord::OmfHeaderRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _moduleName = reader.ReadString( );
    }

    void OmfHeaderRecord::SetIsLibraryHeader( bool const isLibraryHeader ) noexcept {
        SetRecordTypeProtected( isLibraryHeader ? RecordType::Lheadr : RecordType::Theadr );
    }

    void OmfHeaderRecord::SetModuleName( std::string const newName ) {
        if ( _moduleName != newName ) {
            _moduleName = std::move( newName );
            MarkDirty( );
        }
    }

    std::unique_ptr<OmfRecord> OmfHeaderRecord::Clone( ) const {
        return std::make_unique<OmfHeaderRecord>( *this );
    }

    std::vector<std::byte> OmfHeaderRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteString( _moduleName );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 3. OmfComentRecord (COMENT 0x88)
    //=========================================================================

    OmfComentRecord::OmfComentRecord( bool const noPurge, bool const noList, std::uint8_t const commentClass, std::vector<std::byte> const commentData ):
        OmfRecord     { RecordType::Coment       },
        _noPurge      { noPurge                  },
        _noList       { noList                   },
        _commentClass { commentClass             },
        _commentData  { std::move( commentData ) }
    {
        /*empty*/
    }

    OmfComentRecord::OmfComentRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Coment, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader    reader( rawPayload, RecordType::Coment );
        std::uint8_t const typeByte { reader.ReadUInt8( ) };
        _noPurge      = ( typeByte & 0x80u ) != 0;
        _noList       = ( typeByte & 0x40u ) != 0;
        _commentClass = reader.ReadUInt8( );
        _commentData  = reader.ReadRemainingBytes( );
    }

    void OmfComentRecord::SetNoPurge( bool const value ) noexcept {
        if ( _noPurge != value ) {
            _noPurge = value;
            MarkDirty( );
        }
    }

    void OmfComentRecord::SetNoList( bool const value ) noexcept {
        if ( _noList != value ) {
            _noList = value;
            MarkDirty( );
        }
    }

    void OmfComentRecord::SetCommentClass( std::uint8_t const newClass ) noexcept {
        if ( _commentClass != newClass ) {
            _commentClass = newClass;
            MarkDirty( );
        }
    }

    void OmfComentRecord::SetCommentData( std::vector<std::byte> const newData ) {
        _commentData = std::move( newData );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfComentRecord::Clone( ) const {
        return std::make_unique<OmfComentRecord>( *this );
    }

    std::vector<std::byte> OmfComentRecord::SerializePayload( ) const {
        OmfBinaryWriter    writer;
        std::uint8_t const typeByte {
            static_cast<std::uint8_t>(
                ( _noPurge ? 0x80u : 0x00u ) |
                ( _noList  ? 0x40u : 0x00u )
            )
        };
        writer.WriteUInt8( typeByte );
        writer.WriteUInt8( _commentClass );
        writer.WriteBytes( _commentData );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 4. OmfModendRecord (MODEND 0x8A / MODEND32 0x8B)
    //=========================================================================

    OmfModendRecord::OmfModendRecord( bool const isMainModule, bool const is32Bit ):
        OmfRecord     { is32Bit ? RecordType::Modend32 : RecordType::Modend },
        _isMainModule { isMainModule                                        },
        _startAddress { std::monostate { }                                  }
    {
        /*empty*/
    }

    OmfModendRecord::OmfModendRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader    reader( rawPayload, type );
        std::uint8_t const modType       { reader.ReadUInt8( )        };
        _isMainModule                    = ( modType & 0x80u ) != 0;
        bool const         hasStart      { ( modType & 0x40u ) != 0   };
        bool const         isRelocatable { ( modType & 0x01u ) != 0   };

        if ( hasStart && !reader.IsAtEnd( ) ) {
            if ( isRelocatable ) {
                _startAddress = reader.ReadFixupTargetSpec( Is32Bit( ) );
            } else {
                AbsoluteStartAddress absAddr { };
                absAddr.frameNumber = reader.ReadUInt16( );
                absAddr.offset      = reader.ReadOffset( Is32Bit( ) );
                _startAddress       = absAddr;
            }
        }
    }

    void OmfModendRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Modend32 : RecordType::Modend );
    }

    void OmfModendRecord::SetIsMainModule( bool const value ) noexcept {
        if ( _isMainModule != value ) {
            _isMainModule = value;
            MarkDirty( );
        }
    }

    void OmfModendRecord::SetStartAddress( StartAddress const address ) {
        _startAddress = std::move( address );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfModendRecord::Clone( ) const {
        return std::make_unique<OmfModendRecord>( *this );
    }

    std::vector<std::byte> OmfModendRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        std::uint8_t    modType { static_cast<std::uint8_t>( _isMainModule ? 0x80u : 0x00u ) };
        if ( std::holds_alternative<FixupTargetSpec>( _startAddress ) ) {
            modType |= 0x41u; // Start address present + Relocatable
            writer.WriteUInt8( modType );
            writer.WriteFixupTargetSpec( std::get<FixupTargetSpec>( _startAddress ), Is32Bit( ) );
        } else if ( std::holds_alternative<AbsoluteStartAddress>( _startAddress ) ) {
            modType |= 0x40u; // Start address present + Physical/Absolute
            writer.WriteUInt8( modType );
            auto const& absAddr { std::get<AbsoluteStartAddress>( _startAddress ) };
            writer.WriteUInt16( absAddr.frameNumber );
            writer.WriteOffset( absAddr.offset, Is32Bit( ) );
        } else {
            writer.WriteUInt8( modType );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 5. OmfExtdefRecord (EXTDEF 0x8C, LEXTDEF 0xB4 / 0xB5)
    //=========================================================================

    OmfExtdefRecord::OmfExtdefRecord( RecordType const type ):
        OmfRecord { type }
    {
        /*empty*/
    }

    OmfExtdefRecord::OmfExtdefRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        while ( !reader.IsAtEnd( ) ) {
            ExternalSymbol sym { };
            sym.name      = reader.ReadString( );
            sym.typeIndex = reader.ReadIndex<TypeIndexTag>( );
            _symbols.push_back( std::move( sym ) );
        }
    }

    void OmfExtdefRecord::SetIsLocal( bool const isLocal, bool const is32Bit ) noexcept {
        if ( !isLocal ) {
            SetRecordTypeProtected( RecordType::Extdef );
        } else {
            SetRecordTypeProtected( is32Bit ? RecordType::Lextdef32 : RecordType::Lextdef );
        }
    }

    void OmfExtdefRecord::SetSymbols( std::vector<ExternalSymbol> const symbols ) {
        _symbols = std::move( symbols );
        MarkDirty( );
    }

    void OmfExtdefRecord::SetSymbolName( std::size_t const index, std::string const newName ) {
        if ( index >= _symbols.size( ) ) {
            throw OmfException( "EXTDEF symbol index out of range" );
        }
        if ( _symbols[index].name != newName ) {
            _symbols[index].name = std::move( newName );
            MarkDirty( );
        }
    }

    void OmfExtdefRecord::AddSymbol( ExternalSymbol const symbol ) {
        _symbols.push_back( std::move( symbol ) );
        MarkDirty( );
    }

    std::size_t OmfExtdefRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& sym : _symbols ) {
            if ( sym.name == oldName ) {
                sym.name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfExtdefRecord::Clone( ) const {
        return std::make_unique<OmfExtdefRecord>( *this );
    }

    std::vector<std::byte> OmfExtdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& sym : _symbols ) {
            writer.WriteString( sym.name );
            writer.WriteIndex( sym.typeIndex );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 6. OmfCextdefRecord (CEXTDEF 0xBC)
    //=========================================================================

    OmfCextdefRecord::OmfCextdefRecord( ):
        OmfRecord { RecordType::Cextdef }
    {
        /*empty*/
    }

    OmfCextdefRecord::OmfCextdefRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Cextdef, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Cextdef );
        while ( !reader.IsAtEnd( ) ) {
            ComdatExternal ext { };
            ext.logicalNameIndex = reader.ReadIndex<NameIndexTag>( );
            ext.typeIndex        = reader.ReadIndex<TypeIndexTag>( );
            _externals.push_back( ext );
        }
    }

    void OmfCextdefRecord::SetExternals( std::vector<ComdatExternal> const externals ) {
        _externals = std::move( externals );
        MarkDirty( );
    }

    void OmfCextdefRecord::AddExternal( ComdatExternal const ext ) {
        _externals.push_back( ext );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfCextdefRecord::Clone( ) const {
        return std::make_unique<OmfCextdefRecord>( *this );
    }

    std::vector<std::byte> OmfCextdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& ext : _externals ) {
            writer.WriteIndex( ext.logicalNameIndex );
            writer.WriteIndex( ext.typeIndex );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 7. OmfTypdefRecord (TYPDEF 0x8E)
    //=========================================================================

    OmfTypdefRecord::OmfTypdefRecord( ):
        OmfRecord { RecordType::Typdef }
    {
        /*empty*/
    }

    OmfTypdefRecord::OmfTypdefRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Typdef, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Typdef );
        _typeName          = reader.ReadString( );
        _rawTypeDescriptor = reader.ReadRemainingBytes( );
    }

    void OmfTypdefRecord::SetTypeName( std::string const name ) {
        if ( _typeName != name ) {
            _typeName = std::move( name );
            MarkDirty( );
        }
    }

    void OmfTypdefRecord::SetRawTypeDescriptor( std::vector<std::byte> const descriptor ) {
        _rawTypeDescriptor = std::move( descriptor );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfTypdefRecord::Clone( ) const {
        return std::make_unique<OmfTypdefRecord>( *this );
    }

    std::vector<std::byte> OmfTypdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteString( _typeName );
        writer.WriteBytes( _rawTypeDescriptor );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 8. OmfPubdefRecord (PUBDEF 0x90/0x91, LPUBDEF 0xB6/0xB7)
    //=========================================================================

    OmfPubdefRecord::OmfPubdefRecord( RecordType const type ):
        OmfRecord { type }
    {
        /*empty*/
    }

    OmfPubdefRecord::OmfPubdefRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _baseGroup   = reader.ReadIndex<GroupIndexTag>( );
        _baseSegment = reader.ReadIndex<SegmentIndexTag>( );
        if ( !_baseSegment.IsValid( ) ) {
            _baseFrame = reader.ReadUInt16( );
        }
        while ( !reader.IsAtEnd( ) ) {
            PublicSymbol sym { };
            sym.name      = reader.ReadString( );
            sym.offset    = reader.ReadOffset( Is32Bit( ) );
            sym.typeIndex = reader.ReadIndex<TypeIndexTag>( );
            _symbols.push_back( std::move( sym ) );
        }
    }

    void OmfPubdefRecord::SetFormat( bool const isLocal, bool const is32Bit ) noexcept {
        if ( isLocal ) {
            SetRecordTypeProtected( is32Bit ? RecordType::Lpubdef32 : RecordType::Lpubdef );
        } else {
            SetRecordTypeProtected( is32Bit ? RecordType::Pubdef32 : RecordType::Pubdef );
        }
    }

    void OmfPubdefRecord::SetBaseGroup( GroupIndex const group ) noexcept {
        if ( _baseGroup != group ) {
            _baseGroup = group;
            MarkDirty( );
        }
    }

    void OmfPubdefRecord::SetBaseSegment( SegmentIndex const segment ) noexcept {
        if ( _baseSegment != segment ) {
            _baseSegment = segment;
            MarkDirty( );
        }
    }

    void OmfPubdefRecord::SetBaseFrame( std::optional<std::uint16_t> const frame ) noexcept {
        if ( _baseFrame != frame ) {
            _baseFrame = frame;
            MarkDirty( );
        }
    }

    void OmfPubdefRecord::SetSymbols( std::vector<PublicSymbol> const symbols ) {
        _symbols = std::move( symbols );
        MarkDirty( );
    }

    void OmfPubdefRecord::SetSymbolName( std::size_t const index, std::string const newName ) {
        if ( index >= _symbols.size( ) ) {
            throw OmfException( "PUBDEF symbol index out of range" );
        }
        if ( _symbols[index].name != newName ) {
            _symbols[index].name = std::move( newName );
            MarkDirty( );
        }
    }

    void OmfPubdefRecord::SetSymbolOffset( std::size_t const index, std::uint32_t const newOffset ) noexcept {
        if ( ( index < _symbols.size( ) ) && ( _symbols[index].offset != newOffset ) ) {
            _symbols[index].offset = newOffset;
            MarkDirty( );
        }
    }

    void OmfPubdefRecord::AddSymbol( PublicSymbol const symbol ) {
        _symbols.push_back( std::move( symbol ) );
        MarkDirty( );
    }

    std::size_t OmfPubdefRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& sym : _symbols ) {
            if ( sym.name == oldName ) {
                sym.name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfPubdefRecord::Clone( ) const {
        return std::make_unique<OmfPubdefRecord>( *this );
    }

    std::vector<std::byte> OmfPubdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _baseGroup );
        writer.WriteIndex( _baseSegment );
        if ( !_baseSegment.IsValid( ) ) {
            writer.WriteUInt16( _baseFrame.value_or( 0 ) );
        }
        for ( auto const& sym : _symbols ) {
            writer.WriteString( sym.name );
            writer.WriteOffset( sym.offset, Is32Bit( ) );
            writer.WriteIndex( sym.typeIndex );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 9. OmfLocsymRecord (LOCSYM 0x92 / LOCSYM32 0x93)
    //=========================================================================

    OmfLocsymRecord::OmfLocsymRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Locsym32 : RecordType::Locsym }
    {
        /*empty*/
    }

    OmfLocsymRecord::OmfLocsymRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _baseGroup   = reader.ReadIndex<GroupIndexTag>( );
        _baseSegment = reader.ReadIndex<SegmentIndexTag>( );
        if ( !_baseSegment.IsValid( ) ) {
            _baseFrame = reader.ReadUInt16( );
        }
        while ( !reader.IsAtEnd( ) ) {
            LocalSymbol sym { };
            sym.name      = reader.ReadString( );
            sym.offset    = reader.ReadOffset( Is32Bit( ) );
            sym.typeIndex = reader.ReadIndex<TypeIndexTag>( );
            _symbols.push_back( std::move( sym ) );
        }
    }

    void OmfLocsymRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Locsym32 : RecordType::Locsym );
    }

    void OmfLocsymRecord::SetBaseGroup( GroupIndex const group ) noexcept {
        if ( _baseGroup != group ) {
            _baseGroup = group;
            MarkDirty( );
        }
    }

    void OmfLocsymRecord::SetBaseSegment( SegmentIndex const segment ) noexcept {
        if ( _baseSegment != segment ) {
            _baseSegment = segment;
            MarkDirty( );
        }
    }

    void OmfLocsymRecord::SetBaseFrame( std::optional<std::uint16_t> const frame ) noexcept {
        if ( _baseFrame != frame ) {
            _baseFrame = frame;
            MarkDirty( );
        }
    }

    void OmfLocsymRecord::SetSymbols( std::vector<LocalSymbol> const symbols ) {
        _symbols = std::move( symbols );
        MarkDirty( );
    }

    std::size_t OmfLocsymRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& sym : _symbols ) {
            if ( sym.name == oldName ) {
                sym.name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfLocsymRecord::Clone( ) const {
        return std::make_unique<OmfLocsymRecord>( *this );
    }

    std::vector<std::byte> OmfLocsymRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _baseGroup );
        writer.WriteIndex( _baseSegment );
        if ( !_baseSegment.IsValid( ) ) {
            writer.WriteUInt16( _baseFrame.value_or( 0 ) );
        }
        for ( auto const& sym : _symbols ) {
            writer.WriteString( sym.name );
            writer.WriteOffset( sym.offset, Is32Bit( ) );
            writer.WriteIndex( sym.typeIndex );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 10. OmfLinnumRecord (LINNUM 0x94 / LINNUM32 0x95)
    //=========================================================================

    OmfLinnumRecord::OmfLinnumRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Linnum32 : RecordType::Linnum }
    {
        /*empty*/
    }

    OmfLinnumRecord::OmfLinnumRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _baseGroup   = reader.ReadIndex<GroupIndexTag>( );
        _baseSegment = reader.ReadIndex<SegmentIndexTag>( );
        while ( !reader.IsAtEnd( ) ) {
            LineNumberEntry entry { };
            entry.lineNumber = reader.ReadUInt16( );
            entry.offset     = reader.ReadOffset( Is32Bit( ) );
            _entries.push_back( entry );
        }
    }

    void OmfLinnumRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Linnum32 : RecordType::Linnum );
    }

    void OmfLinnumRecord::SetBaseGroup( GroupIndex const group ) noexcept {
        if ( _baseGroup != group ) {
            _baseGroup = group;
            MarkDirty( );
        }
    }

    void OmfLinnumRecord::SetBaseSegment( SegmentIndex const segment ) noexcept {
        if ( _baseSegment != segment ) {
            _baseSegment = segment;
            MarkDirty( );
        }
    }

    void OmfLinnumRecord::SetEntries( std::vector<LineNumberEntry> const entries ) {
        _entries = std::move( entries );
        MarkDirty( );
    }

    void OmfLinnumRecord::AddEntry( LineNumberEntry const entry ) {
        _entries.push_back( entry );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfLinnumRecord::Clone( ) const {
        return std::make_unique<OmfLinnumRecord>( *this );
    }

    std::vector<std::byte> OmfLinnumRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _baseGroup );
        writer.WriteIndex( _baseSegment );
        for ( auto const& entry : _entries ) {
            writer.WriteUInt16( entry.lineNumber );
            writer.WriteOffset( entry.offset, Is32Bit( ) );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 11. OmfLinsymRecord (LINSYM 0xC4 / LINSYM32 0xC5)
    //=========================================================================

    OmfLinsymRecord::OmfLinsymRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Linsym32 : RecordType::Linsym }
    {
        /*empty*/
    }

    OmfLinsymRecord::OmfLinsymRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _flags           = reader.ReadUInt8( );
        _symbolNameIndex = reader.ReadIndex<NameIndexTag>( );
        while ( !reader.IsAtEnd( ) ) {
            LineNumberEntry entry { };
            entry.lineNumber = reader.ReadUInt16( );
            entry.offset     = reader.ReadOffset( Is32Bit( ) );
            _entries.push_back( entry );
        }
    }

    void OmfLinsymRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Linsym32 : RecordType::Linsym );
    }

    void OmfLinsymRecord::SetFlags( std::uint8_t const flags ) noexcept {
        if ( _flags != flags ) {
            _flags = flags;
            MarkDirty( );
        }
    }

    void OmfLinsymRecord::SetSymbolNameIndex( NameIndex const index ) noexcept {
        if ( _symbolNameIndex != index ) {
            _symbolNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfLinsymRecord::SetEntries( std::vector<LineNumberEntry> const entries ) {
        _entries = std::move( entries );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfLinsymRecord::Clone( ) const {
        return std::make_unique<OmfLinsymRecord>( *this );
    }

    std::vector<std::byte> OmfLinsymRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt8( _flags );
        writer.WriteIndex( _symbolNameIndex );
        for ( auto const& entry : _entries ) {
            writer.WriteUInt16( entry.lineNumber );
            writer.WriteOffset( entry.offset, Is32Bit( ) );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 12. OmfLnamesRecord (LNAMES 0x96 / LLNAMES 0xCA)
    //=========================================================================

    OmfLnamesRecord::OmfLnamesRecord( bool const isLocal ):
        OmfRecord { isLocal ? RecordType::Llnames : RecordType::Lnames }
    {
        /*empty*/
    }

    OmfLnamesRecord::OmfLnamesRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        while ( !reader.IsAtEnd( ) ) {
            _names.push_back( reader.ReadString( ) );
        }
    }

    void OmfLnamesRecord::SetIsLocal( bool const isLocal ) noexcept {
        SetRecordTypeProtected( isLocal ? RecordType::Llnames : RecordType::Lnames );
    }

    void OmfLnamesRecord::SetNames( std::vector<std::string> const names ) {
        _names = std::move( names );
        MarkDirty( );
    }

    void OmfLnamesRecord::SetName( std::size_t const zeroBasedIndex, std::string const newName ) {
        if ( zeroBasedIndex >= _names.size( ) ) {
            throw OmfException( "LNAMES index out of range" );
        }
        if ( _names[zeroBasedIndex] != newName ) {
            _names[zeroBasedIndex] = std::move( newName );
            MarkDirty( );
        }
    }

    void OmfLnamesRecord::AddName( std::string const name ) {
        _names.push_back( std::move( name ) );
        MarkDirty( );
    }

    std::size_t OmfLnamesRecord::Rename( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& name : _names ) {
            if ( name == oldName ) {
                name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfLnamesRecord::Clone( ) const {
        return std::make_unique<OmfLnamesRecord>( *this );
    }

    std::vector<std::byte> OmfLnamesRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& name : _names ) {
            writer.WriteString( name );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 13. OmfSegdefRecord (SEGDEF 0x98 / SEGDEF32 0x99)
    //=========================================================================

    OmfSegdefRecord::OmfSegdefRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Segdef32 : RecordType::Segdef }
    {
        /*empty*/
    }

    OmfSegdefRecord::OmfSegdefRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader    reader( rawPayload, type );
        std::uint8_t const acbp { reader.ReadUInt8( ) };
        _alignment   = static_cast<Alignment>( ( acbp >> 5 ) & 0x07u );
        _combination = static_cast<Combination>( ( acbp >> 2 ) & 0x07u );
        _isBig       = ( acbp & 0x02u ) != 0;
        _isUse32     = ( acbp & 0x01u ) != 0;

        if ( _alignment == Alignment::Absolute ) {
            _absoluteFrame  = reader.ReadUInt16( );
            _absoluteOffset = reader.ReadUInt8( );
        }

        _segmentLength    = reader.ReadOffset( Is32Bit( ) );
        _segmentNameIndex = reader.ReadIndex<NameIndexTag>( );
        _classNameIndex   = reader.ReadIndex<NameIndexTag>( );
        _overlayNameIndex = reader.ReadIndex<NameIndexTag>( );
    }

    void OmfSegdefRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Segdef32 : RecordType::Segdef );
    }

    void OmfSegdefRecord::SetAlignment( Alignment const value ) noexcept {
        if ( _alignment != value ) {
            _alignment = value;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetCombination( Combination const value ) noexcept {
        if ( _combination != value ) {
            _combination = value;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetMaxLength( bool const value ) noexcept {
        if ( _isBig != value ) {
            _isBig = value;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetUse32( bool const value ) noexcept {
        if ( _isUse32 != value ) {
            _isUse32 = value;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetSegmentLength( std::uint32_t const length ) noexcept {
        if ( _segmentLength != length ) {
            _segmentLength = length;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetSegmentNameIndex( NameIndex const index ) noexcept {
        if ( _segmentNameIndex != index ) {
            _segmentNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetClassNameIndex( NameIndex const index ) noexcept {
        if ( _classNameIndex != index ) {
            _classNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetOverlayNameIndex( NameIndex const index ) noexcept {
        if ( _overlayNameIndex != index ) {
            _overlayNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfSegdefRecord::SetAbsoluteAddress( std::uint16_t const frame, std::uint8_t const offset ) noexcept {
        _alignment      = Alignment::Absolute;
        _absoluteFrame  = frame;
        _absoluteOffset = offset;
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfSegdefRecord::Clone( ) const {
        return std::make_unique<OmfSegdefRecord>( *this );
    }

    std::vector<std::byte> OmfSegdefRecord::SerializePayload( ) const {
        OmfBinaryWriter    writer;
        std::uint8_t const acbp {
            static_cast<std::uint8_t>(
                ( ( static_cast<std::uint8_t>( _alignment ) & 0x07u ) << 5 ) |
                ( ( static_cast<std::uint8_t>( _combination ) & 0x07u ) << 2 ) |
                ( _isBig   ? 0x02u : 0x00u ) |
                ( _isUse32 ? 0x01u : 0x00u )
            )
        };
        writer.WriteUInt8( acbp );

        if ( _alignment == Alignment::Absolute ) {
            writer.WriteUInt16( _absoluteFrame.value_or( 0 ) );
            writer.WriteUInt8( _absoluteOffset.value_or( 0 ) );
        }

        writer.WriteOffset( _segmentLength, Is32Bit( ) );
        writer.WriteIndex( _segmentNameIndex );
        writer.WriteIndex( _classNameIndex );
        writer.WriteIndex( _overlayNameIndex );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 14. OmfGrpdefRecord (GRPDEF 0x9A)
    //=========================================================================

    OmfGrpdefRecord::OmfGrpdefRecord( NameIndex const groupNameIndex ):
        OmfRecord       { RecordType::Grpdef },
        _groupNameIndex { groupNameIndex     }
    {
        /*empty*/
    }

    OmfGrpdefRecord::OmfGrpdefRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Grpdef, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Grpdef );
        _groupNameIndex = reader.ReadIndex<NameIndexTag>( );
        while ( !reader.IsAtEnd( ) ) {
            Component comp { };
            comp.descriptor   = reader.ReadUInt8( );
            comp.segmentIndex = reader.ReadIndex<SegmentIndexTag>( );
            _components.push_back( comp );
        }
    }

    void OmfGrpdefRecord::SetGroupNameIndex( NameIndex const index ) noexcept {
        if ( _groupNameIndex != index ) {
            _groupNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfGrpdefRecord::SetComponents( std::vector<Component> const components ) {
        _components = std::move( components );
        MarkDirty( );
    }

    void OmfGrpdefRecord::AddComponent( Component const component ) {
        _components.push_back( component );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfGrpdefRecord::Clone( ) const {
        return std::make_unique<OmfGrpdefRecord>( *this );
    }

    std::vector<std::byte> OmfGrpdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _groupNameIndex );
        for ( auto const& comp : _components ) {
            writer.WriteUInt8( comp.descriptor );
            writer.WriteIndex( comp.segmentIndex );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 15. OmfFixuppRecord (FIXUPP 0x9C / FIXUPP32 0x9D)
    //=========================================================================

    OmfFixuppRecord::OmfFixuppRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Fixupp32 : RecordType::Fixupp }
    {
        /*empty*/
    }

    OmfFixuppRecord::OmfFixuppRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        while ( !reader.IsAtEnd( ) ) {
            std::uint8_t const firstByte { reader.ReadUInt8( ) };
            if ( ( firstByte & 0x80u ) == 0 ) {
                // THREAD subrecord
                ThreadSubrecord trd { };
                trd.isFrameThread = ( firstByte & 0x40u ) != 0;
                trd.method        = static_cast<std::uint8_t>( ( firstByte >> 2 ) & 0x07u );
                trd.threadNumber  = static_cast<std::uint8_t>( firstByte & 0x03u );
                if ( !trd.isFrameThread || ( ( trd.method != 4u ) && ( trd.method != 5u ) ) ) {
                    trd.index = reader.ReadRawIndex( );
                }
                _subrecords.push_back( trd );
            } else {
                // FIXUP subrecord (LOCAT is 2 bytes big-endian)
                std::uint8_t const secondByte { reader.ReadUInt8( ) };
                FixupSubrecord     fix        { };
                fix.isSegmentRelative = ( firstByte & 0x40u ) != 0;
                fix.location          = static_cast<FixupLocationType>( ( firstByte >> 2 ) & 0x0Fu );
                fix.dataRecordOffset  = static_cast<std::uint16_t>( ( ( firstByte & 0x03u ) << 8 ) | secondByte );
                fix.target            = reader.ReadFixupTargetSpec( Is32Bit( ) );
                _subrecords.push_back( fix );
            }
        }
    }

    void OmfFixuppRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Fixupp32 : RecordType::Fixupp );
    }

    void OmfFixuppRecord::SetSubrecords( std::vector<Subrecord> const subrecords ) {
        _subrecords = std::move( subrecords );
        MarkDirty( );
    }

    void OmfFixuppRecord::AddSubrecord( Subrecord const subrecord ) {
        _subrecords.push_back( std::move( subrecord ) );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfFixuppRecord::Clone( ) const {
        return std::make_unique<OmfFixuppRecord>( *this );
    }

    std::vector<std::byte> OmfFixuppRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& sub : _subrecords ) {
            if ( std::holds_alternative<ThreadSubrecord>( sub ) ) {
                auto const&        trd     { std::get<ThreadSubrecord>( sub ) };
                std::uint8_t const trdByte {
                    static_cast<std::uint8_t>(
                        ( trd.isFrameThread ? 0x40u : 0x00u ) |
                        ( ( trd.method & 0x07u ) << 2 ) |
                        ( trd.threadNumber & 0x03u )
                    )
                };
                writer.WriteUInt8( trdByte );
                if ( !trd.isFrameThread || ( ( trd.method != 4u ) && ( trd.method != 5u ) ) ) {
                    writer.WriteRawIndex( trd.index );
                }
            } else {
                auto const&        fix     { std::get<FixupSubrecord>( sub ) };
                std::uint8_t const locatHi {
                    static_cast<std::uint8_t>(
                        0x80u |
                        ( fix.isSegmentRelative ? 0x40u : 0x00u ) |
                        ( ( static_cast<std::uint8_t>( fix.location ) & 0x0Fu ) << 2 ) |
                        ( ( fix.dataRecordOffset >> 8 ) & 0x03u )
                    )
                };
                std::uint8_t const locatLo { static_cast<std::uint8_t>( fix.dataRecordOffset & 0xFFu ) };
                writer.WriteUInt8( locatHi );
                writer.WriteUInt8( locatLo );
                writer.WriteFixupTargetSpec( fix.target, Is32Bit( ) );
            }
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 16. OmfLedataRecord (LEDATA 0xA0 / LEDATA32 0xA1)
    //=========================================================================

    OmfLedataRecord::OmfLedataRecord( SegmentIndex const segmentIndex, std::uint32_t const dataOffset, std::vector<std::byte> const data, bool const is32Bit ):
        OmfRecord     { is32Bit ? RecordType::Ledata32 : RecordType::Ledata },
        _segmentIndex { segmentIndex                                        },
        _dataOffset   { dataOffset                                          },
        _data         { std::move( data )                                   }
    {
        /*empty*/
    }

    OmfLedataRecord::OmfLedataRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _segmentIndex = reader.ReadIndex<SegmentIndexTag>( );
        _dataOffset   = reader.ReadOffset( Is32Bit( ) );
        _data         = reader.ReadRemainingBytes( );
    }

    void OmfLedataRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Ledata32 : RecordType::Ledata );
    }

    void OmfLedataRecord::SetSegmentIndex( SegmentIndex const segment ) noexcept {
        if ( _segmentIndex != segment ) {
            _segmentIndex = segment;
            MarkDirty( );
        }
    }

    void OmfLedataRecord::SetDataOffset( std::uint32_t const offset ) noexcept {
        if ( _dataOffset != offset ) {
            _dataOffset = offset;
            MarkDirty( );
        }
    }

    void OmfLedataRecord::SetData( std::vector<std::byte> const newData ) {
        _data = std::move( newData );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfLedataRecord::Clone( ) const {
        return std::make_unique<OmfLedataRecord>( *this );
    }

    std::vector<std::byte> OmfLedataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _segmentIndex );
        writer.WriteOffset( _dataOffset, Is32Bit( ) );
        writer.WriteBytes( _data );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 17. OmfLidataRecord (LIDATA 0xA2 / LIDATA32 0xA3)
    //=========================================================================

    OmfLidataRecord::OmfLidataRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Lidata32 : RecordType::Lidata }
    {
        /*empty*/
    }

    OmfLidataRecord::OmfLidataRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _segmentIndex = reader.ReadIndex<SegmentIndexTag>( );
        _dataOffset   = reader.ReadOffset( Is32Bit( ) );
        while ( !reader.IsAtEnd( ) ) {
            _blocks.push_back( reader.ReadIteratedDataBlock( Is32Bit( ) ) );
        }
    }

    void OmfLidataRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Lidata32 : RecordType::Lidata );
    }

    void OmfLidataRecord::SetSegmentIndex( SegmentIndex const segment ) noexcept {
        if ( _segmentIndex != segment ) {
            _segmentIndex = segment;
            MarkDirty( );
        }
    }

    void OmfLidataRecord::SetDataOffset( std::uint32_t const offset ) noexcept {
        if ( _dataOffset != offset ) {
            _dataOffset = offset;
            MarkDirty( );
        }
    }

    void OmfLidataRecord::SetBlocks( std::vector<IteratedDataBlock> const blocks ) {
        _blocks = std::move( blocks );
        MarkDirty( );
    }

    std::vector<std::byte> OmfLidataRecord::ExpandData( ) const {
        std::vector<std::byte> expanded;
        for ( auto const& block : _blocks ) {
            ExpandIteratedBlockRecursive( block, expanded );
        }
        return expanded;
    }

    std::unique_ptr<OmfRecord> OmfLidataRecord::Clone( ) const {
        return std::make_unique<OmfLidataRecord>( *this );
    }

    std::vector<std::byte> OmfLidataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _segmentIndex );
        writer.WriteOffset( _dataOffset, Is32Bit( ) );
        for ( auto const& block : _blocks ) {
            writer.WriteIteratedDataBlock( block, Is32Bit( ) );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 18. OmfComdefRecord (COMDEF 0xB0 / LCOMDEF 0xB8)
    //=========================================================================

    OmfComdefRecord::OmfComdefRecord( bool const isLocal ):
        OmfRecord { isLocal ? RecordType::Lcomdef : RecordType::Comdef }
    {
        /*empty*/
    }

    OmfComdefRecord::OmfComdefRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        while ( !reader.IsAtEnd( ) ) {
            CommunalSymbol sym { };
            sym.name            = reader.ReadString( );
            sym.typeIndex       = reader.ReadIndex<TypeIndexTag>( );
            sym.dataSegmentType = reader.ReadUInt8( );
            sym.elementCount    = reader.ReadCommunalNumber( );
            if ( sym.dataSegmentType == static_cast<std::uint8_t>( DataSegmentType::FarComm ) ) {
                sym.elementSize = reader.ReadCommunalNumber( );
            } else {
                sym.elementSize = 1;
            }
            _symbols.push_back( std::move( sym ) );
        }
    }

    void OmfComdefRecord::SetIsLocal( bool const isLocal ) noexcept {
        SetRecordTypeProtected( isLocal ? RecordType::Lcomdef : RecordType::Comdef );
    }

    void OmfComdefRecord::SetSymbols( std::vector<CommunalSymbol> const symbols ) {
        _symbols = std::move( symbols );
        MarkDirty( );
    }

    void OmfComdefRecord::AddSymbol( CommunalSymbol const symbol ) {
        _symbols.push_back( std::move( symbol ) );
        MarkDirty( );
    }

    std::size_t OmfComdefRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& sym : _symbols ) {
            if ( sym.name == oldName ) {
                sym.name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfComdefRecord::Clone( ) const {
        return std::make_unique<OmfComdefRecord>( *this );
    }

    std::vector<std::byte> OmfComdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& sym : _symbols ) {
            writer.WriteString( sym.name );
            writer.WriteIndex( sym.typeIndex );
            writer.WriteUInt8( sym.dataSegmentType );
            writer.WriteCommunalNumber( sym.elementCount );
            if ( sym.dataSegmentType == static_cast<std::uint8_t>( DataSegmentType::FarComm ) ) {
                writer.WriteCommunalNumber( sym.elementSize );
            }
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 19. OmfBakpatRecord (BAKPAT 0xB2 / BAKPAT32 0xB3)
    //=========================================================================

    OmfBakpatRecord::OmfBakpatRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Bakpat32 : RecordType::Bakpat }
    {
        /*empty*/
    }

    OmfBakpatRecord::OmfBakpatRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _segmentIndex = reader.ReadIndex<SegmentIndexTag>( );
        _locationType = static_cast<FixupLocationType>( reader.ReadUInt8( ) );
        while ( !reader.IsAtEnd( ) ) {
            BackpatchEntry entry { };
            entry.offset = reader.ReadOffset( Is32Bit( ) );
            entry.value  = reader.ReadOffset( Is32Bit( ) );
            _entries.push_back( entry );
        }
    }

    void OmfBakpatRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Bakpat32 : RecordType::Bakpat );
    }

    void OmfBakpatRecord::SetSegmentIndex( SegmentIndex const segment ) noexcept {
        if ( _segmentIndex != segment ) {
            _segmentIndex = segment;
            MarkDirty( );
        }
    }

    void OmfBakpatRecord::SetLocationType( FixupLocationType const type ) noexcept {
        if ( _locationType != type ) {
            _locationType = type;
            MarkDirty( );
        }
    }

    void OmfBakpatRecord::SetEntries( std::vector<BackpatchEntry> const entries ) {
        _entries = std::move( entries );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfBakpatRecord::Clone( ) const {
        return std::make_unique<OmfBakpatRecord>( *this );
    }

    std::vector<std::byte> OmfBakpatRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _segmentIndex );
        writer.WriteUInt8( static_cast<std::uint8_t>( _locationType ) );
        for ( auto const& entry : _entries ) {
            writer.WriteOffset( entry.offset, Is32Bit( ) );
            writer.WriteOffset( entry.value, Is32Bit( ) );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 20. OmfNbkpatRecord (NBKPAT 0xC8 / NBKPAT32 0xC9)
    //=========================================================================

    OmfNbkpatRecord::OmfNbkpatRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Nbkpat32 : RecordType::Nbkpat }
    {
        /*empty*/
    }

    OmfNbkpatRecord::OmfNbkpatRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _locationType    = static_cast<FixupLocationType>( reader.ReadUInt8( ) );
        _publicNameIndex = reader.ReadIndex<NameIndexTag>( );
        while ( !reader.IsAtEnd( ) ) {
            BackpatchEntry entry { };
            entry.offset = reader.ReadOffset( Is32Bit( ) );
            entry.value  = reader.ReadOffset( Is32Bit( ) );
            _entries.push_back( entry );
        }
    }

    void OmfNbkpatRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Nbkpat32 : RecordType::Nbkpat );
    }

    void OmfNbkpatRecord::SetLocationType( FixupLocationType const type ) noexcept {
        if ( _locationType != type ) {
            _locationType = type;
            MarkDirty( );
        }
    }

    void OmfNbkpatRecord::SetPublicNameIndex( NameIndex const index ) noexcept {
        if ( _publicNameIndex != index ) {
            _publicNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfNbkpatRecord::SetEntries( std::vector<BackpatchEntry> const entries ) {
        _entries = std::move( entries );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfNbkpatRecord::Clone( ) const {
        return std::make_unique<OmfNbkpatRecord>( *this );
    }

    std::vector<std::byte> OmfNbkpatRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt8( static_cast<std::uint8_t>( _locationType ) );
        writer.WriteIndex( _publicNameIndex );
        for ( auto const& entry : _entries ) {
            writer.WriteOffset( entry.offset, Is32Bit( ) );
            writer.WriteOffset( entry.value, Is32Bit( ) );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 21. OmfComdatRecord (COMDAT 0xC2 / COMDAT32 0xC3)
    //=========================================================================

    OmfComdatRecord::OmfComdatRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Comdat32 : RecordType::Comdat }
    {
        /*empty*/
    }

    OmfComdatRecord::OmfComdatRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader    reader( rawPayload, type );
        _flags                  = reader.ReadUInt8( );
        std::uint8_t const attr { reader.ReadUInt8( ) };
        _selectionCriteria      = static_cast<SelectionCriteria>( attr & 0xF0u );
        _allocationType         = static_cast<AllocationType>( attr & 0x0Fu );
        _alignment              = static_cast<OmfSegdefRecord::Alignment>( reader.ReadUInt8( ) & 0x0Fu );
        _dataOffset             = reader.ReadOffset( Is32Bit( ) );
        _typeIndex              = reader.ReadIndex<TypeIndexTag>( );

        if ( _allocationType == AllocationType::Explicit ) {
            _publicBaseGroup   = reader.ReadIndex<GroupIndexTag>( );
            _publicBaseSegment = reader.ReadIndex<SegmentIndexTag>( );
            if ( !_publicBaseSegment.IsValid( ) ) {
                _publicBaseFrame = reader.ReadUInt16( );
            }
        }

        _publicNameIndex = reader.ReadIndex<NameIndexTag>( );

        if ( IsIteratedData( ) ) {
            std::vector<OmfLidataRecord::IteratedDataBlock> blocks;
            while ( !reader.IsAtEnd( ) ) {
                blocks.push_back( reader.ReadIteratedDataBlock( Is32Bit( ) ) );
            }
            _dataPayload = std::move( blocks );
        } else {
            _dataPayload = reader.ReadRemainingBytes( );
        }
    }

    void OmfComdatRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Comdat32 : RecordType::Comdat );
    }

    void OmfComdatRecord::SetFlags( std::uint8_t const flags ) noexcept {
        if ( _flags != flags ) {
            _flags = flags;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetSelectionCriteria( SelectionCriteria const criteria ) noexcept {
        if ( _selectionCriteria != criteria ) {
            _selectionCriteria = criteria;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetAllocationType( AllocationType const allocType ) noexcept {
        if ( _allocationType != allocType ) {
            _allocationType = allocType;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetAlignment( OmfSegdefRecord::Alignment const align ) noexcept {
        if ( _alignment != align ) {
            _alignment = align;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetDataOffset( std::uint32_t const offset ) noexcept {
        if ( _dataOffset != offset ) {
            _dataOffset = offset;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetTypeIndex( TypeIndex const index ) noexcept {
        if ( _typeIndex != index ) {
            _typeIndex = index;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetExplicitBase( GroupIndex const group, SegmentIndex const segment, std::optional<std::uint16_t> const frame ) noexcept {
        _allocationType    = AllocationType::Explicit;
        _publicBaseGroup   = group;
        _publicBaseSegment = segment;
        _publicBaseFrame   = frame;
        MarkDirty( );
    }

    void OmfComdatRecord::SetPublicNameIndex( NameIndex const index ) noexcept {
        if ( _publicNameIndex != index ) {
            _publicNameIndex = index;
            MarkDirty( );
        }
    }

    void OmfComdatRecord::SetDataPayload( DataPayload const payload ) {
        if ( std::holds_alternative<std::vector<OmfLidataRecord::IteratedDataBlock>>( payload ) ) {
            _flags |= 0x02u;
        } else {
            _flags &= static_cast<std::uint8_t>( ~0x02u );
        }
        _dataPayload = std::move( payload );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfComdatRecord::Clone( ) const {
        return std::make_unique<OmfComdatRecord>( *this );
    }

    std::vector<std::byte> OmfComdatRecord::SerializePayload( ) const {
        OmfBinaryWriter    writer;
        writer.WriteUInt8( _flags );
        std::uint8_t const attr {
            static_cast<std::uint8_t>(
                ( static_cast<std::uint8_t>( _selectionCriteria ) & 0xF0u ) |
                ( static_cast<std::uint8_t>( _allocationType ) & 0x0Fu )
            )
        };
        writer.WriteUInt8( attr );
        writer.WriteUInt8( static_cast<std::uint8_t>( _alignment ) );
        writer.WriteOffset( _dataOffset, Is32Bit( ) );
        writer.WriteIndex( _typeIndex );

        if ( _allocationType == AllocationType::Explicit ) {
            writer.WriteIndex( _publicBaseGroup );
            writer.WriteIndex( _publicBaseSegment );
            if ( !_publicBaseSegment.IsValid( ) ) {
                writer.WriteUInt16( _publicBaseFrame.value_or( 0 ) );
            }
        }

        writer.WriteIndex( _publicNameIndex );

        if ( std::holds_alternative<std::vector<OmfLidataRecord::IteratedDataBlock>>( _dataPayload ) ) {
            auto const& blocks { std::get<std::vector<OmfLidataRecord::IteratedDataBlock>>( _dataPayload ) };
            for ( auto const& block : blocks ) {
                writer.WriteIteratedDataBlock( block, Is32Bit( ) );
            }
        } else {
            writer.WriteBytes( std::get<std::vector<std::byte>>( _dataPayload ) );
        }

        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 22. OmfAliasRecord (ALIAS 0xC6)
    //=========================================================================

    OmfAliasRecord::OmfAliasRecord( ):
        OmfRecord { RecordType::Alias }
    {
        /*empty*/
    }

    OmfAliasRecord::OmfAliasRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Alias, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Alias );
        while ( !reader.IsAtEnd( ) ) {
            AliasEntry entry { };
            entry.aliasName      = reader.ReadString( );
            entry.substituteName = reader.ReadString( );
            _aliases.push_back( std::move( entry ) );
        }
    }

    void OmfAliasRecord::SetAliases( std::vector<AliasEntry> const aliases ) {
        _aliases = std::move( aliases );
        MarkDirty( );
    }

    void OmfAliasRecord::AddAlias( AliasEntry const entry ) {
        _aliases.push_back( std::move( entry ) );
        MarkDirty( );
    }

    std::size_t OmfAliasRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& entry : _aliases ) {
            if ( entry.aliasName == oldName ) {
                entry.aliasName = std::string( newName );
                ++count;
            }
            if ( entry.substituteName == oldName ) {
                entry.substituteName = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfAliasRecord::Clone( ) const {
        return std::make_unique<OmfAliasRecord>( *this );
    }

    std::vector<std::byte> OmfAliasRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& entry : _aliases ) {
            writer.WriteString( entry.aliasName );
            writer.WriteString( entry.substituteName );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 23. OmfVernumRecord (VERNUM 0xCC) & OmfVendextRecord (VENDEXT 0xCE)
    //=========================================================================

    OmfVernumRecord::OmfVernumRecord( std::string const version ):
        OmfRecord { RecordType::Vernum   },
        _version  { std::move( version ) }
    {
        /*empty*/
    }

    OmfVernumRecord::OmfVernumRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Vernum, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Vernum );
        _version = reader.ReadString( );
    }

    void OmfVernumRecord::SetVersion( std::string const newVersion ) {
        if ( _version != newVersion ) {
            _version = std::move( newVersion );
            MarkDirty( );
        }
    }

    std::unique_ptr<OmfRecord> OmfVernumRecord::Clone( ) const {
        return std::make_unique<OmfVernumRecord>( *this );
    }

    std::vector<std::byte> OmfVernumRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteString( _version );
        return writer.TakeBuffer( );
    }

    OmfVendextRecord::OmfVendextRecord( std::uint16_t const subtype, std::vector<std::byte> const extensionData ):
        OmfRecord      ( RecordType::Vendext        ),
        _subtype       ( subtype                    ),
        _extensionData ( std::move( extensionData ) )
    {
        /*empty*/
    }

    OmfVendextRecord::OmfVendextRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord ( RecordType::Vendext, rawPayload, originalChecksum, hadValidChecksum )
    {
        OmfBinaryReader reader( rawPayload, RecordType::Vendext );
        _subtype       = reader.ReadUInt16( );
        _extensionData = reader.ReadRemainingBytes( );
    }

    void OmfVendextRecord::SetSubtype( std::uint16_t const subtype ) noexcept {
        if ( _subtype != subtype ) {
            _subtype = subtype;
            MarkDirty( );
        }
    }

    void OmfVendextRecord::SetExtensionData( std::vector<std::byte> const data ) {
        _extensionData = std::move( data );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfVendextRecord::Clone( ) const {
        return std::make_unique<OmfVendextRecord>( *this );
    }

    std::vector<std::byte> OmfVendextRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt16( _subtype );
        writer.WriteBytes( _extensionData );
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 24. Intel OMF-86 legacy records (0x6E..0x7E, 0x84..0x86)
    //=========================================================================

    OmfRheadrRecord::OmfRheadrRecord( ):
        OmfRecord { RecordType::Rheadr }
    {
        /*empty*/
    }

    OmfRheadrRecord::OmfRheadrRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Rheadr, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Rheadr );
        _moduleName = reader.ReadString( );
        if ( !reader.IsAtEnd( ) ) {
            _moduleType = reader.ReadUInt8( );
        }
        _trailingAttributes = reader.ReadRemainingBytes( );
    }

    void OmfRheadrRecord::SetModuleName( std::string const name ) {
        if ( _moduleName != name ) {
            _moduleName = std::move( name );
            MarkDirty( );
        }
    }

    void OmfRheadrRecord::SetModuleType( std::uint8_t const type ) noexcept {
        if ( _moduleType != type ) {
            _moduleType = type;
            MarkDirty( );
        }
    }

    void OmfRheadrRecord::SetTrailingAttributes( std::vector<std::byte> const attrs ) {
        _trailingAttributes = std::move( attrs );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfRheadrRecord::Clone( ) const {
        return std::make_unique<OmfRheadrRecord>( *this );
    }

    std::vector<std::byte> OmfRheadrRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteString( _moduleName );
        writer.WriteUInt8( _moduleType );
        writer.WriteBytes( _trailingAttributes );
        return writer.TakeBuffer( );
    }

    // REGINT (0x70)
    OmfRegintRecord::OmfRegintRecord( ):
        OmfRecord { RecordType::Regint }
    {
        /*empty*/
    }

    OmfRegintRecord::OmfRegintRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Regint, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Regint );
        while ( !reader.IsAtEnd( ) ) {
            RegisterInitEntry  entry   { };
            std::uint8_t const regType { reader.ReadUInt8( ) };
            entry.registerId    = static_cast<RegisterId>( ( regType >> 6 ) & 0x03u );
            entry.isRelocatable = ( regType & 0x01u ) != 0;
            if ( entry.isRelocatable ) {
                entry.relocTarget = reader.ReadFixupTargetSpec( false );
            } else {
                entry.explicitFrame = reader.ReadUInt16( );
                if ( ( entry.registerId == RegisterId::CsAndIp ) ||
                     ( entry.registerId == RegisterId::SsAndSp ) ) {
                    entry.explicitOffset = reader.ReadUInt16( );
                }
            }
            _entries.push_back( entry );
        }
    }

    void OmfRegintRecord::SetEntries( std::vector<RegisterInitEntry> const entries ) {
        _entries = std::move( entries );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfRegintRecord::Clone( ) const {
        return std::make_unique<OmfRegintRecord>( *this );
    }

    std::vector<std::byte> OmfRegintRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& entry : _entries ) {
            std::uint8_t const regType {
                static_cast<std::uint8_t>(
                    ( ( static_cast<std::uint8_t>( entry.registerId ) & 0x03u ) << 6 ) |
                    ( entry.isRelocatable ? 0x01u : 0x00u )
                )
            };
            writer.WriteUInt8( regType );
            if ( entry.isRelocatable ) {
                writer.WriteFixupTargetSpec( entry.relocTarget, false );
            } else {
                writer.WriteUInt16( entry.explicitFrame );
                if ( ( entry.registerId == RegisterId::CsAndIp ) ||
                     ( entry.registerId == RegisterId::SsAndSp ) ) {
                    writer.WriteUInt16( entry.explicitOffset.value_or( 0 ) );
                }
            }
        }
        return writer.TakeBuffer( );
    }

    // REDATA (0x72)
    OmfRedataRecord::OmfRedataRecord( ):
        OmfRecord { RecordType::Redata }
    {
        /*empty*/
    }

    OmfRedataRecord::OmfRedataRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Redata, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Redata );
        _baseSpec = reader.ReadFixupTargetSpec( false );
        _data     = reader.ReadRemainingBytes( );
    }

    void OmfRedataRecord::SetBaseSpec( FixupTargetSpec const spec ) {
        _baseSpec = spec;
        MarkDirty( );
    }

    void OmfRedataRecord::SetData( std::vector<std::byte> const data ) {
        _data = std::move( data );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfRedataRecord::Clone( ) const {
        return std::make_unique<OmfRedataRecord>( *this );
    }

    std::vector<std::byte> OmfRedataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteFixupTargetSpec( _baseSpec, false );
        writer.WriteBytes( _data );
        return writer.TakeBuffer( );
    }

    // RIDATA (0x74)
    OmfRidataRecord::OmfRidataRecord( ):
        OmfRecord { RecordType::Ridata }
    {
        /*empty*/
    }

    OmfRidataRecord::OmfRidataRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Ridata, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Ridata );
        _baseSpec = reader.ReadFixupTargetSpec( false );
        while ( !reader.IsAtEnd( ) ) {
            _blocks.push_back( reader.ReadIteratedDataBlock( false ) );
        }
    }

    void OmfRidataRecord::SetBaseSpec( FixupTargetSpec const spec ) {
        _baseSpec = spec;
        MarkDirty( );
    }

    void OmfRidataRecord::SetBlocks( std::vector<IteratedDataBlock> const blocks ) {
        _blocks = std::move( blocks );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfRidataRecord::Clone( ) const {
        return std::make_unique<OmfRidataRecord>( *this );
    }

    std::vector<std::byte> OmfRidataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteFixupTargetSpec( _baseSpec, false );
        for ( auto const& block : _blocks ) {
            writer.WriteIteratedDataBlock( block, false );
        }
        return writer.TakeBuffer( );
    }

    // OVLDEF (0x76)
    OmfOvldefRecord::OmfOvldefRecord( ):
        OmfRecord { RecordType::Ovldef }
    {
        /*empty*/
    }

    OmfOvldefRecord::OmfOvldefRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Ovldef, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Ovldef );
        _overlayName        = reader.ReadString( );
        _locationBlock      = reader.ReadUInt16( );
        _locationByteOffset = reader.ReadUInt16( );
        _overlayAttributes  = reader.ReadUInt8( );
        if ( ( _overlayAttributes & 0x02u ) != 0 ) {
            _sharedOverlayIndex = reader.ReadIndex<OverlayIndexTag>( );
        }
        if ( ( _overlayAttributes & 0x01u ) != 0 ) {
            _adjacentOverlayIndex = reader.ReadIndex<OverlayIndexTag>( );
        }
    }

    void OmfOvldefRecord::SetOverlayName( std::string const name ) {
        if ( _overlayName != name ) {
            _overlayName = std::move( name );
            MarkDirty( );
        }
    }

    void OmfOvldefRecord::SetLocation( std::uint16_t const block, std::uint16_t const byteOffset ) noexcept {
        _locationBlock      = block;
        _locationByteOffset = byteOffset;
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfOvldefRecord::Clone( ) const {
        return std::make_unique<OmfOvldefRecord>( *this );
    }

    std::vector<std::byte> OmfOvldefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteString( _overlayName );
        writer.WriteUInt16( _locationBlock );
        writer.WriteUInt16( _locationByteOffset );
        writer.WriteUInt8( _overlayAttributes );
        if ( ( _overlayAttributes & 0x02u ) != 0 ) {
            writer.WriteIndex( _sharedOverlayIndex );
        }
        if ( ( _overlayAttributes & 0x01u ) != 0 ) {
            writer.WriteIndex( _adjacentOverlayIndex );
        }
        return writer.TakeBuffer( );
    }

    // ENDREC (0x78)
    OmfEndrecRecord::OmfEndrecRecord( EndType const endType ):
        OmfRecord { RecordType::Endrec },
        _endType  { endType            }
    {
        /*empty*/
    }

    OmfEndrecRecord::OmfEndrecRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Endrec, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Endrec );
        _endType = static_cast<EndType>( reader.ReadUInt8( ) );
    }

    void OmfEndrecRecord::SetEndType( EndType const type ) noexcept {
        if ( _endType != type ) {
            _endType = type;
            MarkDirty( );
        }
    }

    std::unique_ptr<OmfRecord> OmfEndrecRecord::Clone( ) const {
        return std::make_unique<OmfEndrecRecord>( *this );
    }

    std::vector<std::byte> OmfEndrecRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt8( static_cast<std::uint8_t>( _endType ) );
        return writer.TakeBuffer( );
    }

    // BLKDEF (0x7A / 0x7B)
    OmfBlkdefRecord::OmfBlkdefRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Blkdef32 : RecordType::Blkdef }
    {
        /*empty*/
    }

    OmfBlkdefRecord::OmfBlkdefRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, type );
        _baseGroup   = reader.ReadIndex<GroupIndexTag>( );
        _baseSegment = reader.ReadIndex<SegmentIndexTag>( );
        if ( !_baseSegment.IsValid( ) ) {
            _baseFrame = reader.ReadUInt16( );
        }
        _blockName      = reader.ReadString( );
        _blockOffset    = reader.ReadOffset( Is32Bit( ) );
        _blockLength    = reader.ReadOffset( Is32Bit( ) );
        _procedureFlags = reader.ReadUInt8( );
        if ( ( _procedureFlags & 0x80u ) != 0 ) {
            _returnAddressOffset = reader.ReadOffset( ( _procedureFlags & 0x40u ) != 0 );
        }
        if ( !_blockName.empty( ) && !reader.IsAtEnd( ) ) {
            _typeIndex = reader.ReadIndex<TypeIndexTag>( );
        }
    }

    void OmfBlkdefRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Blkdef32 : RecordType::Blkdef );
    }

    void OmfBlkdefRecord::SetBase( GroupIndex const group, SegmentIndex const segment, std::optional<std::uint16_t> const frame ) noexcept {
        _baseGroup   = group;
        _baseSegment = segment;
        _baseFrame   = frame;
        MarkDirty( );
    }

    void OmfBlkdefRecord::SetBlockName( std::string const name ) {
        if ( _blockName != name ) {
            _blockName = std::move( name );
            MarkDirty( );
        }
    }

    void OmfBlkdefRecord::SetBlockOffset( std::uint32_t const offset ) noexcept {
        if ( _blockOffset != offset ) {
            _blockOffset = offset;
            MarkDirty( );
        }
    }

    void OmfBlkdefRecord::SetBlockLength( std::uint32_t const length ) noexcept {
        if ( _blockLength != length ) {
            _blockLength = length;
            MarkDirty( );
        }
    }

    void OmfBlkdefRecord::SetProcedureFlags( std::uint8_t const flags ) noexcept {
        if ( _procedureFlags != flags ) {
            _procedureFlags = flags;
            MarkDirty( );
        }
    }

    void OmfBlkdefRecord::SetReturnAddressOffset( std::optional<std::uint32_t> const offset ) noexcept {
        _returnAddressOffset = offset;
        MarkDirty( );
    }

    void OmfBlkdefRecord::SetTypeIndex( TypeIndex const index ) noexcept {
        if ( _typeIndex != index ) {
            _typeIndex = index;
            MarkDirty( );
        }
    }

    std::unique_ptr<OmfRecord> OmfBlkdefRecord::Clone( ) const {
        return std::make_unique<OmfBlkdefRecord>( *this );
    }

    std::vector<std::byte> OmfBlkdefRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteIndex( _baseGroup );
        writer.WriteIndex( _baseSegment );
        if ( !_baseSegment.IsValid( ) ) {
            writer.WriteUInt16( _baseFrame.value_or( 0 ) );
        }
        writer.WriteString( _blockName );
        writer.WriteOffset( _blockOffset, Is32Bit( ) );
        writer.WriteOffset( _blockLength, Is32Bit( ) );
        writer.WriteUInt8( _procedureFlags );
        if ( ( _procedureFlags & 0x80u ) != 0 ) {
            writer.WriteOffset( _returnAddressOffset.value_or( 0 ), ( _procedureFlags & 0x40u ) != 0 );
        }
        if ( !_blockName.empty( ) ) {
            writer.WriteIndex( _typeIndex );
        }
        return writer.TakeBuffer( );
    }

    // BLKEND (0x7C / 0x7D)
    OmfBlkendRecord::OmfBlkendRecord( bool const is32Bit ):
        OmfRecord { is32Bit ? RecordType::Blkend32 : RecordType::Blkend }
    {
        /*empty*/
    }

    OmfBlkendRecord::OmfBlkendRecord( RecordType const type, std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { type, rawPayload, originalChecksum, hadValidChecksum }
    {
        /*empty*/
    }

    void OmfBlkendRecord::SetIs32Bit( bool const is32Bit ) noexcept {
        SetRecordTypeProtected( is32Bit ? RecordType::Blkend32 : RecordType::Blkend );
    }

    std::unique_ptr<OmfRecord> OmfBlkendRecord::Clone( ) const {
        return std::make_unique<OmfBlkendRecord>( *this );
    }

    std::vector<std::byte> OmfBlkendRecord::SerializePayload( ) const {
        return { };
    }

    // DEBSYM (0x7E)
    OmfDebsymRecord::OmfDebsymRecord( ):
        OmfRecord { RecordType::Debsym }
    {
        /*empty*/
    }

    OmfDebsymRecord::OmfDebsymRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Debsym, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Debsym );
        _frameMethod = reader.ReadUInt8( );
        _baseSpec    = reader.ReadFixupTargetSpec( false );
        while ( !reader.IsAtEnd( ) ) {
            DebugSymbol sym { };
            sym.name      = reader.ReadString( );
            sym.offset    = reader.ReadUInt16( );
            sym.typeIndex = reader.ReadIndex<TypeIndexTag>( );
            _symbols.push_back( std::move( sym ) );
        }
    }

    void OmfDebsymRecord::SetFrameMethod( std::uint8_t const method ) noexcept {
        if ( _frameMethod != method ) {
            _frameMethod = method;
            MarkDirty( );
        }
    }

    void OmfDebsymRecord::SetBaseSpec( FixupTargetSpec const spec ) {
        _baseSpec = spec;
        MarkDirty( );
    }

    void OmfDebsymRecord::SetSymbols( std::vector<DebugSymbol> const symbols ) {
        _symbols = std::move( symbols );
        MarkDirty( );
    }

    std::size_t OmfDebsymRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& sym : _symbols ) {
            if ( sym.name == oldName ) {
                sym.name = std::string( newName );
                ++count;
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfDebsymRecord::Clone( ) const {
        return std::make_unique<OmfDebsymRecord>( *this );
    }

    std::vector<std::byte> OmfDebsymRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt8( _frameMethod );
        writer.WriteFixupTargetSpec( _baseSpec, false );
        for ( auto const& sym : _symbols ) {
            writer.WriteString( sym.name );
            writer.WriteUInt16( static_cast<std::uint16_t>( sym.offset ) );
            writer.WriteIndex( sym.typeIndex );
        }
        return writer.TakeBuffer( );
    }

    // PEDATA (0x84)
    OmfPedataRecord::OmfPedataRecord( std::uint16_t const frameNumber, std::uint8_t const offset, std::vector<std::byte> const data ):
        OmfRecord    { RecordType::Pedata },
        _frameNumber { frameNumber        },
        _offset      { offset             },
        _data        { std::move( data )  }
    {
        /*empty*/
    }

    OmfPedataRecord::OmfPedataRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Pedata, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Pedata );
        _frameNumber = reader.ReadUInt16( );
        _offset      = reader.ReadUInt8( );
        _data        = reader.ReadRemainingBytes( );
    }

    void OmfPedataRecord::SetFrameNumber( std::uint16_t const frame ) noexcept {
        if ( _frameNumber != frame ) {
            _frameNumber = frame;
            MarkDirty( );
        }
    }

    void OmfPedataRecord::SetOffset( std::uint8_t const offset ) noexcept {
        if ( _offset != offset ) {
            _offset = offset;
            MarkDirty( );
        }
    }

    void OmfPedataRecord::SetData( std::vector<std::byte> const data ) {
        _data = std::move( data );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfPedataRecord::Clone( ) const {
        return std::make_unique<OmfPedataRecord>( *this );
    }

    std::vector<std::byte> OmfPedataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt16( _frameNumber );
        writer.WriteUInt8( _offset );
        writer.WriteBytes( _data );
        return writer.TakeBuffer( );
    }

    // PIDATA (0x86)
    OmfPidataRecord::OmfPidataRecord( ):
        OmfRecord { RecordType::Pidata }
    {
        /*empty*/
    }

    OmfPidataRecord::OmfPidataRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Pidata, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Pidata );
        _frameNumber = reader.ReadUInt16( );
        _offset      = reader.ReadUInt8( );
        while ( !reader.IsAtEnd( ) ) {
            _blocks.push_back( reader.ReadIteratedDataBlock( false ) );
        }
    }

    void OmfPidataRecord::SetFrameNumber( std::uint16_t const frame ) noexcept {
        if ( _frameNumber != frame ) {
            _frameNumber = frame;
            MarkDirty( );
        }
    }

    void OmfPidataRecord::SetOffset( std::uint8_t const offset ) noexcept {
        if ( _offset != offset ) {
            _offset = offset;
            MarkDirty( );
        }
    }

    void OmfPidataRecord::SetBlocks( std::vector<IteratedDataBlock> const blocks ) {
        _blocks = std::move( blocks );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfPidataRecord::Clone( ) const {
        return std::make_unique<OmfPidataRecord>( *this );
    }

    std::vector<std::byte> OmfPidataRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt16( _frameNumber );
        writer.WriteUInt8( _offset );
        for ( auto const& block : _blocks ) {
            writer.WriteIteratedDataBlock( block, false );
        }
        return writer.TakeBuffer( );
    }

    //=========================================================================
    // 25. Library Records (Intel OMF 0xA4..0xAA and MS-DOS .LIB 0xF0..0xF1)
    //=========================================================================

    OmfLibhedRecord::OmfLibhedRecord( ):
        OmfRecord { RecordType::Libhed }
    {
        /*empty*/
    }

    OmfLibhedRecord::OmfLibhedRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Libhed, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Libhed );
        _moduleCount           = reader.ReadUInt32( );
        _dictionaryBlockNumber = reader.ReadUInt16( );
        _dictionaryByteOffset  = reader.ReadUInt16( );
        if ( !reader.IsAtEnd( ) ) {
            _flags = reader.ReadUInt8( );
        }
    }

    void OmfLibhedRecord::SetModuleCount( std::uint32_t const count ) noexcept {
        if ( _moduleCount != count ) {
            _moduleCount = count;
            MarkDirty( );
        }
    }

    void OmfLibhedRecord::SetDictionaryLocation( std::uint16_t const block, std::uint16_t const byteOffset ) noexcept {
        _dictionaryBlockNumber = block;
        _dictionaryByteOffset  = byteOffset;
        MarkDirty( );
    }

    void OmfLibhedRecord::SetFlags( std::uint8_t const flags ) noexcept {
        if ( _flags != flags ) {
            _flags = flags;
            MarkDirty( );
        }
    }

    std::unique_ptr<OmfRecord> OmfLibhedRecord::Clone( ) const {
        return std::make_unique<OmfLibhedRecord>( *this );
    }

    std::vector<std::byte> OmfLibhedRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt32( _moduleCount );
        writer.WriteUInt16( _dictionaryBlockNumber );
        writer.WriteUInt16( _dictionaryByteOffset );
        writer.WriteUInt8( _flags );
        return writer.TakeBuffer( );
    }

    // LIBNAM (0xA6)
    OmfLibnamRecord::OmfLibnamRecord( ):
        OmfRecord { RecordType::Libnam }
    {
        /*empty*/
    }

    OmfLibnamRecord::OmfLibnamRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Libnam, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Libnam );
        while ( !reader.IsAtEnd( ) ) {
            _moduleNames.push_back( reader.ReadString( ) );
        }
    }

    void OmfLibnamRecord::SetModuleNames( std::vector<std::string> const names ) {
        _moduleNames = std::move( names );
        MarkDirty( );
    }

    void OmfLibnamRecord::AddModuleName( std::string const name ) {
        _moduleNames.push_back( std::move( name ) );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfLibnamRecord::Clone( ) const {
        return std::make_unique<OmfLibnamRecord>( *this );
    }

    std::vector<std::byte> OmfLibnamRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& name : _moduleNames ) {
            writer.WriteString( name );
        }
        return writer.TakeBuffer( );
    }

    // LIBLOC (0xA8)
    OmfLiblocRecord::OmfLiblocRecord( ):
        OmfRecord { RecordType::Libloc }
    {
        /*empty*/
    }

    OmfLiblocRecord::OmfLiblocRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Libloc, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader reader( rawPayload, RecordType::Libloc );
        while ( !reader.IsAtEnd( ) ) {
            ModuleLocation loc { };
            loc.blockNumber = reader.ReadUInt16( );
            loc.byteOffset  = reader.ReadUInt16( );
            _locations.push_back( loc );
        }
    }

    void OmfLiblocRecord::SetLocations( std::vector<ModuleLocation> const locations ) {
        _locations = std::move( locations );
        MarkDirty( );
    }

    void OmfLiblocRecord::AddLocation( ModuleLocation const location ) {
        _locations.push_back( location );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfLiblocRecord::Clone( ) const {
        return std::make_unique<OmfLiblocRecord>( *this );
    }

    std::vector<std::byte> OmfLiblocRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& loc : _locations ) {
            writer.WriteUInt16( loc.blockNumber );
            writer.WriteUInt16( loc.byteOffset );
        }
        return writer.TakeBuffer( );
    }

    // LIBDIC (0xAA)
    OmfLibdicRecord::OmfLibdicRecord( ):
        OmfRecord { RecordType::Libdic }
    {
        /*empty*/
    }

    OmfLibdicRecord::OmfLibdicRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::Libdic, rawPayload, originalChecksum, hadValidChecksum }
    {
        OmfBinaryReader          reader( rawPayload, RecordType::Libdic );
        std::vector<std::string> currentGroup;
        while ( !reader.IsAtEnd( ) ) {
            std::string name { reader.ReadString( ) };
            if ( name.empty( ) ) {
                // Empty string (0x00 byte) terminates the current module's group in LIBDIC
                _modulePublicGroups.push_back( std::move( currentGroup ) );
                currentGroup.clear( );
            } else {
                currentGroup.push_back( std::move( name ) );
            }
        }
        if ( !currentGroup.empty( ) ) {
            _modulePublicGroups.push_back( std::move( currentGroup ) );
        }
    }

    void OmfLibdicRecord::SetModulePublicGroups( std::vector<std::vector<std::string>> const groups ) {
        _modulePublicGroups = std::move( groups );
        MarkDirty( );
    }

    std::size_t OmfLibdicRecord::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t count { };
        for ( auto& group : _modulePublicGroups ) {
            for ( auto& name : group ) {
                if ( name == oldName ) {
                    name = std::string( newName );
                    ++count;
                }
            }
        }
        if ( count > 0 ) {
            MarkDirty( );
        }
        return count;
    }

    std::unique_ptr<OmfRecord> OmfLibdicRecord::Clone( ) const {
        return std::make_unique<OmfLibdicRecord>( *this );
    }

    std::vector<std::byte> OmfLibdicRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        for ( auto const& group : _modulePublicGroups ) {
            for ( auto const& name : group ) {
                writer.WriteString( name );
            }
            writer.WriteUInt8( 0 ); // 0x00 group terminator
        }
        return writer.TakeBuffer( );
    }

    // MsLibHeader (0xF0)
    OmfMsLibHeaderRecord::OmfMsLibHeaderRecord( ):
        OmfRecord     { RecordType::MsLibHeader          },
        _paddingBytes ( 5u, std::byte { }                )
    {
        /*empty*/
    }

    OmfMsLibHeaderRecord::OmfMsLibHeaderRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord { RecordType::MsLibHeader, rawPayload, originalChecksum, hadValidChecksum }
    {
        // Record length = rawPayload.size( ) + 1; pageSize = recordLength + 3 = rawPayload.size( ) + 4
        _pageSize = static_cast<std::uint16_t>( rawPayload.size( ) + 4u );
        OmfBinaryReader reader( rawPayload, RecordType::MsLibHeader );
        _dictionaryFileOffset = reader.ReadUInt32( );
        _dictionaryBlockCount = reader.ReadUInt16( );
        if ( !reader.IsAtEnd( ) ) {
            _flags = reader.ReadUInt8( );
        }
        _paddingBytes = reader.ReadRemainingBytes( );
    }

    void OmfMsLibHeaderRecord::SetPageSize( std::uint16_t const pageSize ) {
        if ( ( pageSize < 16u ) || ( ( pageSize & ( pageSize - 1u ) ) != 0 ) ) {
            throw OmfException( "MS .LIB page size must be a power of 2 >= 16" );
        }
        _pageSize = pageSize;
        std::size_t const requiredPadding { static_cast<std::size_t>( pageSize ) - 11u };
        _paddingBytes.resize( requiredPadding, std::byte { } );
        MarkDirty( );
    }

    void OmfMsLibHeaderRecord::SetDictionaryFileOffset( std::uint32_t const offset ) noexcept {
        if ( _dictionaryFileOffset != offset ) {
            _dictionaryFileOffset = offset;
            MarkDirty( );
        }
    }

    void OmfMsLibHeaderRecord::SetDictionaryBlockCount( std::uint16_t const count ) noexcept {
        if ( _dictionaryBlockCount != count ) {
            _dictionaryBlockCount = count;
            MarkDirty( );
        }
    }

    void OmfMsLibHeaderRecord::SetFlags( std::uint8_t const flags ) noexcept {
        if ( _flags != flags ) {
            _flags = flags;
            MarkDirty( );
        }
    }

    void OmfMsLibHeaderRecord::SetPaddingBytes( std::vector<std::byte> const padding ) {
        _paddingBytes = std::move( padding );
        _pageSize     = static_cast<std::uint16_t>( _paddingBytes.size( ) + 11u );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfMsLibHeaderRecord::Clone( ) const {
        return std::make_unique<OmfMsLibHeaderRecord>( *this );
    }

    std::vector<std::byte> OmfMsLibHeaderRecord::SerializePayload( ) const {
        OmfBinaryWriter writer;
        writer.WriteUInt32( _dictionaryFileOffset );
        writer.WriteUInt16( _dictionaryBlockCount );
        writer.WriteUInt8( _flags );
        writer.WriteBytes( _paddingBytes );
        return writer.TakeBuffer( );
    }

    // MsLibEnd (0xF1)
    OmfMsLibEndRecord::OmfMsLibEndRecord( std::vector<std::byte> const padding ):
        OmfRecord     { RecordType::MsLibEnd },
        _paddingBytes { std::move( padding ) }
    {
        /*empty*/
    }

    OmfMsLibEndRecord::OmfMsLibEndRecord( std::span<std::byte const> const rawPayload, std::uint8_t const originalChecksum, bool const hadValidChecksum ):
        OmfRecord     { RecordType::MsLibEnd, rawPayload, originalChecksum, hadValidChecksum },
        _paddingBytes { rawPayload.begin( ), rawPayload.end( )                               }
    {
        /*empty*/
    }

    void OmfMsLibEndRecord::SetPaddingBytes( std::vector<std::byte> const padding ) {
        _paddingBytes = std::move( padding );
        MarkDirty( );
    }

    std::unique_ptr<OmfRecord> OmfMsLibEndRecord::Clone( ) const {
        return std::make_unique<OmfMsLibEndRecord>( *this );
    }

    std::vector<std::byte> OmfMsLibEndRecord::SerializePayload( ) const {
        return _paddingBytes;
    }

    //=========================================================================
    // OmfModule implementation
    //=========================================================================

    bool OmfModule::IsDirty( ) const noexcept {
        if ( _isStructurallyDirty ) {
            return true;
        }
        return std::ranges::any_of(
            _records,
            []( std::unique_ptr<OmfRecord> const& rec ) noexcept { return rec->IsDirty( ); }
        );
    }

    void OmfModule::AddRecord( std::unique_ptr<OmfRecord> record ) {
        if ( !record ) {
            throw OmfException( "OmfModule::AddRecord received null record" );
        }
        _records.push_back( std::move( record ) );
        _isStructurallyDirty = true;
    }

    void OmfModule::InsertRecord( std::size_t const index, std::unique_ptr<OmfRecord> record ) {
        if ( !record ) {
            throw OmfException( "OmfModule::InsertRecord received null record" );
        }
        if ( index > _records.size( ) ) {
            throw OmfException( "OmfModule::InsertRecord index out of range" );
        }
        _records.insert( _records.begin( ) + static_cast<std::ptrdiff_t>( index ), std::move( record ) );
        _isStructurallyDirty = true;
    }

    void OmfModule::RemoveRecord( std::size_t const index ) {
        if ( index >= _records.size( ) ) {
            throw OmfException( "OmfModule::RemoveRecord index out of range" );
        }
        _records.erase( _records.begin( ) + static_cast<std::ptrdiff_t>( index ) );
        _isStructurallyDirty = true;
    }

    std::unique_ptr<OmfRecord> OmfModule::TakeRecord( std::size_t const index ) {
        if ( index >= _records.size( ) ) {
            throw OmfException( "OmfModule::TakeRecord index out of range" );
        }
        std::unique_ptr<OmfRecord> taken { std::move( _records[index] ) };
        _records.erase( _records.begin( ) + static_cast<std::ptrdiff_t>( index ) );
        _isStructurallyDirty = true;
        return taken;
    }

    std::unique_ptr<OmfRecord> OmfModule::ReplaceRecord( std::size_t const index, std::unique_ptr<OmfRecord> record ) {
        if ( !record ) {
            throw OmfException( "OmfModule::ReplaceRecord received null record" );
        }
        if ( index >= _records.size( ) ) {
            throw OmfException( "OmfModule::ReplaceRecord index out of range" );
        }
        std::unique_ptr<OmfRecord> previous { std::move( _records[index] ) };
        _records[index]      = std::move( record );
        _isStructurallyDirty = true;
        return previous;
    }

    void OmfModule::MoveRecord( std::size_t const fromIndex, std::size_t const toIndex ) {
        if ( ( fromIndex >= _records.size( ) ) || ( toIndex >= _records.size( ) ) ) {
            throw OmfException( "OmfModule::MoveRecord index out of range" );
        }
        if ( fromIndex == toIndex ) {
            return;
        }
        if ( fromIndex < toIndex ) {
            std::rotate(
                _records.begin( ) + static_cast<std::ptrdiff_t>( fromIndex      ),
                _records.begin( ) + static_cast<std::ptrdiff_t>( fromIndex + 1u ),
                _records.begin( ) + static_cast<std::ptrdiff_t>( toIndex   + 1u )
            );
        } else {
            std::rotate(
                _records.begin( ) + static_cast<std::ptrdiff_t>( toIndex        ),
                _records.begin( ) + static_cast<std::ptrdiff_t>( fromIndex      ),
                _records.begin( ) + static_cast<std::ptrdiff_t>( fromIndex + 1u )
            );
        }
        _isStructurallyDirty = true;
    }

    OmfModule OmfModule::Clone( ) const {
        OmfModule copy;
        copy._records.reserve( _records.size( ) );
        for ( auto const& rec : _records ) {
            copy._records.push_back( rec->Clone( ) );
        }
        copy._trailingLibraryPadding = _trailingLibraryPadding;
        copy._isStructurallyDirty    = _isStructurallyDirty;
        return copy;
    }

    std::optional<std::string_view> OmfModule::GetModuleName( ) const noexcept {
        for ( auto const& rec : _records ) {
            if ( auto const* hdr { rec->As<OmfHeaderRecord>( ) }; hdr ) {
                return hdr->GetModuleName( );
            }
            if ( auto const* rhdr { rec->As<OmfRheadrRecord>( ) }; rhdr ) {
                return rhdr->GetModuleName( );
            }
        }
        return std::nullopt;
    }

    std::vector<std::byte> OmfModule::SerializeToMemory( OmfSaveOptions const& options ) const {
        std::vector<std::byte> output;
        for ( auto const& rec : _records ) {
            std::vector<std::byte> const bytes { rec->SerializeRecord( options.checksumPolicy ) };
            output.insert( output.end( ), bytes.begin( ), bytes.end( ) );
        }
        return output;
    }

    void OmfModule::SaveToStream( std::ostream& outputStream, OmfSaveOptions const& options ) const {
        std::vector<std::byte> const bytes { SerializeToMemory( options ) };
        if ( !bytes.empty( ) ) {
            outputStream.write(
                reinterpret_cast<char const*>( bytes.data( ) ),
                static_cast<std::streamsize>( bytes.size( ) )
            );
        }
    }

    void OmfModule::SaveToFile( std::filesystem::path const& filePath, OmfSaveOptions const& options ) const {
        std::ofstream file( filePath, std::ios::binary | std::ios::trunc );
        if ( !file ) {
            throw OmfException( "Failed to open output .obj file: " + PathToDisplayString( filePath ) );
        }
        SaveToStream( file, options );
        file.flush( );
        if ( !file ) {
            throw OmfException( "Failed to write output .obj file: " + PathToDisplayString( filePath ) );
        }
    }

    void OmfModule::SetTrailingLibraryPadding( std::vector<std::byte> const padding ) {
        _trailingLibraryPadding = std::move( padding );
        _isStructurallyDirty    = true;
    }

    std::optional<std::string_view> OmfModule::ResolveName( NameIndex const index ) const noexcept {
        if ( !index.IsValid( ) ) {
            return std::nullopt;
        }
        std::size_t currentOneBased { 1 };
        for ( OmfLnamesRecord const* lnames : GetRecordsOfType<OmfLnamesRecord>( ) ) {
            auto const& names { lnames->GetNames( ) };
            if ( ( index.value >= currentOneBased ) &&
                 ( index.value < ( currentOneBased + names.size( ) ) ) ) {
                return names[index.value - currentOneBased];
            }
            currentOneBased += names.size( );
        }
        return std::nullopt;
    }

    std::size_t OmfModule::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t totalRenamed { };

        // 1. Rename direct symbol strings in PUBDEF/LPUBDEF, EXTDEF/LEXTDEF,
        //    COMDEF/LCOMDEF, LOCSYM, DEBSYM, ALIAS, and LIBDIC
        for ( auto& recPtr : _records ) {
            if ( auto* pub { recPtr->As<OmfPubdefRecord>( ) }; pub ) {
                totalRenamed += pub->RenameSymbol( oldName, newName );
            } else if ( auto* ext { recPtr->As<OmfExtdefRecord>( ) }; ext ) {
                totalRenamed += ext->RenameSymbol( oldName, newName );
            } else if ( auto* com { recPtr->As<OmfComdefRecord>( ) }; com ) {
                totalRenamed += com->RenameSymbol( oldName, newName );
            } else if ( auto* loc { recPtr->As<OmfLocsymRecord>( ) }; loc ) {
                totalRenamed += loc->RenameSymbol( oldName, newName );
            } else if ( auto* deb { recPtr->As<OmfDebsymRecord>( ) }; deb ) {
                totalRenamed += deb->RenameSymbol( oldName, newName );
            } else if ( auto* alias { recPtr->As<OmfAliasRecord>( ) }; alias ) {
                totalRenamed += alias->RenameSymbol( oldName, newName );
            } else if ( auto* dic { recPtr->As<OmfLibdicRecord>( ) }; dic ) {
                totalRenamed += dic->RenameSymbol( oldName, newName );
            }
        }

        // 2. Collect LNAMES indices referenced by COMDAT, CEXTDEF, LINSYM, and NBKPAT
        //    vs. structural LNAMES indices used for Segment, Class, Overlay, and Group names
        std::unordered_set<std::uint16_t> symbolNameIndices;
        std::unordered_set<std::uint16_t> structuralNameIndices;

        for ( auto const& recPtr : _records ) {
            if ( auto const* comdat { recPtr->As<OmfComdatRecord>( ) }; comdat ) {
                if ( comdat->GetPublicNameIndex( ).IsValid( ) ) {
                    symbolNameIndices.insert( comdat->GetPublicNameIndex( ).value );
                }
            } else if ( auto const* cext { recPtr->As<OmfCextdefRecord>( ) }; cext ) {
                for ( auto const& ext : cext->GetExternals( ) ) {
                    if ( ext.logicalNameIndex.IsValid( ) ) {
                        symbolNameIndices.insert( ext.logicalNameIndex.value );
                    }
                }
            } else if ( auto const* linsym { recPtr->As<OmfLinsymRecord>( ) }; linsym ) {
                if ( linsym->GetSymbolNameIndex( ).IsValid( ) ) {
                    symbolNameIndices.insert( linsym->GetSymbolNameIndex( ).value );
                }
            } else if ( auto const* nbkpat { recPtr->As<OmfNbkpatRecord>( ) }; nbkpat ) {
                if ( nbkpat->GetPublicNameIndex( ).IsValid( ) ) {
                    symbolNameIndices.insert( nbkpat->GetPublicNameIndex( ).value );
                }
            } else if ( auto const* seg { recPtr->As<OmfSegdefRecord>( ) }; seg ) {
                if ( seg->GetSegmentNameIndex( ).IsValid( ) ) {
                    structuralNameIndices.insert( seg->GetSegmentNameIndex( ).value );
                }
                if ( seg->GetClassNameIndex( ).IsValid( ) ) {
                    structuralNameIndices.insert( seg->GetClassNameIndex( ).value );
                }
                if ( seg->GetOverlayNameIndex( ).IsValid( ) ) {
                    structuralNameIndices.insert( seg->GetOverlayNameIndex( ).value );
                }
            } else if ( auto const* grp { recPtr->As<OmfGrpdefRecord>( ) }; grp ) {
                if ( grp->GetGroupNameIndex( ).IsValid( ) ) {
                    structuralNameIndices.insert( grp->GetGroupNameIndex( ).value );
                }
            }
        }

        // 3. Update LNAMES/LLNAMES entries referenced by COMDAT symbols without
        //    touching segment/class/group names
        std::uint16_t currentOneBased { 1 };
        for ( OmfLnamesRecord* lnames : GetRecordsOfType<OmfLnamesRecord>( ) ) {
            auto const& names { lnames->GetNames( ) };
            for ( std::size_t i { }, limit { names.size( ) }; i < limit; ++i, ++currentOneBased ) {
                if ( ( names[i] == oldName ) && symbolNameIndices.contains( currentOneBased ) && !structuralNameIndices.contains( currentOneBased ) ) {
                    lnames->SetName( i, std::string( newName ) );
                    ++totalRenamed;
                }
            }
        }

        return totalRenamed;
    }

    //=========================================================================
    // OmfFile implementation
    //=========================================================================

    std::unique_ptr<OmfRecord> OmfFile::_ParseSingleRecord(
        RecordType const                 type,
        std::span<std::byte const> const rawPayload,
        std::uint8_t const               originalChecksum,
        bool const                       hadValidChecksum,
        std::size_t const                fileOffset
    ) {
        try {
            switch ( type ) {
                case RecordType::Theadr:
                case RecordType::Lheadr:
                    return std::make_unique<OmfHeaderRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Coment:
                    return std::make_unique<OmfComentRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Modend:
                case RecordType::Modend32:
                    return std::make_unique<OmfModendRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Extdef:
                case RecordType::Lextdef:
                case RecordType::Lextdef32:
                    return std::make_unique<OmfExtdefRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Cextdef:
                    return std::make_unique<OmfCextdefRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Typdef:
                    return std::make_unique<OmfTypdefRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Pubdef:
                case RecordType::Pubdef32:
                case RecordType::Lpubdef:
                case RecordType::Lpubdef32:
                    return std::make_unique<OmfPubdefRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Locsym:
                case RecordType::Locsym32:
                    return std::make_unique<OmfLocsymRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Linnum:
                case RecordType::Linnum32:
                    return std::make_unique<OmfLinnumRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Linsym:
                case RecordType::Linsym32:
                    return std::make_unique<OmfLinsymRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Lnames:
                case RecordType::Llnames:
                    return std::make_unique<OmfLnamesRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Segdef:
                case RecordType::Segdef32:
                    return std::make_unique<OmfSegdefRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Grpdef:
                    return std::make_unique<OmfGrpdefRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Fixupp:
                case RecordType::Fixupp32:
                    return std::make_unique<OmfFixuppRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Ledata:
                case RecordType::Ledata32:
                    return std::make_unique<OmfLedataRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Lidata:
                case RecordType::Lidata32:
                    return std::make_unique<OmfLidataRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Comdef:
                case RecordType::Lcomdef:
                    return std::make_unique<OmfComdefRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Bakpat:
                case RecordType::Bakpat32:
                    return std::make_unique<OmfBakpatRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Nbkpat:
                case RecordType::Nbkpat32:
                    return std::make_unique<OmfNbkpatRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Comdat:
                case RecordType::Comdat32:
                    return std::make_unique<OmfComdatRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Alias:
                    return std::make_unique<OmfAliasRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Vernum:
                    return std::make_unique<OmfVernumRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Vendext:
                    return std::make_unique<OmfVendextRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Rheadr:
                    return std::make_unique<OmfRheadrRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Regint:
                    return std::make_unique<OmfRegintRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Redata:
                    return std::make_unique<OmfRedataRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Ridata:
                    return std::make_unique<OmfRidataRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Ovldef:
                    return std::make_unique<OmfOvldefRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Endrec:
                    return std::make_unique<OmfEndrecRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Blkdef:
                case RecordType::Blkdef32:
                    return std::make_unique<OmfBlkdefRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Blkend:
                case RecordType::Blkend32:
                    return std::make_unique<OmfBlkendRecord>( type, rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Debsym:
                    return std::make_unique<OmfDebsymRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Pedata:
                    return std::make_unique<OmfPedataRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Pidata:
                    return std::make_unique<OmfPidataRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Libhed:
                    return std::make_unique<OmfLibhedRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Libnam:
                    return std::make_unique<OmfLibnamRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Libloc:
                    return std::make_unique<OmfLiblocRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::Libdic:
                    return std::make_unique<OmfLibdicRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::MsLibHeader:
                    return std::make_unique<OmfMsLibHeaderRecord>( rawPayload, originalChecksum, hadValidChecksum );

                case RecordType::MsLibEnd:
                    return std::make_unique<OmfMsLibEndRecord>( rawPayload, originalChecksum, hadValidChecksum );

                default:
                    return std::make_unique<OmfUnknownRecord>( type, rawPayload, originalChecksum, hadValidChecksum );
            }
        } catch ( OmfParseException const& ) {
            throw;
        } catch ( std::exception const& ex ) {
            throw OmfParseException( ex.what( ), fileOffset, type );
        }
    }

    namespace {

        //=====================================================================
        // MS-DOS .LIB 512-byte hashed dictionary helpers (TIS OMF v1.1 App. 2)
        //=====================================================================

        constexpr std::size_t  kMsLibDictBlockSize   { 512u };
        constexpr std::size_t  kMsLibDictBucketCount {  37u };
        constexpr std::uint8_t kMsLibDictFreeStart   {  19u }; // Byte offset 38 (word offset 19)
        constexpr std::uint8_t kMsLibDictFullMarker  { 0xFFu };

        struct MsLibHash {
            std::uint16_t blockIndex  { };
            std::uint16_t blockDelta  { };
            std::uint16_t bucketIndex { };
            std::uint16_t bucketDelta { };
        };

        MsLibHash ComputeMsLibHash( std::string_view const name, std::uint16_t const blockCount ) noexcept {
            std::size_t const len { name.size( ) };
            if ( ( len == 0u ) || ( blockCount == 0u ) ) {
                return { };
            }

            constexpr std::uint16_t kBlankMask { 0x20u };
            std::uint16_t blockX  { static_cast<std::uint16_t>( len | kBlankMask ) };
            std::uint16_t bucketD { blockX };
            std::uint16_t blockD  { };
            std::uint16_t bucketX { };

            std::size_t frontIdx  { };
            std::size_t backIdx   { len };
            std::size_t remaining { len };

            while ( true ) {
                std::uint16_t const cBack { static_cast<std::uint16_t>( static_cast<unsigned char>( name[--backIdx] ) | kBlankMask ) };
                bucketX = static_cast<std::uint16_t>( std::rotr( bucketX, 2 ) ^ cBack );
                blockD  = static_cast<std::uint16_t>( std::rotl( blockD,  2 ) ^ cBack );

                if ( --remaining == 0u ) {
                    break;
                }

                std::uint16_t const cFront { static_cast<std::uint16_t>( static_cast<unsigned char>( name[frontIdx++] ) | kBlankMask ) };
                blockX  = static_cast<std::uint16_t>( std::rotl( blockX,  2 ) ^ cFront );
                bucketD = static_cast<std::uint16_t>( std::rotr( bucketD, 2 ) ^ cFront );
            }

            return MsLibHash {
                static_cast<std::uint16_t>( blockX % blockCount ),
                std::max<std::uint16_t>( static_cast<std::uint16_t>( blockD % blockCount ), 1u ),
                static_cast<std::uint16_t>( bucketX % kMsLibDictBucketCount ),
                std::max<std::uint16_t>( static_cast<std::uint16_t>( bucketD % kMsLibDictBucketCount ), 1u )
            };
        }

        constexpr char ToUpperAsciiChar( char const ch ) noexcept {
            return ( ( ch >= 'a' ) && ( ch <= 'z' ) )
                ? static_cast<char>( ch - ( 'a' - 'A' ) )
                : ch;
        }

        std::string ToUpperAsciiString( std::string_view const sv ) {
            std::string out;
            out.reserve( sv.size( ) );
            for ( char const ch : sv ) {
                out.push_back( ToUpperAsciiChar( ch ) );
            }
            return out;
        }

        bool EqualsMsLibSymbol( std::string_view const lhs, std::string_view const rhs, bool const caseSensitive ) noexcept {
            if ( lhs.size( ) != rhs.size( ) ) {
                return false;
            }
            if ( caseSensitive ) {
                return lhs == rhs;
            }
            for ( std::size_t i { }, limit { lhs.size( ) }; i < limit; ++i ) {
                if ( ToUpperAsciiChar( lhs[i] ) != ToUpperAsciiChar( rhs[i] ) ) {
                    return false;
                }
            }
            return true;
        }

        bool IsPrimeBlockCount( std::uint32_t const n ) noexcept {
            if ( n <= 1u ) {
                return n == 1u;
            }
            if ( ( n == 2u ) || ( n == 3u ) ) {
                return true;
            }
            if ( ( ( n % 2u ) == 0u ) || ( ( n % 3u ) == 0u ) ) {
                return false;
            }
            for ( std::uint32_t d { 5u }; ( d * d ) <= n; d += 6u ) {
                if ( ( ( n % d ) == 0u ) || ( ( n % ( d + 2u ) ) == 0u ) ) {
                    return false;
                }
            }
            return true;
        }

        std::uint16_t NextPrimeBlockCount( std::uint32_t candidate ) {
            if ( candidate == 0u ) {
                candidate = 1u;
            }
            while ( candidate <= 65535u ) {
                if ( IsPrimeBlockCount( candidate ) ) {
                    return static_cast<std::uint16_t>( candidate );
                }
                ++candidate;
            }
            throw OmfException( "MS .LIB hashed dictionary exceeds maximum 65535 block limit" );
        }

        void CollectModuleExportedSymbols(
            OmfModule const&                   module,
            std::uint16_t const                modulePageNumber,
            bool const                         caseSensitive,
            std::unordered_set<std::string>&   seenKeys,
            std::vector<MsLibDictionaryEntry>& outEntries
        ) {
            auto addSymbol = [&]( std::string_view const rawName ) {
                if ( rawName.empty( ) || ( rawName.size( ) > 255u ) ) {
                    return;
                }
                std::string const key { caseSensitive ? std::string { rawName } : ToUpperAsciiString( rawName ) };
                if ( seenKeys.insert( key ).second ) {
                    outEntries.push_back( MsLibDictionaryEntry { key, modulePageNumber } );
                }
            };

            for ( auto const& rec : module.GetRecords( ) ) {
                if ( auto const* pubdef { rec->As<OmfPubdefRecord>( ) }; pubdef && !pubdef->IsLocal( ) ) {
                    for ( auto const& sym : pubdef->GetSymbols( ) ) {
                        addSymbol( sym.name );
                    }
                } else if ( auto const* comdef { rec->As<OmfComdefRecord>( ) }; comdef && !comdef->IsLocal( ) ) {
                    for ( auto const& sym : comdef->GetSymbols( ) ) {
                        addSymbol( sym.name );
                    }
                } else if ( auto const* comdat { rec->As<OmfComdatRecord>( ) }; comdat && !comdat->IsLocalSymbol( ) && !comdat->IsContinuation( ) ) {
                    if ( auto const resolved { module.ResolveName( comdat->GetPublicNameIndex( ) ) }; resolved.has_value( ) ) {
                        addSymbol( *resolved );
                    }
                } else if ( auto const* alias { rec->As<OmfAliasRecord>( ) }; alias ) {
                    for ( auto const& entry : alias->GetAliases( ) ) {
                        addSymbol( entry.aliasName );
                    }
                }
            }
        }

        std::vector<std::byte> BuildMsLibHashedDictionary(
            std::vector<MsLibDictionaryEntry> const& entries,
            std::uint16_t&                           outBlockCount
        ) {
            std::size_t totalEntryBytes { };
            for ( auto const& entry : entries ) {
                std::size_t const rawSize { 1u + entry.symbol.size( ) + 2u };
                totalEntryBytes += ( rawSize + 1u ) & ~std::size_t { 1u };
            }

            std::uint32_t const byBytes   { static_cast<std::uint32_t>( ( totalEntryBytes / 360u ) + 1u ) };
            std::uint32_t const byBuckets { static_cast<std::uint32_t>( ( entries.size( ) /  26u ) + 1u ) };
            std::uint16_t       numBlocks { NextPrimeBlockCount( std::max( byBytes, byBuckets ) )         };

            while ( true ) {
                std::vector<std::byte> dict( static_cast<std::size_t>( numBlocks ) * kMsLibDictBlockSize, std::byte { } );
                for ( std::uint16_t b { }; b < numBlocks; ++b ) {
                    dict[( static_cast<std::size_t>( b ) * kMsLibDictBlockSize ) + kMsLibDictBucketCount] =
                        static_cast<std::byte>( kMsLibDictFreeStart );
                }

                bool allInserted { true };

                for ( auto const& entry : entries ) {
                    std::size_t const nameLen     { entry.symbol.size( )                          };
                    std::size_t const rawSize     { 1u + nameLen + 2u                             };
                    std::size_t const alignedSize { ( rawSize + 1u ) & ~std::size_t { 1u }        };
                    MsLibHash const   h           { ComputeMsLibHash( entry.symbol, numBlocks )   };

                    bool          inserted { false       };
                    std::uint16_t blockIdx { h.blockIndex };

                    for ( std::uint16_t bStep { }; bStep < numBlocks; ++bStep ) {
                        std::byte* const block { dict.data( ) + ( static_cast<std::size_t>( blockIdx ) * kMsLibDictBlockSize ) };
                        std::uint16_t    bucket { h.bucketIndex };

                        for ( std::size_t kStep { }; kStep < kMsLibDictBucketCount; ++kStep ) {
                            if ( static_cast<std::uint8_t>( block[bucket] ) == 0u ) {
                                std::uint8_t const freeWord { static_cast<std::uint8_t>( block[kMsLibDictBucketCount] ) };
                                if ( freeWord != kMsLibDictFullMarker ) {
                                    std::size_t const freeByte { static_cast<std::size_t>( freeWord ) * 2u };
                                    if ( ( freeByte >= 38u ) && ( ( freeByte + alignedSize ) <= kMsLibDictBlockSize ) ) {
                                        block[freeByte] = static_cast<std::byte>( nameLen );
                                        std::memcpy( block + freeByte + 1u, entry.symbol.data( ), nameLen );
                                        block[freeByte + 1u + nameLen] = static_cast<std::byte>(   entry.modulePageNumber        & 0xFFu );
                                        block[freeByte + 2u + nameLen] = static_cast<std::byte>( ( entry.modulePageNumber >> 8 ) & 0xFFu );
                                        if ( alignedSize > rawSize ) {
                                            block[freeByte + 3u + nameLen] = std::byte { };
                                        }

                                        block[bucket] = static_cast<std::byte>( freeByte / 2u );
                                        std::size_t const newFreeByte { freeByte + alignedSize };
                                        block[kMsLibDictBucketCount] = static_cast<std::byte>(
                                            ( newFreeByte >= ( kMsLibDictBlockSize - 2u ) )
                                                ? kMsLibDictFullMarker
                                                : static_cast<std::uint8_t>( newFreeByte / 2u )
                                        );
                                        inserted = true;
                                        break;
                                    }
                                }
                                // No space left in this block: mark overflow and probe next block
                                block[kMsLibDictBucketCount] = static_cast<std::byte>( kMsLibDictFullMarker );
                                break;
                            }
                            bucket = static_cast<std::uint16_t>( ( bucket + h.bucketDelta ) % kMsLibDictBucketCount );
                        }

                        if ( inserted ) {
                            break;
                        }

                        // Either all 37 buckets were full or byte space ran out -> ensure overflow marker is set
                        block[kMsLibDictBucketCount] = static_cast<std::byte>( kMsLibDictFullMarker );
                        blockIdx = static_cast<std::uint16_t>( ( blockIdx + h.blockDelta ) % numBlocks );
                    }

                    if ( !inserted ) {
                        allInserted = false;
                        break;
                    }
                }

                if ( allInserted ) {
                    outBlockCount = numBlocks;
                    return dict;
                }

                numBlocks = NextPrimeBlockCount( static_cast<std::uint32_t>( numBlocks ) + 1u );
            }
        }

        struct MsLibComputedLayout {
            std::uint16_t                       pageSize              { 16u };
            std::uint32_t                       dictionaryFileOffset  {     };
            std::uint16_t                       dictionaryBlockCount  {     };
            std::uint8_t                        flags                 {     };
            std::vector<std::vector<std::byte>> moduleSerializedBytes;
            std::vector<std::size_t>            modulePadSizes;
            std::size_t                         msLibEndPayloadSize   {     };
            std::vector<std::byte>              dictionaryBytes;
        };

        MsLibComputedLayout ComputeMsLibLayout(
            OmfMsLibHeaderRecord const* const header,
            std::vector<OmfModule> const&     modules,
            ChecksumPolicy const              checksumPolicy
        ) {
            MsLibComputedLayout layout;
            layout.flags = header ? header->GetFlags( ) : 0x01u;

            std::uint16_t pageSize { header ? header->GetPageSize( ) : 16u };
            if ( ( pageSize < 16u ) || ( ( pageSize & ( pageSize - 1u ) ) != 0u ) ) {
                pageSize = 16u;
            }

            layout.moduleSerializedBytes.reserve( modules.size( ) );
            OmfSaveOptions const modOpts { checksumPolicy, false };
            for ( OmfModule const& module : modules ) {
                layout.moduleSerializedBytes.push_back( module.SerializeToMemory( modOpts ) );
            }

            std::vector<std::uint16_t> modulePageNumbers( modules.size( ), 0u );
            layout.modulePadSizes.assign( modules.size( ), 0u );

            std::size_t endOffset { };
            while ( true ) {
                std::size_t offset   { pageSize };
                bool        overflow { false    };

                for ( std::size_t i { }, modLimit { modules.size( ) }; i < modLimit; ++i ) {
                    std::size_t const pageNum { offset / pageSize };
                    if ( pageNum > 0xFFFFu ) {
                        overflow = true;
                        break;
                    }
                    modulePageNumbers[i] = static_cast<std::uint16_t>( pageNum );
                    offset += layout.moduleSerializedBytes[i].size( );

                    std::size_t const rem     { offset % pageSize                    };
                    std::size_t const padSize { ( rem == 0u ) ? 0u : ( pageSize - rem ) };
                    layout.modulePadSizes[i] = padSize;
                    offset += padSize;
                }

                if ( !overflow ) {
                    endOffset = offset;
                    break;
                }

                if ( pageSize >= 32768u ) {
                    throw OmfException( "MS .LIB archive exceeds maximum 16-bit page index capacity" );
                }
                pageSize = static_cast<std::uint16_t>( pageSize * 2u );
            }

            // MsLibEnd (0xF1) is at least 4 bytes and pads up to the next 512-byte boundary
            std::size_t const dictOffset { ( ( endOffset + 4u + ( kMsLibDictBlockSize - 1u ) ) / kMsLibDictBlockSize ) * kMsLibDictBlockSize };
            if ( dictOffset > static_cast<std::size_t>( std::numeric_limits<std::uint32_t>::max( ) ) ) {
                throw OmfException( "MS .LIB dictionary offset exceeds 32-bit limit" );
            }

            layout.pageSize             = pageSize;
            layout.dictionaryFileOffset = static_cast<std::uint32_t>( dictOffset );
            layout.msLibEndPayloadSize  = dictOffset - endOffset - 4u;

            bool const                        caseSensitive { ( layout.flags & 0x01u ) != 0u };
            std::unordered_set<std::string>   seenKeys;
            std::vector<MsLibDictionaryEntry> dictEntries;
            for ( std::size_t i { }, modLimit { modules.size( ) }; i < modLimit; ++i ) {
                CollectModuleExportedSymbols( modules[i], modulePageNumbers[i], caseSensitive, seenKeys, dictEntries );
            }

            layout.dictionaryBytes = BuildMsLibHashedDictionary( dictEntries, layout.dictionaryBlockCount );
            return layout;
        }

    } // anonymous namespace

    OmfFile OmfFile::CreateEmptyObj( std::string const moduleName ) {
        OmfFile   file;
        OmfModule module;
        module.AddRecord( std::make_unique<OmfHeaderRecord>( moduleName, false ) );
        module.AddRecord( std::make_unique<OmfModendRecord>( false ) );
        file.AddModule( std::move( module ) );
        return file;
    }

    OmfFile OmfFile::CreateEmptyLib( std::uint16_t const pageSize, bool const caseSensitive ) {
        OmfFile file;
        auto    header { std::make_unique<OmfMsLibHeaderRecord>( ) };
        header->SetPageSize( pageSize );
        header->SetFlags( caseSensitive ? 0x01u : 0x00u );
        file._leadingRecords.push_back( std::move( header ) );
        file._trailingRecords.push_back( std::make_unique<OmfMsLibEndRecord>( ) );
        file._isStructurallyDirty = true;
        file.RebuildLibraryLayout( ChecksumPolicy::PreserveOriginal );
        return file;
    }

    std::unique_ptr<OmfRecord> OmfFile::ParseRecord(
        RecordType const                 type,
        std::span<std::byte const> const rawPayload,
        std::uint8_t const               originalChecksum,
        bool const                       hadValidChecksum,
        std::size_t const                fileOffset
    ) {
        return _ParseSingleRecord( type, rawPayload, originalChecksum, hadValidChecksum, fileOffset );
    }

    OmfFile OmfFile::LoadFromFile( std::filesystem::path const& filePath, OmfLoadOptions const& options ) {
        std::ifstream file( filePath, std::ios::binary | std::ios::ate );
        if ( !file ) {
            throw OmfException( "Failed to open OMF file: " + PathToDisplayString( filePath ) );
        }
        std::streampos const endPos { file.tellg( ) };
        if ( endPos < std::streampos { 0 } ) {
            throw OmfException( "Failed to determine size of OMF file: " + PathToDisplayString( filePath ) );
        }
        auto const fileSize64 { static_cast<std::uint64_t>( endPos ) };
        if ( fileSize64 > static_cast<std::uint64_t>( std::numeric_limits<std::size_t>::max( ) ) ) {
            throw OmfException( "OMF file is too large to load into memory: " + PathToDisplayString( filePath ) );
        }
        std::size_t const fileSize { static_cast<std::size_t>( fileSize64 ) };
        file.seekg( 0, std::ios::beg );

        std::vector<std::byte> buffer( fileSize );
        if ( ( fileSize > 0 ) && !file.read( reinterpret_cast<char*>( buffer.data( ) ), static_cast<std::streamsize>( fileSize ) ) ) {
            throw OmfException( "Failed to read OMF file: " + PathToDisplayString( filePath ) );
        }
        return LoadFromMemory( buffer, options );
    }

    OmfFile OmfFile::LoadFromStream( std::istream& inputStream, OmfLoadOptions const& options ) {
        std::ostringstream ss( std::ios::binary );
        ss << inputStream.rdbuf( );
        std::string const                str  { ss.str( ) };
        std::span<std::byte const> const span ( reinterpret_cast<std::byte const*>( str.data( ) ), str.size( ) );
        return LoadFromMemory( span, options );
    }

    OmfFile OmfFile::LoadFromMemory( std::span<std::byte const> const buffer, OmfLoadOptions const& options ) {
        OmfFile     result;
        std::size_t offset      { };
        std::size_t recordIndex { };
        std::size_t libPageSize { };
        bool        inModule    { };

        while ( offset < buffer.size( ) ) {
            if ( ( offset + 3u ) > buffer.size( ) ) {
                throw OmfParseException( "Truncated 3-byte OMF record header", offset, static_cast<RecordType>( buffer[offset] ) );
            }

            RecordType const    type         { static_cast<RecordType>( buffer[offset] ) };
            std::uint16_t const recordLength { static_cast<std::uint16_t>( static_cast<std::uint8_t>( buffer[offset + 1] ) | ( static_cast<std::uint8_t>( buffer[offset + 2] ) << 8 ) ) };

            if ( ( recordLength == 0 ) || ( ( offset + 3u + recordLength ) > buffer.size( ) ) ) {
                throw OmfParseException( "OMF record length extends past end of file", offset, type );
            }

            if ( type == RecordType::MsLibHeader ) {
                libPageSize = static_cast<std::size_t>( recordLength ) + 3u;
            }

            std::size_t const                payloadLength  { recordLength - 1u                              };
            std::span<std::byte const> const payloadSpan    { buffer.subspan( offset + 3u, payloadLength )   };
            std::uint8_t const               actualChecksum { static_cast<std::uint8_t>( buffer[offset + 3u + payloadLength] ) };

            std::uint8_t sum { };
            for ( std::size_t i { }, limit { 3u + payloadLength }; i < limit; ++i ) {
                sum = static_cast<std::uint8_t>( sum + static_cast<std::uint8_t>( buffer[offset + i] ) );
            }
            std::uint8_t const expectedChecksum { static_cast<std::uint8_t>( ( ~sum ) + 1u ) };

            bool const isMsLibRecord    { ( type == RecordType::MsLibHeader ) || ( type == RecordType::MsLibEnd ) };
            bool const isIntelLibRecord { ( type == RecordType::Libhed ) || ( type == RecordType::Libnam ) || ( type == RecordType::Libloc ) || ( type == RecordType::Libdic ) };
            bool const hadValidChecksum { isMsLibRecord || ( actualChecksum == 0u ) || ( actualChecksum == expectedChecksum ) };

            if ( !hadValidChecksum ) {
                if ( options.checksumValidation == ChecksumValidation::ThrowException ) {
                    throw OmfChecksumException( offset, type, expectedChecksum, actualChecksum );
                } else if ( ( options.checksumValidation == ChecksumValidation::WarnCallback ) &&
                            options.onChecksumWarning ) {
                    options.onChecksumWarning(
                        OmfChecksumWarning { offset, recordIndex, type, expectedChecksum, actualChecksum }
                    );
                }
            }

            auto parsedRecord { _ParseSingleRecord( type, payloadSpan, actualChecksum, hadValidChecksum, offset ) };

            if ( ( type == RecordType::Theadr ) || ( type == RecordType::Lheadr ) || ( type == RecordType::Rheadr ) ) {
                result._modules.emplace_back( );
                inModule = true;
            } else if ( !inModule && !isMsLibRecord && !isIntelLibRecord ) {
                result._modules.emplace_back( );
                inModule = true;
            }

            offset += 3u + recordLength;
            ++recordIndex;

            if ( inModule ) {
                result._modules.back( ).AddRecord( std::move( parsedRecord ) );
                if ( ( type == RecordType::Modend ) || ( type == RecordType::Modend32 ) ) {
                    inModule = false;

                    // In an MS-DOS .LIB file, each module is padded to a multiple of libPageSize
                    if ( ( libPageSize > 0 ) && ( ( offset % libPageSize ) != 0 ) ) {
                        std::size_t const nextBoundary { ( ( offset + libPageSize - 1u ) / libPageSize ) * libPageSize };
                        std::size_t const padEnd       { std::min( nextBoundary, buffer.size( ) )                      };
                        result._modules.back( ).SetTrailingLibraryPadding(
                            std::vector<std::byte>(
                                buffer.begin( ) + static_cast<std::ptrdiff_t>( offset ),
                                buffer.begin( ) + static_cast<std::ptrdiff_t>( padEnd )
                            )
                        );
                        offset = padEnd;
                    }
                }
            } else if ( ( type == RecordType::MsLibEnd ) ||
                        ( type == RecordType::Libnam   ) ||
                        ( type == RecordType::Libloc   ) ||
                        ( type == RecordType::Libdic   ) ||
                        !result._modules.empty( ) ) {
                result._trailingRecords.push_back( std::move( parsedRecord ) );
            } else {
                result._leadingRecords.push_back( std::move( parsedRecord ) );
            }

            if ( ( type == RecordType::MsLibEnd ) && ( offset < buffer.size( ) ) ) {
                result._trailingLibraryDictionary.assign( buffer.begin( ) + static_cast<std::ptrdiff_t>( offset ), buffer.end( ) );
                break;
            }
        }

        // Freshly loaded file is untouched until the caller mutates it
        for ( OmfModule& module : result._modules ) {
            module._ClearStructuralDirty( );
        }
        result._isStructurallyDirty = false;

        return result;
    }

    bool OmfFile::IsDirty( ) const noexcept {
        if ( _isStructurallyDirty ) {
            return true;
        }
        if ( std::ranges::any_of( _leadingRecords,  []( auto const& rec ) noexcept { return rec->IsDirty( ); } ) ) {
            return true;
        }
        if ( std::ranges::any_of( _trailingRecords, []( auto const& rec ) noexcept { return rec->IsDirty( ); } ) ) {
            return true;
        }
        return std::ranges::any_of( _modules, []( OmfModule const& mod ) noexcept { return mod.IsDirty( ); } );
    }

    bool OmfFile::IsMsLibrary( ) const noexcept {
        return GetMsLibHeader( ) != nullptr;
    }

    bool OmfFile::IsIntelLibrary( ) const noexcept {
        auto const isIntelRec = []( std::unique_ptr<OmfRecord> const& rec ) noexcept {
            RecordType const t { rec->GetRecordType( ) };
            return ( t == RecordType::Libhed ) ||
                   ( t == RecordType::Libnam ) ||
                   ( t == RecordType::Libloc ) ||
                   ( t == RecordType::Libdic );
        };
        return std::ranges::any_of( _leadingRecords, isIntelRec ) ||
               std::ranges::any_of( _trailingRecords, isIntelRec );
    }

    bool OmfFile::IsLibrary( ) const noexcept {
        return IsMsLibrary( ) || IsIntelLibrary( );
    }

    OmfMsLibHeaderRecord const* OmfFile::GetMsLibHeader( ) const noexcept {
        for ( auto const& rec : _leadingRecords ) {
            if ( auto const* hdr { rec->As<OmfMsLibHeaderRecord>( ) }; hdr ) {
                return hdr;
            }
        }
        return nullptr;
    }

    OmfMsLibHeaderRecord* OmfFile::GetMsLibHeader( ) noexcept {
        for ( auto& rec : _leadingRecords ) {
            if ( auto* hdr { rec->As<OmfMsLibHeaderRecord>( ) }; hdr ) {
                return hdr;
            }
        }
        return nullptr;
    }

    OmfMsLibEndRecord const* OmfFile::GetMsLibEnd( ) const noexcept {
        for ( auto const& rec : _trailingRecords ) {
            if ( auto const* endRec { rec->As<OmfMsLibEndRecord>( ) }; endRec ) {
                return endRec;
            }
        }
        return nullptr;
    }

    OmfMsLibEndRecord* OmfFile::GetMsLibEnd( ) noexcept {
        for ( auto& rec : _trailingRecords ) {
            if ( auto* endRec { rec->As<OmfMsLibEndRecord>( ) }; endRec ) {
                return endRec;
            }
        }
        return nullptr;
    }

    std::vector<OmfRecord const*> OmfFile::GetRecords( ) const {
        std::size_t totalCount { _leadingRecords.size( ) + _trailingRecords.size( ) };
        for ( OmfModule const& module : _modules ) {
            totalCount += module.GetRecords( ).size( );
        }

        std::vector<OmfRecord const*> flat;
        flat.reserve( totalCount );
        for ( auto const& rec : _leadingRecords ) {
            flat.push_back( rec.get( ) );
        }
        for ( OmfModule const& module : _modules ) {
            for ( auto const& rec : module.GetRecords( ) ) {
                flat.push_back( rec.get( ) );
            }
        }
        for ( auto const& rec : _trailingRecords ) {
            flat.push_back( rec.get( ) );
        }
        return flat;
    }

    void OmfFile::AddModule( OmfModule module ) {
        _modules.push_back( std::move( module ) );
        _isStructurallyDirty = true;
    }

    void OmfFile::InsertModule( std::size_t const index, OmfModule module ) {
        if ( index > _modules.size( ) ) {
            throw OmfException( "OmfFile::InsertModule index out of range" );
        }
        _modules.insert( _modules.begin( ) + static_cast<std::ptrdiff_t>( index ), std::move( module ) );
        _isStructurallyDirty = true;
    }

    OmfModule OmfFile::RemoveModule( std::size_t const index ) {
        if ( index >= _modules.size( ) ) {
            throw OmfException( "OmfFile::RemoveModule index out of range" );
        }
        OmfModule removed { std::move( _modules[index] ) };
        _modules.erase( _modules.begin( ) + static_cast<std::ptrdiff_t>( index ) );
        _isStructurallyDirty = true;
        return removed;
    }

    void OmfFile::MoveModule( std::size_t const fromIndex, std::size_t const toIndex ) {
        if ( ( fromIndex >= _modules.size( ) ) || ( toIndex >= _modules.size( ) ) ) {
            throw OmfException( "OmfFile::MoveModule index out of range" );
        }
        if ( fromIndex == toIndex ) {
            return;
        }
        if ( fromIndex < toIndex ) {
            std::rotate(
                _modules.begin( ) + static_cast<std::ptrdiff_t>( fromIndex      ),
                _modules.begin( ) + static_cast<std::ptrdiff_t>( fromIndex + 1u ),
                _modules.begin( ) + static_cast<std::ptrdiff_t>( toIndex   + 1u )
            );
        } else {
            std::rotate(
                _modules.begin( ) + static_cast<std::ptrdiff_t>( toIndex        ),
                _modules.begin( ) + static_cast<std::ptrdiff_t>( fromIndex      ),
                _modules.begin( ) + static_cast<std::ptrdiff_t>( fromIndex + 1u )
            );
        }
        _isStructurallyDirty = true;
    }

    void OmfFile::RebuildLibraryLayout( ChecksumPolicy const checksumPolicy ) {
        OmfMsLibHeaderRecord* const header { GetMsLibHeader( ) };
        if ( header == nullptr ) {
            return;
        }

        MsLibComputedLayout layout { ComputeMsLibLayout( header, _modules, checksumPolicy ) };

        header->SetPageSize( layout.pageSize );
        header->SetDictionaryFileOffset( layout.dictionaryFileOffset );
        header->SetDictionaryBlockCount( layout.dictionaryBlockCount );
        header->SetFlags( layout.flags );

        for ( std::size_t i { }, modLimit { _modules.size( ) }; i < modLimit; ++i ) {
            _modules[i].SetTrailingLibraryPadding( std::vector<std::byte>( layout.modulePadSizes[i], std::byte { } ) );
        }

        OmfMsLibEndRecord* endRec { GetMsLibEnd( ) };
        if ( endRec == nullptr ) {
            auto createdEnd { std::make_unique<OmfMsLibEndRecord>( ) };
            endRec = createdEnd.get( );
            _trailingRecords.push_back( std::move( createdEnd ) );
        }
        endRec->SetPaddingBytes( std::vector<std::byte>( layout.msLibEndPayloadSize, std::byte { } ) );

        _trailingLibraryDictionary = std::move( layout.dictionaryBytes );
        _isStructurallyDirty       = true;
    }

    std::vector<std::byte> OmfFile::SerializeToMemory( OmfSaveOptions const& options ) const {
        if ( OmfMsLibHeaderRecord const* const header { GetMsLibHeader( ) };
             ( header != nullptr ) &&
             options.rebuildMsLibOnSave &&
             ( IsDirty( ) || ( options.checksumPolicy == ChecksumPolicy::RepairAll ) ) )
        {
            MsLibComputedLayout const layout { ComputeMsLibLayout( header, _modules, options.checksumPolicy ) };

            OmfMsLibHeaderRecord rebuiltHeader;
            rebuiltHeader.SetPageSize( layout.pageSize );
            rebuiltHeader.SetDictionaryFileOffset( layout.dictionaryFileOffset );
            rebuiltHeader.SetDictionaryBlockCount( layout.dictionaryBlockCount );
            rebuiltHeader.SetFlags( layout.flags );

            OmfMsLibEndRecord rebuiltEnd( std::vector<std::byte>( layout.msLibEndPayloadSize, std::byte { } ) );

            std::vector<std::byte> output;
            output.reserve( layout.dictionaryFileOffset + layout.dictionaryBytes.size( ) );

            std::vector<std::byte> const headerBytes { rebuiltHeader.SerializeRecord( options.checksumPolicy ) };
            output.insert( output.end( ), headerBytes.begin( ), headerBytes.end( ) );

            for ( std::size_t i { }, modLimit { layout.moduleSerializedBytes.size( ) }; i < modLimit; ++i ) {
                auto const& modBytes { layout.moduleSerializedBytes[i] };
                output.insert( output.end( ), modBytes.begin( ), modBytes.end( ) );
                output.insert( output.end( ), layout.modulePadSizes[i], std::byte { } );
            }

            std::vector<std::byte> const endBytes { rebuiltEnd.SerializeRecord( options.checksumPolicy ) };
            output.insert( output.end( ), endBytes.begin( ), endBytes.end( ) );
            output.insert( output.end( ), layout.dictionaryBytes.begin( ), layout.dictionaryBytes.end( ) );
            return output;
        }

        std::vector<std::byte> output;

        for ( auto const& rec : _leadingRecords ) {
            std::vector<std::byte> const bytes { rec->SerializeRecord( options.checksumPolicy ) };
            output.insert( output.end( ), bytes.begin( ), bytes.end( ) );
        }

        for ( OmfModule const& module : _modules ) {
            for ( auto const& rec : module.GetRecords( ) ) {
                std::vector<std::byte> const bytes { rec->SerializeRecord( options.checksumPolicy ) };
                output.insert( output.end( ), bytes.begin( ), bytes.end( ) );
            }
            auto const padding { module.GetTrailingLibraryPadding( ) };
            if ( !padding.empty( ) ) {
                output.insert( output.end( ), padding.begin( ), padding.end( ) );
            }
        }

        for ( auto const& rec : _trailingRecords ) {
            std::vector<std::byte> const bytes { rec->SerializeRecord( options.checksumPolicy ) };
            output.insert( output.end( ), bytes.begin( ), bytes.end( ) );
        }

        if ( !_trailingLibraryDictionary.empty( ) ) {
            output.insert( output.end( ), _trailingLibraryDictionary.begin( ), _trailingLibraryDictionary.end( ) );
        }

        return output;
    }

    void OmfFile::SaveToStream( std::ostream& outputStream, OmfSaveOptions const& options ) const {
        std::vector<std::byte> const bytes { SerializeToMemory( options ) };
        if ( !bytes.empty( ) ) {
            outputStream.write( reinterpret_cast<char const*>( bytes.data( ) ), static_cast<std::streamsize>( bytes.size( ) ) );
        }
    }

    void OmfFile::SaveToFile( std::filesystem::path const& filePath, OmfSaveOptions const& options ) const {
        std::ofstream file( filePath, std::ios::binary | std::ios::trunc );
        if ( !file ) {
            throw OmfException( "Failed to open output OMF file: " + PathToDisplayString( filePath ) );
        }
        SaveToStream( file, options );
        file.flush( );
        if ( !file ) {
            throw OmfException( "Failed to write output OMF file: " + PathToDisplayString( filePath ) );
        }
    }

    void OmfFile::SetTrailingLibraryDictionary( std::vector<std::byte> const dictionaryBytes ) {
        _trailingLibraryDictionary = std::move( dictionaryBytes );
        _isStructurallyDirty       = true;
    }

    std::size_t OmfFile::RenameSymbol( std::string_view const oldName, std::string_view const newName ) {
        std::size_t total { };
        for ( OmfModule& module : _modules ) {
            total += module.RenameSymbol( oldName, newName );
        }
        for ( auto& rec : _leadingRecords ) {
            if ( auto* libdic { rec->As<OmfLibdicRecord>( ) }; libdic ) {
                total += libdic->RenameSymbol( oldName, newName );
            }
        }
        for ( auto& rec : _trailingRecords ) {
            if ( auto* libdic { rec->As<OmfLibdicRecord>( ) }; libdic ) {
                total += libdic->RenameSymbol( oldName, newName );
            }
        }
        return total;
    }

    std::vector<MsLibDictionaryEntry> OmfFile::ParseMsLibDictionary( std::span<std::byte const> const dictionaryBytes ) {
        std::vector<MsLibDictionaryEntry> entries;
        std::size_t const                 blockCount { dictionaryBytes.size( ) / kMsLibDictBlockSize };
        for ( std::size_t b { }; b < blockCount; ++b ) {
            std::span<std::byte const> const block { dictionaryBytes.subspan( b * kMsLibDictBlockSize, kMsLibDictBlockSize ) };
            for ( std::size_t k { }; k < kMsLibDictBucketCount; ++k ) {
                std::uint8_t const wordOffset { static_cast<std::uint8_t>( block[k] ) };
                if ( wordOffset == 0u ) {
                    continue;
                }
                std::size_t const byteOffset { static_cast<std::size_t>( wordOffset ) * 2u };
                if ( ( byteOffset < 38u ) || ( byteOffset >= kMsLibDictBlockSize ) ) {
                    continue;
                }
                std::size_t const symLen { static_cast<std::uint8_t>( block[byteOffset] ) };
                if ( ( symLen == 0u ) || ( ( byteOffset + 1u + symLen + 2u ) > kMsLibDictBlockSize ) ) {
                    continue;
                }
                std::string symbol( reinterpret_cast<char const*>( block.data( ) + byteOffset + 1u ), symLen );
                std::uint16_t const pageNumber {
                    static_cast<std::uint16_t>(
                        static_cast<std::uint8_t>( block[byteOffset + 1u + symLen] ) |
                        ( static_cast<std::uint8_t>( block[byteOffset + 2u + symLen] ) << 8u )
                    )
                };
                entries.push_back( MsLibDictionaryEntry { std::move( symbol ), pageNumber } );
            }
        }
        return entries;
    }

    std::optional<std::uint16_t> OmfFile::LookupMsLibDictionary(
        std::span<std::byte const> const dictionaryBytes,
        std::string_view const           symbol,
        bool const                       caseSensitive
    ) {
        if ( symbol.empty( ) || ( symbol.size( ) > 255u ) ||
             ( dictionaryBytes.size( ) < kMsLibDictBlockSize ) ||
             ( ( dictionaryBytes.size( ) % kMsLibDictBlockSize ) != 0u ) )
        {
            return std::nullopt;
        }

        std::size_t const blockCountSize { dictionaryBytes.size( ) / kMsLibDictBlockSize };
        if ( blockCountSize > 65535u ) {
            return std::nullopt;
        }

        std::uint16_t const blockCount { static_cast<std::uint16_t>( blockCountSize ) };
        MsLibHash const     h          { ComputeMsLibHash( symbol, blockCount )       };
        std::uint16_t       blockIdx   { h.blockIndex                                 };

        for ( std::uint16_t bStep { }; bStep < blockCount; ++bStep ) {
            std::span<std::byte const> const block  { dictionaryBytes.subspan( static_cast<std::size_t>( blockIdx ) * kMsLibDictBlockSize, kMsLibDictBlockSize ) };
            std::uint16_t                    bucket { h.bucketIndex };

            for ( std::size_t kStep { }; kStep < kMsLibDictBucketCount; ++kStep ) {
                std::uint8_t const wordOffset { static_cast<std::uint8_t>( block[bucket] ) };
                if ( wordOffset == 0u ) {
                    if ( static_cast<std::uint8_t>( block[kMsLibDictBucketCount] ) != kMsLibDictFullMarker ) {
                        return std::nullopt;
                    }
                    break;
                }

                std::size_t const byteOffset { static_cast<std::size_t>( wordOffset ) * 2u };
                if ( ( byteOffset >= 38u ) && ( byteOffset < kMsLibDictBlockSize ) ) {
                    std::size_t const symLen { static_cast<std::uint8_t>( block[byteOffset] ) };
                    if ( ( symLen > 0u ) && ( ( byteOffset + 1u + symLen + 2u ) <= kMsLibDictBlockSize ) ) {
                        std::string_view const entryName( reinterpret_cast<char const*>( block.data( ) + byteOffset + 1u ), symLen );
                        if ( EqualsMsLibSymbol( entryName, symbol, caseSensitive ) ) {
                            return static_cast<std::uint16_t>(
                                static_cast<std::uint8_t>( block[byteOffset + 1u + symLen] ) |
                                ( static_cast<std::uint8_t>( block[byteOffset + 2u + symLen] ) << 8u )
                            );
                        }
                    }
                }

                bucket = static_cast<std::uint16_t>( ( bucket + h.bucketDelta ) % kMsLibDictBucketCount );
            }

            blockIdx = static_cast<std::uint16_t>( ( blockIdx + h.blockDelta ) % blockCount );
        }

        return std::nullopt;
    }

} // namespace Omf
