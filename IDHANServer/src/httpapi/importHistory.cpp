#include "importHistory.hpp"

#include <chrono>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>

#include "idhan/SHA256.hpp"

namespace idhan::httpapi
{

[[nodiscard]] static bool isCalendarDate( const std::string_view text )
{
	std::chrono::year_month_day date {};
	std::istringstream stream { std::string { text } };
	stream >> std::chrono::parse( "%F", date );

	const bool parsed { !stream.fail() };
	const bool fully_consumed { stream.peek() == std::char_traits< char >::eof() };
	return parsed && fully_consumed && date.ok();
}

http::HTTPTask< http::JsonResult< ImportHistoryResponse > > getImportHistory(
	db::DBContext& db,
	http::Query< ImportHistoryQuery > query )
{
	auto& parameters { query.value };

	const bool invalid_from { parameters.from.has_value() && !isCalendarDate( *parameters.from ) };
	const bool invalid_to { parameters.to.has_value() && !isCalendarDate( *parameters.to ) };
	if ( invalid_from || invalid_to ) co_return http::Response::error( 400, "from and to must be YYYY-MM-DD dates" );

	const std::int32_t utc_offset_minutes { parameters.utc_offset_minutes.value_or( 0 ) };
	std::optional< std::string > from { std::move( parameters.from ) };
	std::optional< std::string > to { std::move( parameters.to ) };

	auto days { co_await db::importHistory( db, utc_offset_minutes, std::move( from ), std::move( to ) ) };

	co_return http::JsonResponse< ImportHistoryResponse > { ImportHistoryResponse { std::move( days ) } };
}

http::HTTPTask< http::JsonResult< ImportTimesUpdatedResponse > > setImportTimes(
	db::DBContext& db,
	http::JsonBody< SetImportTimesBody > body )
{
	constexpr std::size_t MAX_RECORDS { 10000 };

	const auto& records { body.value.records };

	const bool valid_batch_size { !records.empty() && records.size() <= MAX_RECORDS };
	if ( !valid_batch_size ) co_return http::Response::error( 400, "records must contain between 1 and 10000 entries" );

	std::vector< std::vector< std::byte > > hashes {};
	std::vector< std::int64_t > import_times {};
	std::vector< std::int64_t > sizes {};
	sizes.reserve( records.size() );
	hashes.reserve( records.size() );
	import_times.reserve( records.size() );

	for ( const auto& [ sha256_text, import_time, size ] : records )
	{
		const auto sha256 { SHA256::fromHex( sha256_text ) };
		if ( !sha256 ) co_return http::Response::error( 400, "Each sha256 must be a 64 character hex string" );

		const auto& bytes { sha256->data() };
		hashes.emplace_back( bytes.begin(), bytes.end() );
		import_times.push_back( import_time );
		sizes.push_back( size.value_or( 0 ) );
	}

	const auto updated {
		co_await db::backdateImportTimes( db, std::move( hashes ), std::move( import_times ), std::move( sizes ) )
	};

	co_return http::JsonResponse< ImportTimesUpdatedResponse > { ImportTimesUpdatedResponse { updated } };
}

http::HTTPTask< http::JsonResult< ImportTimesUpdatedResponse > > importDeletedHistory(
	db::DBContext& db,
	http::JsonBody< DeletedHistoryBody > body )
{
	const auto& records { body.value.records };
	if ( records.empty() || records.size() > 10000 )
		co_return http::Response::error( 400, "records must contain between 1 and 10000 entries" );

	std::vector< db::DeletedFileHistory > files;
	files.reserve( records.size() );
	for ( const auto& record : records )
	{
		const auto hash { SHA256::fromHex( record.sha256 ) };
		if ( !hash ) co_return http::Response::error( 400, "Each sha256 must be a 64 character hex string" );
		if ( record.import_time && *record.import_time > record.delete_time )
			co_return http::Response::error( 400, "import_time must not be later than delete_time" );

		const auto& bytes { hash->data() };
		files.push_back( { { bytes.begin(), bytes.end() }, record.import_time, record.delete_time, record.size } );
	}

	const auto updated { co_await db::importDeletedFiles( db, files ) };
	co_return http::JsonResponse< ImportTimesUpdatedResponse > { ImportTimesUpdatedResponse { updated } };
}

} // namespace idhan::httpapi
