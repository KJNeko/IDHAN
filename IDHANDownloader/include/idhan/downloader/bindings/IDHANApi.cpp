#include "IDHANApi.hpp"

#include <optional>
#include <stdexcept>
#include <utility>

#include "file/ImportableFile.hpp"
#include "idhan/downloader/HttpUrl.hpp"
#include "reflect/install.hpp"
#include "url/URL.hpp"

namespace idhan::js
{

static const char* urlKindName( const UrlKind kind )
{
	switch ( kind )
	{
		case UrlKind::direct:
			return "direct";
		case UrlKind::post:
			return "post";
		case UrlKind::unknown:
			return "unknown";
	}

	return "unknown";
}

static JSValue convertFromNative( JSContext* ctx, UrlLookupState&& state )
{
	JSValueHandle object { ctx, JS_NewObject( ctx ) };
	if ( object.isException() ) return object.release();

	JSValueHandle type_name { ctx, JS_NewString( ctx, urlKindName( state.type ) ) };
	if ( type_name.isException() ) return type_name.release();

	const int type { JS_DefinePropertyValueStr( ctx, object.get(), "type", type_name.release(), JS_PROP_C_W_E ) };
	if ( type < 0 ) return JS_EXCEPTION;

	const int seen {
		JS_DefinePropertyValueStr( ctx, object.get(), "seen", JS_NewBool( ctx, state.seen ), JS_PROP_C_W_E )
	};
	if ( seen < 0 ) return JS_EXCEPTION;

	const int imported {
		JS_DefinePropertyValueStr( ctx, object.get(), "imported", JS_NewBool( ctx, state.imported ), JS_PROP_C_W_E )
	};
	if ( imported < 0 ) return JS_EXCEPTION;

	const int previously_imported { JS_DefinePropertyValueStr(
		ctx, object.get(), "previouslyImported", JS_NewBool( ctx, state.previously_imported ), JS_PROP_C_W_E ) };
	if ( previously_imported < 0 ) return JS_EXCEPTION;

	return object.release();
}

class IDHANApi final
{
	UrlStateLookup m_lookup;

  public:

	explicit IDHANApi( UrlStateLookup lookup ) noexcept : m_lookup( std::move( lookup ) ) {}

	[[= Method( "parseHttpUrl" )]] std::optional< std::string > parseHttpUrl( const std::string& input ) const
	{
		const auto url { downloader::tryParseHttpUrl( input ) };
		if ( !url ) return std::nullopt;

		return std::string { url->get_href() };
	}

	[[= Method( "fetchUrlState" )]] folly::coro::Task< UrlLookupState > fetchUrlState( std::string url ) const
	{
		if ( !URL::canParse( url ) ) throw std::invalid_argument { "fetchUrlState expects an absolute URL" };

		if ( !m_lookup ) throw std::runtime_error { "URL state lookup is unavailable in this runtime" };

		co_return co_await m_lookup( std::move( url ) );
	}
};

std::expected< void, JSException > installIDHANApi(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	UrlStateLookup lookup )
{
	auto class_e { installPrototypeClass< IDHANApi >( runtime, "IDHAN" ) };
	if ( !class_e.has_value() ) return std::unexpected { std::move( class_e.error() ) };

	auto instance_e { JSObject::fromValue( runtime->wrap(
		js::convertFromNative( runtime->context(), std::make_shared< IDHANApi >( std::move( lookup ) ) ) ) ) };
	if ( !instance_e.has_value() ) return std::unexpected { std::move( instance_e.error() ) };

	const auto& instance { *instance_e };
	auto files_e { ImportableFile::install( runtime, instance ) };
	if ( !files_e.has_value() ) return std::unexpected { std::move( files_e.error() ) };

	auto global_e { JSObject::global( runtime->sharedContext() ) };
	if ( !global_e.has_value() ) return std::unexpected { std::move( global_e.error() ) };

	const auto& global { *global_e };
	return global.defineProperty( "idhan", instance );
}

} // namespace idhan::js
