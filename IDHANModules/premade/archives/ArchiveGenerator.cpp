#include "ArchiveGenerator.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <memory>

#include "archives.hpp"
#include "idhan/SHA256.hpp"
#include "logging/format_ns.hpp"

std::vector< idhan::MimeID > ArchiveGenerator::handleableMimes()
{
	return getHandleableMimesForArchives();
}

// The sink is append-only. Locate the matching entry before writing anything so
// duplicate paths cannot leave bytes from a different member in the output.
static std::expected< std::size_t, idhan::ModuleError > findMember(
	const idhan::ModuleFile& file,
	const std::string& target_filename,
	const idhan::module::SHA256& desired_hash )
{
	ArchiveModuleReader reader { file };

	std::unique_ptr< archive, void ( * )( archive* ) > a {
		archive_read_new(), []( archive* ptr ) { archive_read_free( ptr ); }
	};

	archive_read_support_format_all( a.get() );
	archive_read_support_filter_all( a.get() );

	if ( const auto opened { reader.open( a.get() ) }; !opened ) return std::unexpected( opened.error() );

	archive_entry* entry { nullptr };
	std::size_t index { 0 };
	for ( auto status = archive_read_next_header( a.get(), &entry ); status == ARCHIVE_OK || status == ARCHIVE_WARN;
	      status = archive_read_next_header( a.get(), &entry ) )
	{
		const auto current { index++ };
		if ( archive_entry_filetype( entry ) != AE_IFREG || archive_entry_is_encrypted( entry ) ) continue;

		std::expected< std::string, idhan::ModuleError > filename {};
		if ( entryFilename( entry, filename ) == EntryNameResult::UNNAMED ) continue;
		if ( !filename ) return std::unexpected( filename.error() );
		if ( *filename != target_filename ) continue;

		const auto digest { hashArchiveEntryData( a.get() ) };
		if ( !digest ) return std::unexpected( digest.error() );
		if ( digest->m_hash == desired_hash ) return current;
	}

	return std::unexpected( format_ns::format( "No member named '{}' matches the requested hash", target_filename ) );
}

std::expected< void, idhan::ModuleError > ArchiveGenerator::generate(
	idhan::ModuleCallData& data,
	std::array< std::byte, 256 / 8 > desired_hash,
	idhan::ModuleSink& out )
{
	const auto& extra { data.extra };

	const auto target_hex { idhan::SHA256::fromBuffer( desired_hash ).hex() };
	if ( !extra.isMember( target_hex ) )
		return std::unexpected( idhan::ModuleError { "Unable to generate file from desired hash" } );

	const std::string target_filename { extra[ target_hex ].asString() };

	const auto target { findMember( data.file, target_filename, desired_hash ) };
	if ( !target ) return std::unexpected( target.error() );

	ArchiveModuleReader reader { data.file };

	std::unique_ptr< archive, void ( * )( archive* ) > a {
		archive_read_new(), []( archive* ptr ) { archive_read_free( ptr ); }
	};

	archive_read_support_format_all( a.get() );
	archive_read_support_filter_all( a.get() );

	if ( const auto opened { reader.open( a.get() ) }; !opened ) return std::unexpected( opened.error() );

	archive_entry* entry { nullptr };
	for ( std::size_t index = 0; index <= *target; ++index )
	{
		const auto status { archive_read_next_header( a.get(), &entry ) };
		if ( status != ARCHIVE_OK && status != ARCHIVE_WARN )
			return std::unexpected( "Could not reopen the verified archive member" );
	}

	if ( archive_entry_size_is_set( entry ) )
	{
		const auto declared { archive_entry_size( entry ) };
		if ( declared > 0 )
		{
			if ( const auto reserved { out.reserve( static_cast< std::size_t >( declared ) ) }; !reserved )
				return std::unexpected( reserved.error() );
		}
	}

	return writeArchiveEntryData( a.get(), out );
}
