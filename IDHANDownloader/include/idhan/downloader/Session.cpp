#include "Session.hpp"

#include <ada.h>
#include <algorithm>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

#include "SensitiveQuery.hpp"
#include "session/FollowState.hpp"
#include "session/SessionPersistence.hpp"

namespace idhan::downloader
{

void Session::identify( SessionEntry& entry ) const
{
	auto identity { m_downloader.identify( entry.url ) };
	entry.normalized_url = std::move( identity.normalized );
	if ( entry.comparison_key.empty() ) entry.comparison_key = std::move( identity.comparison_key );

	if ( entry.parser.empty() )
	{
		entry.parser = std::move( identity.parser );
		entry.url_class = std::move( identity.url_class );
		entry.origin = std::move( identity.origin );
	}
}

void Session::track( SessionEntry& entry, const std::string_view status )
{
	//TODO: Make this not stored in json
	if ( m_urls.size() >= static_cast< Json::ArrayIndex >( std::numeric_limits< DownloadSessionUrlID >::max() - 1024 ) )
		throw std::overflow_error {
			"Fucking how or why? Genuinely. Make a new session and don't add 4 billion urls to it next time"
		};

	entry.id = static_cast< DownloadSessionUrlID >( m_urls.size() + 1 );
	Json::Value node { Json::objectValue };
	node[ "id" ] = entry.id;
	if ( entry.parent_id ) node[ "parent_id" ] = entry.parent_id;

	node[ "url" ] = entry.url;
	node[ "status" ] = status;
	node[ "imports" ] = Json::Value { Json::arrayValue };
	m_urls.append( std::move( node ) );
}

Json::Value& Session::url( const DownloadSessionUrlID id )
{
	return m_urls[ static_cast< Json::ArrayIndex >( id - 1 ) ];
}

Session::Session( Downloader downloader, std::vector< std::string > roots ) : m_downloader( std::move( downloader ) )
{
	for ( auto& root : roots ) (void)enqueue( { .url = std::move( root ), .tags = {} } );
}

Session::Session( Downloader downloader, std::shared_ptr< SessionPersistence > persistence ) :
  m_downloader( std::move( downloader ) ),
  m_persistence( std::move( persistence ) )
{}

bool Session::enqueue( SessionEntry entry )
{
	identify( entry );
	const std::lock_guard lock { m_mutex };
	auto [ added, inserted ] { m_explored.insert( entry.comparison_key ) };
	if ( !inserted )
	{
		if ( entry.parent_id ) track( entry, "already_explored" );

		return false;
	}

	const auto previous_size { m_urls.size() };
	try
	{
		track( entry, "queued" );
		m_pending.push_back( std::move( entry ) );
	}
	catch ( ... )
	{
		m_urls.resize( previous_size );
		m_explored.erase( added );
		throw;
	}

	m_changed->post();
	return true;
}

void Session::schedule( SessionEntry entry )
{
	{
		const std::lock_guard lock { m_mutex };
		m_pending.push_back( std::move( entry ) );
	}
	m_changed->post();
}

std::optional< SessionEntry > Session::claim()
{
	const std::lock_guard lock { m_mutex };
	const auto next { std::ranges::find_if(
		m_pending,
		[ this ]( const SessionEntry& entry )
		{
			if ( entry.deferred ) return false;

			return !m_stopping || ( entry.completion && entry.completion->awaited() );
		} ) };
	if ( next == m_pending.end() ) return std::nullopt;

	if ( !next->completion ) next->completion = std::make_shared< FollowState >( m_changed );

	if ( m_persistence )
		next->completion->setPersistence( m_persistence, next->id );
	else
	{
		auto& node { url( next->id ) };
		node[ "status" ] = "running";
		node.removeMember( "error" );
	}

	m_running.emplace( next->id, RunningUrl { next->normalized_url, next->completion } );
	auto entry { std::move( *next ) };
	m_pending.erase( next );
	return entry;
}

void Session::requestStop()
{
	{
		const std::lock_guard lock { m_mutex };
		m_stopping = true;
		for ( const auto& [ id, running ] : m_running )
		{
			const auto parsed_e { ada::parse< ada::url_aggregator >( running.url ) };
			if ( !parsed_e.has_value() ) continue;

			const auto& parsed { parsed_e.value() };
			spdlog::info( "Waiting for downloader invocation at {}", logSafeUrl( parsed ) );
		}
	}
	m_changed->post();
}

bool Session::hasPending() const
{
	const std::lock_guard lock { m_mutex };
	return !m_pending.empty();
}

static void appendImports( Json::Value& node, const Json::Value& imports )
{
	auto& saved { node[ "imports" ] };
	for ( const auto& imported : imports ) saved.append( imported );
}

void Session::retainDeferred( SessionEntry entry, const std::string_view error )
{
	const std::lock_guard lock { m_mutex };
	auto& node { url( entry.id ) };
	node[ "status" ] = "deferred";
	node[ "error" ] = std::string { error };
	appendImports( node, entry.completion->imports() );
	m_running.erase( entry.id );
	entry.deferred = true;
	m_pending.push_back( std::move( entry ) );
}

void Session::finish( const SessionEntry& entry, const std::string_view status, const std::string_view error )
{
	entry.completion->finish( status, error );
	const std::lock_guard lock { m_mutex };
	auto& node { url( entry.id ) };
	node[ "status" ] = std::string { status };
	if ( status == "failed" ) m_failed = true;

	if ( !error.empty() ) node[ "error" ] = std::string { error };

	appendImports( node, entry.completion->imports() );
	m_running.erase( entry.id );
}

SessionProgress Session::progress() const
{
	const std::lock_guard lock { m_mutex };
	SessionProgress progress {
		m_pending.size(), m_running.size(), m_failed.load(), Json::Value { Json::arrayValue }, m_urls
	};
	for ( auto& node : progress.urls )
	{
		const auto active { m_running.find( node[ "id" ].asInt() ) };
		if ( active != m_running.end() ) appendImports( node, active->second.completion->imports() );

		const auto status { node[ "status" ].asString() };
		if ( status == "completed" || status == "unsupported" || status == "failed" )
		{
			auto result { node };
			result.removeMember( "id" );
			result.removeMember( "parent_id" );
			progress.results.append( std::move( result ) );
		}
	}

	return progress;
}

std::size_t Session::exploredCount() const
{
	const std::lock_guard lock { m_mutex };
	return m_explored.size();
}

}
