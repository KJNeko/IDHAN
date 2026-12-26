#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "MimeIDs.hpp"
#include "ModuleBase.hpp"
#include "ModuleSink.hpp"

struct archive;
struct archive_entry;

const static std::vector< idhan::MimeID > archive_handleable_mimes {
	idhan::mime_ids::APPLICATION_ZIP,
	idhan::mime_ids::COMICBOOK_ZIP,
	idhan::mime_ids::PIXIV_UGOIRA
};

[[nodiscard]] inline std::vector< idhan::MimeID > getHandleableMimesForArchives()
{
	return archive_handleable_mimes;
}

[[nodiscard]] inline std::vector< idhan::MimeID > getThumbnailableMimesForArchives()
{
	return { idhan::mime_ids::APPLICATION_ZIP, idhan::mime_ids::COMICBOOK_ZIP };
}

[[nodiscard]] bool naturalLess( std::string_view lhs, std::string_view rhs );

class ArchiveModuleReader
{
	static constexpr std::size_t CHUNK { 64 * 1024 };

	const idhan::ModuleFile* m_file { nullptr };
	std::vector< std::byte > m_chunk;
	std::size_t m_position { 0 };
	std::string m_error {};

	static std::int64_t onRead( archive* a, void* client_data, const void** buffer );

  public:

	explicit ArchiveModuleReader( const idhan::ModuleFile& file ) : m_file( &file ), m_chunk( CHUNK ) {}

	ArchiveModuleReader( const ArchiveModuleReader& ) = delete;
	ArchiveModuleReader& operator=( const ArchiveModuleReader& ) = delete;
	ArchiveModuleReader( ArchiveModuleReader&& ) = delete;
	ArchiveModuleReader& operator=( ArchiveModuleReader&& ) = delete;

	[[nodiscard]] std::expected< void, idhan::ModuleError > open( archive* a );
};

[[nodiscard]] std::expected< void, idhan::ModuleError > writeArchiveEntryData( archive* a, idhan::ModuleSink& out );

[[nodiscard]] std::expected< std::string, idhan::ModuleError > encoding( const char* str );

[[nodiscard]] std::expected< std::string, idhan::ModuleError > sanitizeEncoding( const char* str );

struct ArchiveEntryHash
{
	std::array< std::byte, ( 256 / 8 ) > m_hash {};
	std::size_t m_size { 0 };
};

[[nodiscard]] std::expected< ArchiveEntryHash, idhan::ModuleError > hashArchiveEntryData( archive* a );

[[nodiscard]] std::expected< std::string, idhan::ModuleError > wideToUtf8( const wchar_t* str );

enum class EntryNameResult
{
	OK,
	UNNAMED,
	FAILED
};

[[nodiscard]] EntryNameResult entryFilename(
	archive_entry* entry,
	std::expected< std::string, idhan::ModuleError >& out );
