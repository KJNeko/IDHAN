#include "createParserInstance.hpp"

#include <optional>
#include <stdexcept>
#include <utility>

#include "db/fileInfo.hpp"
#include "filesystem/recordFilePath.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/ParserScript.hpp"
#include "urls/UrlNormalization.hpp"

namespace idhan::downloader
{

static runtime::Task< js::UrlLookupState > fetchUrlState( std::string url )
{
	auto normalized_e { co_await helpers::normalizeUrl( std::move( url ) ) };
	if ( !normalized_e.has_value() ) throw std::invalid_argument { normalized_e.error().message };

	auto& normalized { normalized_e.value() };
	auto& db_context { db::DBContext::instance() };
	auto lookup { co_await db::recordsForUrl( db_context, std::move( normalized ) ) };
	if ( !lookup.type ) co_return js::UrlLookupState {};

	if ( *lookup.type == "post" ) co_return js::UrlLookupState { js::UrlKind::post, true, false };

	if ( *lookup.type != "file" ) co_return js::UrlLookupState { js::UrlKind::unknown, true, false };

	std::optional< std::string > failure;
	for ( const auto record_id : lookup.stored_record_ids )
	{
		auto location_e { co_await filesystem::findPresentRecordFilePath(
			db_context, record_id, filesystem::MissingRecordPolicy::keep ) };
		if ( !location_e.has_value() )
		{
			if ( !failure ) failure = std::move( location_e.error() );

			continue;
		}

		auto& location { *location_e };
		if ( !location ) continue;

		(void)co_await location->close();
		co_return js::UrlLookupState { js::UrlKind::direct, true, true };
	}

	if ( failure ) throw std::runtime_error { *failure };

	co_return js::UrlLookupState { js::UrlKind::direct, true, false };
}

std::shared_ptr< ParserInstance > createParserInstance( const ParserScript& script, js::JSExecutors executors )
{
	auto runtime { std::make_shared< js::IDHANJSRuntime >( std::move( executors ) ) };
	return script.createInstance( std::move( runtime ), fetchUrlState );
}

} // namespace idhan::downloader
