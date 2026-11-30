#include "createParserInstance.hpp"

#include <utility>

#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/ParserScript.hpp"

namespace idhan::downloader
{

static folly::coro::Task< js::UrlLookupState > fetchUrlState( std::string )
{
	co_return js::UrlLookupState {};
}

std::shared_ptr< ParserInstance > createParserInstance( const ParserScript& script, js::JSExecutors executors )
{
	auto runtime { std::make_shared< js::IDHANJSRuntime >( std::move( executors ) ) };
	return script.createInstance( std::move( runtime ), fetchUrlState );
}

} // namespace idhan::downloader
