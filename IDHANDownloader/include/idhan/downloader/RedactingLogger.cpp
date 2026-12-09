#include "RedactingLogger.hpp"

#include <string_view>

#include "SensitiveQuery.hpp"

namespace idhan::downloader
{

std::shared_ptr< spdlog::logger > RedactingLogger::clone( std::string logger_name )
{
	auto cloned { std::make_shared< RedactingLogger >( *this ) };
	cloned->name_ = std::move( logger_name );
	return cloned;
}

void RedactingLogger::sink_it_( const spdlog::details::log_msg& msg )
{
	const auto redacted { redactUrls( std::string_view { msg.payload.data(), msg.payload.size() } ) };
	if ( !redacted )
	{
		spdlog::logger::sink_it_( msg );
		return;
	}

	auto safe_msg { msg };
	safe_msg.payload = spdlog::string_view_t { redacted->data(), redacted->size() };
	spdlog::logger::sink_it_( safe_msg );
}

} // namespace idhan::downloader
