#include "URLPatternBindings.hpp"

#include <ada.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "idhan/downloader/bindings/reflect/install.hpp"

namespace idhan::js
{

using NativeURLPattern = ada::url_pattern< ada::url_pattern_regex::std_regex_provider >;

struct PatternField
{
	const char* name;
	std::optional< std::string > ada::url_pattern_init::* init;
	ada::url_pattern_component_result ada::url_pattern_result::* match;
};

static constexpr PatternField pattern_fields[] {
	{ "protocol", &ada::url_pattern_init::protocol, &ada::url_pattern_result::protocol },
	{ "username", &ada::url_pattern_init::username, &ada::url_pattern_result::username },
	{ "password", &ada::url_pattern_init::password, &ada::url_pattern_result::password },
	{ "hostname", &ada::url_pattern_init::hostname, &ada::url_pattern_result::hostname },
	{ "port", &ada::url_pattern_init::port, &ada::url_pattern_result::port },
	{ "pathname", &ada::url_pattern_init::pathname, &ada::url_pattern_result::pathname },
	{ "search", &ada::url_pattern_init::search, &ada::url_pattern_result::search },
	{ "hash", &ada::url_pattern_init::hash, &ada::url_pattern_result::hash },
	{ "baseURL", &ada::url_pattern_init::base_url, nullptr },
};

static std::expected< ada::url_pattern_input, JSException > decodePatternInput(
	const std::shared_ptr< JSContext >& context,
	JSValueConst value,
	std::string& storage )
{
	if ( JS_IsUndefined( value ) || JS_IsNull( value ) ) return ada::url_pattern_init {};

	if ( !JS_IsObject( value ) )
	{
		auto text_e { convertFromJS< std::string >( context.get(), value ) };
		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		auto& text { *text_e };
		storage = std::move( text );
		return std::string_view { storage };
	}

	ada::url_pattern_init init {};
	for ( const auto& field : pattern_fields )
	{
		const JSValueHandle property { context, JS_GetPropertyStr( context.get(), value, field.name ) };
		if ( property.isException() ) return std::unexpected { JSException::take( context ) };

		auto text_e { convertFromJS< std::optional< std::string > >( context.get(), property.get() ) };
		if ( !text_e.has_value() ) return std::unexpected { std::move( text_e.error() ) };

		auto& text { *text_e };
		init.*field.init = std::move( text );
	}

	return init;
}

static int definePatternText(
	JSContext* context,
	JSValueConst object,
	const char* name,
	const std::optional< std::string >& text )
{
	const auto value { text ? JS_NewStringLen( context, text->data(), text->size() ) : JS_UNDEFINED };
	if ( JS_IsException( value ) ) return -1;

	return JS_DefinePropertyValueStr( context, object, name, value, JS_PROP_C_W_E );
}

static JSValue encodePatternInput( JSContext* context, const ada::url_pattern_input& input )
{
	const auto* text { std::get_if< std::string_view >( &input ) };
	if ( text ) return JS_NewStringLen( context, text->data(), text->size() );

	const auto& init { std::get< ada::url_pattern_init >( input ) };
	JSValueHandle object { context, JS_NewObject( context ) };
	if ( object.isException() ) return JS_EXCEPTION;

	for ( const auto& field : pattern_fields )
	{
		const auto& value { init.*field.init };
		if ( value && definePatternText( context, object.get(), field.name, value ) < 0 ) return JS_EXCEPTION;
	}

	return object.release();
}

static JSValue encodePatternComponent( JSContext* context, const ada::url_pattern_component_result& component )
{
	JSValueHandle object { context, JS_NewObject( context ) };
	if ( object.isException() ) return JS_EXCEPTION;

	auto input { JS_NewStringLen( context, component.input.data(), component.input.size() ) };
	if ( JS_IsException( input ) ) return JS_EXCEPTION;

	if ( JS_DefinePropertyValueStr( context, object.get(), "input", input, JS_PROP_C_W_E ) < 0 ) return JS_EXCEPTION;

	JSValueHandle groups { context, JS_NewObject( context ) };
	if ( groups.isException() ) return JS_EXCEPTION;

	for ( const auto& [ name, value ] : component.groups )
	{
		if ( definePatternText( context, groups.get(), name.c_str(), value ) < 0 ) return JS_EXCEPTION;
	}

	if ( JS_DefinePropertyValueStr( context, object.get(), "groups", groups.release(), JS_PROP_C_W_E ) < 0 )
		return JS_EXCEPTION;

	return object.release();
}

static JSValue encodePatternMatch( JSContext* context, const ada::url_pattern_result& match )
{
	JSValueHandle result { context, JS_NewObject( context ) };
	if ( result.isException() ) return JS_EXCEPTION;

	JSValueHandle inputs { context, JS_NewArray( context ) };
	if ( inputs.isException() ) return JS_EXCEPTION;

	std::uint32_t index {};
	for ( const auto& input : match.inputs )
	{
		const auto value { encodePatternInput( context, input ) };
		if ( JS_IsException( value ) ) return JS_EXCEPTION;

		if ( JS_SetPropertyUint32( context, inputs.get(), index++, value ) < 0 ) return JS_EXCEPTION;
	}

	if ( JS_DefinePropertyValueStr( context, result.get(), "inputs", inputs.release(), JS_PROP_C_W_E ) < 0 )
		return JS_EXCEPTION;

	for ( const auto& field : pattern_fields )
	{
		if ( !field.match ) continue;

		const auto component { encodePatternComponent( context, match.*field.match ) };
		if ( JS_IsException( component ) ) return JS_EXCEPTION;

		if ( JS_DefinePropertyValueStr( context, result.get(), field.name, component, JS_PROP_C_W_E ) < 0 )
			return JS_EXCEPTION;
	}

	return result.release();
}

class URLPattern final
{
	NativeURLPattern m_pattern;

	// An exec result views storage.
	template < typename Run >
	auto match(
		const std::shared_ptr< JSContext >& context,
		const std::optional< JSValueHandle >& input,
		const std::optional< std::string >& base,
		std::string& storage,
		const char* invalid_arguments,
		Run run )
		-> std::expected<
			typename std::invoke_result_t< Run, const ada::url_pattern_input&, const std::string_view* >::value_type,
			JSException >
	{
		auto input_e { decodePatternInput( context, input ? input->get() : JS_UNDEFINED, storage ) };
		if ( !input_e.has_value() ) return std::unexpected { std::move( input_e.error() ) };

		const auto& native_input { *input_e };
		const std::string_view base_url { base ? *base : std::string_view {} };
		auto result_e { run( native_input, base ? &base_url : nullptr ) };
		if ( !result_e.has_value() ) return std::unexpected { JSException::typeError( context, invalid_arguments ) };

		return std::move( result_e.value() );
	}

  public:

	explicit URLPattern( NativeURLPattern pattern ) noexcept : m_pattern( std::move( pattern ) ) {}

	[[= Getter( "protocol" )]] std::string_view protocol() const { return m_pattern.get_protocol(); }

	[[= Getter( "username" )]] std::string_view username() const { return m_pattern.get_username(); }

	[[= Getter( "password" )]] std::string_view password() const { return m_pattern.get_password(); }

	[[= Getter( "hostname" )]] std::string_view hostname() const { return m_pattern.get_hostname(); }

	[[= Getter( "port" )]] std::string_view port() const { return m_pattern.get_port(); }

	[[= Getter( "pathname" )]] std::string_view pathname() const { return m_pattern.get_pathname(); }

	[[= Getter( "search" )]] std::string_view search() const { return m_pattern.get_search(); }

	[[= Getter( "hash" )]] std::string_view hash() const { return m_pattern.get_hash(); }

	[[= Getter( "hasRegExpGroups" )]] bool hasRegExpGroups() const { return m_pattern.has_regexp_groups(); }

	[[= Method( "test" )]] std::expected< bool, JSException > test(
		const JSObject& receiver,
		std::optional< JSValueHandle > input,
		std::optional< std::string > base )
	{
		std::string storage;
		const auto test = [ this ]( const ada::url_pattern_input& native_input, const std::string_view* base_url )
		{ return m_pattern.test( native_input, base_url ); };
		return match( receiver.context(), input, base, storage, "Invalid arguments for URLPattern.test", test );
	}

	[[= Method( "exec" )]] std::expected< JSValueHandle, JSException > exec(
		const JSObject& receiver,
		std::optional< JSValueHandle > input,
		std::optional< std::string > base )
	{
		const auto& context { receiver.context() };
		std::string storage;
		const auto exec = [ this ]( const ada::url_pattern_input& native_input, const std::string_view* base_url )
		{ return m_pattern.exec( native_input, base_url ); };
		auto match_e { match( context, input, base, storage, "Invalid arguments for URLPattern.exec", exec ) };
		if ( !match_e.has_value() ) return std::unexpected { std::move( match_e.error() ) };

		const auto& pattern_match { *match_e };
		if ( !pattern_match ) return JSValueHandle { context, JS_NULL };

		JSValueHandle result { context, encodePatternMatch( context.get(), *pattern_match ) };
		if ( result.isException() ) return std::unexpected { JSException::take( context ) };

		return result;
	}
};

static JSValue constructURLPattern( JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv )
{
	const auto runtime { IDHANJSRuntime::fromContext( ctx ) };
	const auto context { runtime->sharedContext() };
	std::string input_storage;
	auto input_e { decodePatternInput( context, argc > 0 ? argv[ 0 ] : JS_UNDEFINED, input_storage ) };
	if ( !input_e.has_value() ) return std::move( input_e.error() ).raise( ctx );

	auto& input { *input_e };
	const auto second { argc > 1 ? argv[ 1 ] : JS_UNDEFINED };
	const bool has_base { argc > 2 || ( !JS_IsObject( second ) && !JS_IsUndefined( second ) && !JS_IsNull( second ) ) };
	std::string base;
	if ( has_base )
	{
		auto base_e { convertFromJS< std::string >( ctx, second ) };
		if ( !base_e.has_value() ) return std::move( base_e.error() ).raise( ctx );

		base = std::move( *base_e );
	}

	ada::url_pattern_options options;
	const int options_index { has_base ? 2 : 1 };
	const auto option_value { argc > options_index ? argv[ options_index ] : JS_UNDEFINED };
	if ( !JS_IsUndefined( option_value ) && !JS_IsNull( option_value ) )
	{
		if ( !JS_IsObject( option_value ) ) return JS_ThrowTypeError( ctx, "Expected URLPattern options" );

		const JSValueHandle ignore_case { context, JS_GetPropertyStr( ctx, option_value, "ignoreCase" ) };
		if ( ignore_case.isException() ) return JS_EXCEPTION;

		options.ignore_case = ignore_case.toBool();
	}

	const std::string_view base_url { base };
	auto pattern_e { ada::parse_url_pattern< ada::url_pattern_regex::std_regex_provider >(
		std::move( input ), has_base ? &base_url : nullptr, &options ) };
	if ( !pattern_e.has_value() ) return JS_ThrowTypeError( ctx, "Invalid URLPattern" );

	auto& pattern { pattern_e.value() };
	const JSValueHandle prototype { context, JS_GetPropertyStr( ctx, new_target, "prototype" ) };
	if ( prototype.isException() ) return JS_EXCEPTION;

	auto instance { std::make_shared< URLPattern >( std::move( pattern ) ) };
	if ( !prototype.isObject() ) return wrapNativeObject( ctx, std::move( instance ) );

	return wrapNativeObject( ctx, std::move( instance ), prototype.get() );
}

std::expected< void, JSException > installURLPatternBindings( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	return installClassBindings< URLPattern >( runtime, checkedBindingCallback< constructURLPattern > );
}

} // namespace idhan::js
