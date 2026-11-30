#include "Session.hpp"

#include <algorithm>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

#include "session/FollowState.hpp"
#include "session/SessionRequests.hpp"

namespace idhan::downloader
{

Session::Session( Downloader downloader, std::vector< std::string > roots ) :
  m_downloader( std::move( downloader ) )
{
	for ( auto& root : roots ) (void)enqueue( { .url = std::move( root ), .tags = {} } );
}

bool Session::enqueue( SessionEntry entry )
{
	auto identity { m_downloader.identify( entry.url ) };
	entry.normalized_url = std::move( identity.normalized );
	if ( entry.parser.empty() )
	{
		entry.parser = std::move( identity.parser );
		entry.url_class = std::move( identity.url_class );
		entry.origin = std::move( identity.origin );
	}
	const std::lock_guard lock { m_mutex };
	auto [ added, inserted ] { m_explored.insert( std::move( identity.comparison_key ) ) };
	if ( !inserted ) return false;

	try
	{
		m_pending.push_back( std::move( entry ) );
	}
	catch ( ... )
	{
		m_explored.erase( added );
		throw;
	}

	m_changed->post();
	return true;
}

std::optional< SessionEntry > Session::claim()
{
	const std::lock_guard lock { m_mutex };
	const auto next { std::ranges::find_if( m_pending, [ this ]( const SessionEntry& entry )
	{
			if ( entry.deferred ) return false;

			return !m_stopping || ( entry.completion && entry.completion->awaited() );
	} ) };
	if ( next == m_pending.end() ) return std::nullopt;

	m_running.insert( next->normalized_url );
	auto entry { std::move( *next ) };
	m_pending.erase( next );
	return entry;
}

bool Session::hasPending() const
{
	const std::lock_guard lock { m_mutex };
	return !m_pending.empty();
}

void Session::requestStop()
{
	{
		const std::lock_guard lock { m_mutex };
		m_stopping = true;
		for ( const auto& url : m_running )
		{
			const auto parsed { parseHttpUrl( url ) };
			spdlog::info( "Waiting for downloader invocation at {}{}", parsed.get_origin(), parsed.get_pathname() );
		}
	}
	m_changed->post();
}

void Session::retainDeferred( SessionEntry entry )
{
	const std::lock_guard lock { m_mutex };
	entry.deferred = true;
	m_pending.push_back( std::move( entry ) );
}

void Session::finish( const SessionEntry& entry, const std::string_view status, const std::string_view error )
{
	entry.completion->finish( status, error );
	auto result { entry.completion->result() };
	result[ "url" ] = entry.url;
	const std::lock_guard lock { m_mutex };
	m_results.append( std::move( result ) );
}

SessionProgress Session::progress() const
{
	const std::lock_guard lock { m_mutex };
	return { m_pending.size(), m_running.size(), m_failed.load(), m_results };
}

Json::Value Session::snapshot() const
{
	const std::lock_guard lock { m_mutex };
	Json::Value data { Json::objectValue };
	data[ "version" ] = 1;
	data[ "pending" ] = Json::Value { Json::arrayValue };
	data[ "explored" ] = Json::Value { Json::arrayValue };
	data[ "results" ] = m_results;
	data[ "failed" ] = m_failed.load();
	for ( const auto& entry : m_pending )
	{
		Json::Value value { Json::objectValue };
		value[ "url" ] = entry.url;
		value[ "tags" ] = entry.tags;
		if ( !entry.parser.empty() )
		{
			value[ "parser" ] = entry.parser;
			value[ "urlClass" ] = entry.url_class;
			value[ "origin" ] = entry.origin;
		}
		data[ "pending" ].append( std::move( value ) );
	}

	for ( const auto& key : m_explored ) data[ "explored" ].append( key );

	return data;
}

std::shared_ptr< Session > Session::restore( Downloader downloader, const Json::Value& data )
{
	if ( !data.isObject() || data[ "version" ] != Json::Value { 1 } )
		throw std::invalid_argument { "Unsupported downloader session snapshot" };

	if ( !data[ "pending" ].isArray() || !data[ "explored" ].isArray() )
		throw std::invalid_argument { "Invalid downloader session snapshot" };

	auto session { std::make_shared< Session >( std::move( downloader ), std::vector< std::string > {} ) };
	for ( const auto& entry : data[ "pending" ] )
	{
		if ( !entry.isObject() || !entry[ "url" ].isString() )
			throw std::invalid_argument { "Invalid pending downloader URL" };

		const auto& parser { entry[ "parser" ] };
		const auto& url_class { entry[ "urlClass" ] };
		const auto& origin { entry[ "origin" ] };
		(void)session->enqueue( {
			.url = entry[ "url" ].asString(),
			.tags = entry[ "tags" ],
			.parser = parser.isString() ? parser.asString() : std::string {},
			.url_class = url_class.isString() ? url_class.asString() : std::string {},
			.origin = origin.isString() ? origin.asString() : std::string {}
		} );
	}

	for ( const auto& key : data[ "explored" ] )
	{
		if ( !key.isString() ) throw std::invalid_argument { "Invalid downloader URL history" };

		session->m_explored.insert( key.asString() );
	}

	if ( data[ "results" ].isArray() ) session->m_results = data[ "results" ];

	if ( data[ "failed" ].isBool() ) session->m_failed = data[ "failed" ].asBool();

	return session;
}

std::size_t Session::exploredCount() const
{
	const std::lock_guard lock { m_mutex };
	return m_explored.size();
}

}
