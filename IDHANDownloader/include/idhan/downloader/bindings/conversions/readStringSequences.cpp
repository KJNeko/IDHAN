#include "readStringSequences.hpp"

#include <optional>
#include <utility>

#include "convertFromJS.hpp"
#include "idhan/downloader/handles/JSObject.hpp"

namespace idhan::js
{

class StringPairInput
{
	JSMethod m_next;

	explicit StringPairInput( JSMethod next ) : m_next( std::move( next ) ) {}

  public:

	StringPairInput( StringPairInput&& ) = default;

	static std::expected< StringPairInput, JSException > open( const JSMethod& method )
	{
		return method.call()
		    .and_then( JSObject::fromValue )
		    .and_then( []( JSObject iterator ) { return iterator.getMethod( "next" ); } )
		    .transform( []( JSMethod next ) { return StringPairInput { std::move( next ) }; } );
	}

	std::expected< std::optional< JSValueHandle >, JSException > next()
	{
		auto result_e { m_next.call().and_then( JSObject::fromValue ) };

		if ( !result_e.has_value() ) return std::unexpected { std::move( result_e.error() ) };

		const auto& result { *result_e };
		auto done_e { result.getProperty( "done" ) };

		if ( !done_e.has_value() ) return std::unexpected { std::move( done_e.error() ) };

		const auto& done { *done_e };

		if ( done.toBool() ) return std::nullopt;

		return result.getProperty( "value" ).transform(
			[]( JSValueHandle value ) { return std::optional< JSValueHandle > { std::move( value ) }; } );
	}

	void closeOnFailure()
	{
		auto iterator_e { JSObject::fromValue( m_next.receiver().duplicate() ) };

		if ( !iterator_e.has_value() ) return;

		const auto& iterator { *iterator_e };
		auto property_e { iterator.getProperty( "return" ) };

		if ( !property_e.has_value() ) return;

		auto& property { *property_e };

		if ( !property.isFunction() ) return;

		auto return_e { JSMethod::bind( iterator.duplicate(), std::move( property ) ) };

		if ( !return_e.has_value() ) return;

		static_cast< void >( return_e->call() );
	}
};

static std::expected< std::vector< std::string >, JSException > readStrings( JSValueHandle value, JSAtom iterator_atom )
{
	const auto context { value.context() };

	if ( !value.isObject() )
	{
		return std::unexpected( JSException::typeError( context, "Entries must be iterable objects" ) );
	}

	JSValueHandle method { context, JS_GetProperty( context.get(), value.get(), iterator_atom ) };

	if ( method.isException() ) return std::unexpected( JSException::take( context ) );

	if ( !method.isFunction() )
	{
		return std::unexpected( JSException::typeError( context, "Iterator method must be callable" ) );
	}

	auto iterator_e { JSMethod::bind( std::move( value ), std::move( method ) ).and_then( StringPairInput::open ) };

	if ( !iterator_e.has_value() ) return std::unexpected( std::move( iterator_e.error() ) );

	auto& iterator { *iterator_e };
	std::vector< std::string > result;

	while ( true )
	{
		auto step_e { iterator.next() };

		if ( !step_e.has_value() ) return std::unexpected( std::move( step_e.error() ) );

		auto& step { *step_e };

		if ( !step.has_value() ) return result;

		auto text_e { convertFromJS< std::string >( context.get(), step.value().get() ) };

		if ( !text_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected { std::move( text_e.error() ) };
		}

		result.push_back( std::move( *text_e ) );
	}
}

std::expected< std::vector< std::vector< std::string > >, JSException > readStringSequences(
	const JSMethod& iterator_method,
	const JSAtom iterator_atom )
{
	auto iterator_e { StringPairInput::open( iterator_method ) };
	if ( !iterator_e.has_value() ) return std::unexpected { std::move( iterator_e.error() ) };

	auto& iterator { *iterator_e };
	std::vector< std::vector< std::string > > sequences;

	while ( true )
	{
		auto step_e { iterator.next() };
		if ( !step_e.has_value() ) return std::unexpected { std::move( step_e.error() ) };

		auto& step { *step_e };
		if ( !step.has_value() ) return sequences;

		auto strings_e { readStrings( std::move( *step ), iterator_atom ) };
		if ( !strings_e.has_value() )
		{
			iterator.closeOnFailure();
			return std::unexpected { std::move( strings_e.error() ) };
		}

		sequences.push_back( std::move( *strings_e ) );
	}
}

} // namespace idhan::js
