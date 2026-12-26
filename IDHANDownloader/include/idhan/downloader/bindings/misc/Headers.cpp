#include "Headers.hpp"

#include <folly/String.h>

#include <algorithm>
#include <cstddef>
#include <ranges>

#include "../conversions/convertFromNative.hpp"
#include "../conversions/readStringSequences.hpp"
#include "../fetch/HttpSyntax.hpp"
#include "../reflect/JSIterator.hpp"
#include "../reflect/install.hpp"
#include "../reflect/iterator.hpp"
#include "../reflect/pairIteratorValue.hpp"
#include "../reflect/symbols.hpp"

namespace idhan::js
{

static constexpr std::string_view set_cookie { "set-cookie" };

struct HeadersCursor
{
	std::shared_ptr< const Headers > owner;
	IteratorKind kind;
	std::size_t position {};

	std::expected< std::optional< JSValueHandle >, JSException > next( const std::shared_ptr< JSContext >& context );
};

struct HeadersIterator
{
	JSIterator< HeadersCursor > iterator;

	HeadersIterator( std::shared_ptr< const Headers > headers, IteratorKind kind ) :
	  iterator( HeadersCursor { std::move( headers ), kind } )
	{}

	[[= Method( "next" )]] std::expected< JSObject, JSException > next( const JSObject& receiver )
	{
		return iterator.next( receiver );
	}
};

static std::string utf8FromLatin1( const std::string_view bytes )
{
	std::string text;
	text.reserve( bytes.size() );
	for ( const char character : bytes )
	{
		const auto byte { static_cast< unsigned char >( character ) };
		if ( byte < 0x80 )
		{
			text.push_back( static_cast< char >( byte ) );
			continue;
		}

		text.push_back( static_cast< char >( 0xC0 | byte >> 6 ) );
		text.push_back( static_cast< char >( 0x80 | ( byte & 0x3F ) ) );
	}

	return text;
}

// Empty when the text has a character above U+00FF.
static std::optional< std::string > latin1FromUtf8( const std::string_view text )
{
	std::string bytes;
	bytes.reserve( text.size() );
	for ( std::size_t index {}; index < text.size(); ++index )
	{
		const auto lead { static_cast< unsigned char >( text[ index ] ) };
		if ( lead < 0x80 )
		{
			bytes.push_back( text[ index ] );
			continue;
		}

		const bool is_latin1 { ( lead == 0xC2 || lead == 0xC3 ) && index + 1 < text.size() };
		if ( !is_latin1 ) return std::nullopt;

		const auto trail { static_cast< unsigned char >( text[ ++index ] ) };
		bytes.push_back( static_cast< char >( ( lead & 0x03 ) << 6 | ( trail & 0x3F ) ) );
	}

	return bytes;
}

static std::expected< void, JSException > checkName(
	const std::shared_ptr< JSContext >& context,
	const std::string_view name )
{
	if ( !network::isHeaderToken( name ) )
		return std::unexpected { JSException::typeError( context, "Invalid HTTP header name" ) };

	return {};
}

static std::expected< std::string, JSException > normalizedValue(
	const std::shared_ptr< JSContext >& context,
	const std::string_view text )
{
	const auto bytes { latin1FromUtf8( text ) };
	if ( !bytes )
		return std::unexpected {
			JSException::typeError( context, "HTTP header values cannot contain characters above U+00FF" )
		};

	const auto value { network::trimHttpWhitespace( *bytes ) };
	if ( value.find_first_of( std::string_view { "\0\r\n", 3 } ) != std::string_view::npos )
		return std::unexpected { JSException::typeError( context, "Invalid HTTP header value" ) };

	return std::string { value };
}

static auto named( const std::string_view name )
{
	return [ name ]( const auto& field ) { return network::equalsIgnoreCase( field.first, name ); };
}

void Headers::appendField( std::string name, std::string value )
{
	const auto existing { std::ranges::find_if( m_fields, named( name ) ) };
	if ( existing != m_fields.end() ) name = existing->first;

	m_fields.emplace_back( std::move( name ), std::move( value ) );
}

static std::string joinValues(
	const HeaderFields& fields,
	const std::string_view name,
	const std::string_view separator )
{
	std::string joined;
	bool first { true };
	for ( const auto& [ _, value ] : fields | std::views::filter( named( name ) ) )
	{
		if ( !first ) joined += separator;

		joined += value;
		first = false;
	}

	return joined;
}

std::optional< std::string > Headers::combined( const std::string_view name ) const
{
	if ( std::ranges::none_of( m_fields, named( name ) ) ) return std::nullopt;

	return joinValues( m_fields, name, ", " );
}

HeaderFields Headers::sorted() const
{
	HeaderFields result;
	for ( const auto& [ original_name, value ] : m_fields )
	{
		auto name { original_name };
		folly::toLowerAscii( name );

		const bool listed { std::ranges::contains( result, name, &HeaderFields::value_type::first ) };
		if ( name == set_cookie )
			result.emplace_back( std::move( name ), value );
		else if ( !listed )
			result.emplace_back( name, joinValues( m_fields, name, ", " ) );
	}

	std::ranges::stable_sort( result, {}, &HeaderFields::value_type::first );
	return result;
}

HeaderFields Headers::requestFields() const
{
	HeaderFields result;
	for ( const auto& [ name, value ] : m_fields )
	{
		if ( std::ranges::any_of( result, named( name ) ) ) continue;

		// Browsers never let scripts set Cookie, so its separator follows RFC 6265.
		const bool is_cookie { network::equalsIgnoreCase( name, "Cookie" ) };
		result.emplace_back( name, joinValues( m_fields, name, is_cookie ? "; " : ", " ) );
	}

	return result;
}

std::expected< void, JSException > Headers::append(
	const JSObject& receiver,
	std::string name,
	const std::string& value )
{
	const auto& context { receiver.context() };
	auto value_e { normalizedValue( context, value ) };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	auto name_e { checkName( context, name ) };
	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	appendField( std::move( name ), std::move( *value_e ) );
	return {};
}

std::expected< void, JSException > Headers::remove( const JSObject& receiver, const std::string& name )
{
	auto name_e { checkName( receiver.context(), name ) };
	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	std::erase_if( m_fields, named( name ) );
	return {};
}

std::expected< std::optional< std::string >, JSException > Headers::get(
	const JSObject& receiver,
	const std::string& name ) const
{
	return checkName( receiver.context(), name )
	    .transform( [ this, &name ] { return combined( name ).transform( utf8FromLatin1 ); } );
}

std::vector< std::string > Headers::getSetCookie() const
{
	std::vector< std::string > cookies;
	for ( const auto& [ _, value ] : m_fields | std::views::filter( named( set_cookie ) ) )
		cookies.push_back( utf8FromLatin1( value ) );

	return cookies;
}

std::expected< bool, JSException > Headers::has( const JSObject& receiver, const std::string& name ) const
{
	return checkName( receiver.context(), name )
	    .transform( [ this, &name ] { return std::ranges::any_of( m_fields, named( name ) ); } );
}

std::expected< void, JSException > Headers::set( const JSObject& receiver, std::string name, const std::string& value )
{
	const auto& context { receiver.context() };
	auto value_e { normalizedValue( context, value ) };
	if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

	auto name_e { checkName( context, name ) };
	if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

	const auto existing { std::ranges::find_if( m_fields, named( name ) ) };
	if ( existing == m_fields.end() )
	{
		m_fields.emplace_back( std::move( name ), std::move( *value_e ) );
		return {};
	}

	existing->second = std::move( *value_e );
	const auto repeated { std::ranges::remove_if( std::next( existing ), m_fields.end(), named( name ) ) };
	m_fields.erase( repeated.begin(), repeated.end() );
	return {};
}

std::expected< void, JSException > Headers::forEach(
	const JSObject& receiver,
	JSFunc callback,
	std::optional< JSValueHandle > this_arg ) const
{
	const auto& context { receiver.context() };
	const JSValueHandle undefined { context, JS_UNDEFINED };
	const auto& callback_receiver { this_arg ? *this_arg : undefined };

	// The callback can modify these headers, and later iterations must see the change.
	auto fields { sorted() };
	for ( std::size_t index {}; index < fields.size(); ++index, fields = sorted() )
	{
		const auto& [ name, value ] { fields[ index ] };
		auto name_e { JSValueHandle::fromString( context, name ) };
		if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

		auto value_e { JSValueHandle::fromString( context, utf8FromLatin1( value ) ) };
		if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

		JSValue arguments[] { value_e->get(), name_e->get(), receiver.get() };
		auto result_e { callback.callWithReceiver( callback_receiver, 3, arguments ) };
		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };
	}

	return {};
}

std::expected< std::optional< JSValueHandle >, JSException > HeadersCursor::next(
	const std::shared_ptr< JSContext >& context )
{
	const auto fields { owner->sorted() };
	if ( position >= fields.size() ) return std::nullopt;

	const auto& [ name, value ] { fields[ position++ ] };
	return pairIteratorValue( context, kind, name, utf8FromLatin1( value ) );
}

std::shared_ptr< HeadersIterator > Headers::keys() const
{
	return std::make_shared< HeadersIterator >( shared_from_this(), IteratorKind::Keys );
}

std::shared_ptr< HeadersIterator > Headers::values() const
{
	return std::make_shared< HeadersIterator >( shared_from_this(), IteratorKind::Values );
}

std::shared_ptr< HeadersIterator > Headers::entries() const
{
	return std::make_shared< HeadersIterator >( shared_from_this(), IteratorKind::Entries );
}

std::expected< void, JSException > Headers::fill( const JSValueHandle& init )
{
	const auto& context { init.context() };
	if ( !init.isObject() )
		return std::unexpected { JSException::typeError( context, "Headers must be a record or a sequence of pairs" ) };

	auto symbol_e { wellKnownSymbol( context, WellKnownSymbol::iterator ) };
	if ( !symbol_e.has_value() ) return std::unexpected { std::move( symbol_e.error() ) };

	auto object_e { JSObject::fromValue( init.duplicate() ) };
	if ( !object_e.has_value() ) return std::unexpected { std::move( object_e.error() ) };

	const auto& object { *object_e };
	auto method_e { object.getProperty( symbol_e->get() ) };
	if ( !method_e.has_value() ) return std::unexpected { std::move( method_e.error() ) };

	if ( method_e->isNullish() )
	{
		return object.forEachOwnEnumerable(
			[ this, &object ]( const JSValueHandle& key, const JSAtom atom ) -> std::expected< void, JSException >
			{
				auto name_e { key.toString() };
				if ( !name_e.has_value() ) return std::unexpected { std::move( name_e.error() ) };

				auto value_e { object.getProperty( atom ).and_then( &JSValueHandle::toString ) };
				if ( !value_e.has_value() ) return std::unexpected { std::move( value_e.error() ) };

				return append( object, std::move( *name_e ), *value_e );
			} );
	}

	auto pairs_e { JSMethod::bind( init.duplicate(), std::move( *method_e ) )
	                   .and_then( [ &symbol_e ]( const JSMethod& iterator )
		                          { return readStringSequences( iterator, symbol_e->get() ); } ) };
	if ( !pairs_e.has_value() ) return std::unexpected { std::move( pairs_e.error() ) };

	for ( auto& pair : *pairs_e )
	{
		if ( pair.size() != 2 )
			return std::unexpected {
				JSException::typeError( context, "Each header pair must contain a name and a value" )
			};

		auto appended_e { append( object, std::move( pair[ 0 ] ), pair[ 1 ] ) };
		if ( !appended_e.has_value() ) return std::unexpected { std::move( appended_e.error() ) };
	}

	return {};
}

static JSValue constructHeaders( JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* args )
{
	auto headers { std::make_shared< Headers >() };
	const bool has_init { argc > 0 && !JS_IsUndefined( args[ 0 ] ) };
	if ( has_init )
	{
		auto filled_e { headers->fill( JSValueHandle::duplicateOf( ctx, args[ 0 ] ) ) };
		if ( !filled_e.has_value() ) return std::move( filled_e.error() ).raise( ctx );
	}

	const JSValueHandle prototype { ctx, JS_GetPropertyStr( ctx, new_target, "prototype" ) };
	if ( prototype.isException() ) return JS_EXCEPTION;

	return wrapNativeObject< Headers >( ctx, std::move( headers ), prototype.get() );
}

std::expected< void, JSException > Headers::install( const std::shared_ptr< IDHANJSRuntime >& runtime )
{
	const auto& context { runtime->sharedContext() };
	auto class_e { installClassBindings< Headers >( runtime, checkedBindingCallback< constructHeaders >, 0 ) };
	if ( !class_e.has_value() ) return std::unexpected { std::move( class_e.error() ) };

	auto iterator_e { wellKnownSymbol( context, WellKnownSymbol::iterator ) };
	if ( !iterator_e.has_value() ) return std::unexpected { std::move( iterator_e.error() ) };

	auto tag_e { wellKnownSymbol( context, WellKnownSymbol::toStringTag ) };
	if ( !tag_e.has_value() ) return std::unexpected { std::move( tag_e.error() ) };

	auto bindings_e {
		installIteratorBindings< HeadersIterator >( runtime, iterator_e->get(), tag_e->get(), "Headers Iterator" )
	};
	if ( !bindings_e.has_value() ) return std::unexpected { std::move( bindings_e.error() ) };

	return tagPrototype< Headers >( runtime );
}

} // namespace idhan::js
