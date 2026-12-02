#include "ServerDownloadSessions.hpp"

#include <stdexcept>
#include <utility>

#include "ServerParserHost.hpp"
#include "db/downloadSessions.hpp"
#include "idhan/downloader/session/SessionRequests.hpp"
#include "logging/log.hpp"

namespace idhan::downloader
{

ServerDownloadSessions::ServerDownloadSessions(
	db::DBContext& db,
	std::filesystem::path parser_dir,
	js::JSExecutors executors ) :
  m_db( db ),
  m_executor( executors.js ),
  m_downloader( std::move( parser_dir ), std::move( executors ) ),
  m_values( createServerParserValues() )
{}

ServerDownloadSessions::~ServerDownloadSessions()
{
	try
	{
		stopAdmissionSync();
		folly::coro::co_withExecutor( m_executor, m_work.joinAsync() ).start().get();
	}
	catch ( const std::exception& error )
	{
		log::error( "Downloader shutdown failed: {}", error.what() );
	}
}

void ServerDownloadSessions::restoreSync()
{
	folly::coro::co_withExecutor( m_executor, restore() ).start().get();
}

runtime::Task<> ServerDownloadSessions::restore()
{
	const auto learned { co_await db::learnedDownloadHosts( m_db ) };
	for ( const auto& [ parser, origin, url_class ] : learned )
	{
		if ( !m_downloader.learnHost( parser, origin, url_class ) )
			log::warn(
				"Skipping learned downloader origin {} for missing parser or URL class: {}/{}",
				origin,
				parser,
				url_class );
	}

	auto urls { co_await db::pendingDownloadUrls( m_db ) };
	std::size_t start_index {};
	while ( start_index < urls.size() )
	{
		auto end_index { start_index + 1 };
		while ( end_index < urls.size() && urls[ end_index ].session == urls[ start_index ].session ) ++end_index;

		co_await start( std::span { urls }.subspan( start_index, end_index - start_index ) );
		start_index = end_index;
	}
}

runtime::Task< std::optional< CreatedDownloadSession > > ServerDownloadSessions::create(
	std::optional< std::string > name,
	std::vector< std::string > urls )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, createOnExecutor( std::move( name ), std::move( urls ) ) );
}

runtime::Task< std::optional< CreatedDownloadSession > > ServerDownloadSessions::createOnExecutor(
	std::optional< std::string > name,
	std::vector< std::string > urls )
{
	if ( m_stopping ) co_return std::nullopt;

	if ( name && name->find_first_not_of( " \t\r\n" ) == std::string::npos )
		throw std::invalid_argument { "A download session needs a name" };

	for ( auto& url : urls )
	{
		const auto parsed { parseHttpUrl( url ) };
		url = parsed.get_href();
	}

	auto session { co_await db::createDownloadSession( m_db, std::move( name ), std::move( urls ) ) };
	co_await start( session.urls );
	co_return CreatedDownloadSession { session.id, std::move( session.name ) };
}

runtime::Task<> ServerDownloadSessions::start( const std::span< db::PendingDownloadUrl > urls )
{
	if ( urls.empty() ) co_return;

	if ( m_stopping ) co_return;

	const auto id { urls.front().session };
	const auto session { std::make_shared< Session >( m_downloader ) };
	for ( auto& url : urls ) co_await enqueue( session, std::move( url ) );

	if ( m_stopping ) co_return;

	m_active.emplace( id, session );
	m_work.add( folly::coro::co_withExecutor( m_executor, run( id, session ) ) );
}

runtime::Task<> ServerDownloadSessions::run( const DownloadSessionID id, std::shared_ptr< Session > session )
{
	auto result { co_await folly::coro::co_awaitTry( session->drain() ) };
	m_active.erase( id );
	if ( result.hasException() ) log::error( "Download session {} failed: {}", id, result.exception().what().c_str() );
}

runtime::Task<> ServerDownloadSessions::enqueue( const std::shared_ptr< Session >& session, db::PendingDownloadUrl url )
{
	const auto source { url.parent ? Session::Source::follow : Session::Source::root };
	const auto host { createServerParserHost(
		m_db,
		m_values,
		[ this, session = std::weak_ptr { session }, id = url.session, parent = url.id ](
			std::string child, Json::Value tags )
		{ return follow( session, id, parent, std::move( child ), std::move( tags ) ); },
		std::move( url.tags ) ) };
	co_await session->enqueue(
		std::move( url.url ),
		host,
		[ this, id = url.session, entry = url.id ]( folly::Try< bool > result )
		{ return finish( id, entry, std::move( result ) ); },
		source );
}

runtime::Task<> ServerDownloadSessions::follow(
	std::weak_ptr< Session > session,
	const DownloadSessionID id,
	const SessionUrlID parent,
	std::string url,
	Json::Value tags )
{
	auto active { session.lock() };
	if ( !active ) throw std::logic_error { "The download session has ended" };

	auto child { co_await db::addFollowedDownloadUrl( m_db, id, parent, std::move( url ), std::move( tags ) ) };
	co_await enqueue( active, std::move( child ) );
}

runtime::Task<> ServerDownloadSessions::finish(
	const DownloadSessionID session,
	const SessionUrlID url,
	folly::Try< bool > result )
{
	try
	{
		std::optional< std::string > error;
		if ( result.hasException() )
			error = result.exception().what().toStdString();
		else if ( !result.value() )
			error = "No parser handled this URL";

		co_await db::finishDownloadUrl( m_db, session, url, std::move( error ) );
	}
	catch ( const std::exception& error )
	{
		log::error( "Saving result for download session {} URL {} failed: {}", session, url, error.what() );
	}
}

runtime::Task<> ServerDownloadSessions::stopAdmission()
{
	m_stopping = true;
	for ( const auto& [ id, session ] : m_active ) session->stopStartingRoots();

	co_return;
}

void ServerDownloadSessions::stopAdmissionSync()
{
	folly::coro::co_withExecutor( m_executor, stopAdmission() ).start().get();
}

} // namespace idhan::downloader
