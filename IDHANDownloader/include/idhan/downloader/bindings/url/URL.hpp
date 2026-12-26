#pragma once
#include <ada.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "../reflect/Constructor.hpp"
#include "../reflect/GetSet.hpp"
#include "../reflect/Method.hpp"
#include "URLSearchParams.hpp"
#include "URLState.hpp"

class URL
{
	std::shared_ptr< idhan::js::URLState > m_state {};

	explicit URL( ada::url_aggregator parsed ) :
	  m_state( std::make_shared< idhan::js::URLState >( std::move( parsed ) ) ),
	  m_search_params( URLSearchParams::linked( m_state ) )
	{}

  public:

	[[= idhan::js::Constructor {}]] explicit URL(
		const std::string& input,
		const std::optional< std::string >& base = std::nullopt );
	URL( const URL& ) = delete;
	URL& operator=( const URL& ) = delete;
	URL( URL&& other ) noexcept;
	URL& operator=( URL&& ) = delete;
	~URL();

	[[= idhan::js::Getter( "searchParams" )]] std::shared_ptr< URLSearchParams > m_search_params {};

	[[= idhan::js::Getter( "href" )]]
		[ [= idhan::js::Method( "toString" )] ][ [= idhan::js::Method( "toJSON" )] ] std::string_view
		href() const
	{
		return m_state->url.get_href();
	}

	[[= idhan::js::Setter( "href" )]] void href( const std::string& href )
	{
		if ( !m_state->url.set_href( href ) ) throw std::invalid_argument( "Invalid URL" );

		m_state->resetParams();
	}

	[[= idhan::js::Getter( "origin" )]] std::string origin() const { return m_state->url.get_origin(); }

	[[= idhan::js::Getter( "protocol" )]] std::string_view protocol() const { return m_state->url.get_protocol(); }

	[[= idhan::js::Setter( "protocol" )]] void protocol( const std::string& value )
	{
		m_state->url.set_protocol( value );
	}

	[[= idhan::js::Getter( "username" )]] std::string_view username() const { return m_state->url.get_username(); }

	[[= idhan::js::Setter( "username" )]] void username( const std::string& value )
	{
		m_state->url.set_username( value );
	}

	[[= idhan::js::Getter( "password" )]] std::string_view password() const { return m_state->url.get_password(); }

	[[= idhan::js::Setter( "password" )]] void password( const std::string& value )
	{
		m_state->url.set_password( value );
	}

	[[= idhan::js::Getter( "host" )]] std::string_view host() const { return m_state->url.get_host(); }

	[[= idhan::js::Setter( "host" )]] void host( const std::string& value ) { m_state->url.set_host( value ); }

	[[= idhan::js::Getter( "hostname" )]] std::string_view hostname() const { return m_state->url.get_hostname(); }

	[[= idhan::js::Setter( "hostname" )]] void hostname( const std::string& value )
	{
		m_state->url.set_hostname( value );
	}

	[[= idhan::js::Getter( "port" )]] std::string_view port() const { return m_state->url.get_port(); }

	[[= idhan::js::Setter( "port" )]] void port( const std::string& value ) { m_state->url.set_port( value ); }

	[[= idhan::js::Getter( "pathname" )]] std::string_view pathname() const { return m_state->url.get_pathname(); }

	[[= idhan::js::Setter( "pathname" )]] void pathname( const std::string& value )
	{
		m_state->url.set_pathname( value );
	}

	[[= idhan::js::Getter( "search" )]] std::string_view search() const { return m_state->url.get_search(); }

	[[= idhan::js::Setter( "search" )]] void search( const std::string& value )
	{
		m_state->url.set_search( value );
		m_state->resetParams();
	}

	[[= idhan::js::Getter( "hash" )]] std::string_view hash() const { return m_state->url.get_hash(); }

	[[= idhan::js::Setter( "hash" )]] void hash( const std::string& value ) { m_state->url.set_hash( value ); }

	[[= idhan::js::Method( "canParse" )]] static bool canParse(
		const std::string& input,
		const std::optional< std::string >& base = std::nullopt );

	[[= idhan::js::Method( "parse" )]] static std::optional< URL > parse(
		const std::string& input,
		const std::optional< std::string >& base = std::nullopt );
};
