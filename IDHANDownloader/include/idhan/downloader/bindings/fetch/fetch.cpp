#include "fetch.hpp"

#include "idhan/downloader/bindings/reflect/install.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::js::fetch
{

class ResponseBody;

struct Response
{
	[[= Getter( "status" )]] std::uint16_t m_status;
	[[= Getter( "url" )]] std::string m_url;
	std::shared_ptr< ResponseBody > m_body;

	Response( const std::uint16_t status, const std::string& url, const std::shared_ptr< ResponseBody >& body ) :
	  m_status( status ),
	  m_url( url ),
	  m_body( body )
	{}

	[[= Getter( "ok" )]] bool ok() const { return m_status >= 200 && m_status < 300; }

	[[= Getter( "bodyUsed" )]] bool bodyUsed() const { return m_body != nullptr; }

	[[= Method( "text" )]] runtime::Task< std::string > text();
};

// Add the annotated fetch function once Response, RequestInit, and task-to-promise conversion are available.

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	return installGlobalMethods< ^^::idhan::js::fetch >( ctx );
	// TODO: install Response once ResponseBody is defined and its constructor is no longer reflected.
}

} // namespace idhan::js::fetch
