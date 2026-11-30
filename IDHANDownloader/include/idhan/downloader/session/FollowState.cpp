#include "FollowState.hpp"

#include <stdexcept>
#include <string>
#include <utility>

#include "ParserHost.hpp"
#include "SessionPersistence.hpp"

namespace idhan::downloader
{

FollowState::FollowState( std::weak_ptr< folly::coro::Baton > queue_changed ) :
  m_queue_changed( std::move( queue_changed ) )
{}

bool FollowState::awaited() const noexcept
{
	return m_awaited;
}

void FollowState::markAwaited()
{
	m_awaited = true;
	const auto changed { m_queue_changed.lock() };
	if ( changed ) changed->post();
}

void FollowState::beginWork()
{
	if ( !tryBeginWork() ) throw std::runtime_error { "Download task has completed" };
}

bool FollowState::tryBeginWork()
{
	const std::lock_guard lock { m_mutex };
	if ( m_result ) return false;

	if ( m_pending_work == 0 ) m_work_ready = std::make_shared< folly::coro::Baton >();

	++m_pending_work;
	return true;
}

void FollowState::endWork()
{
	std::shared_ptr< folly::coro::Baton > ready;
	{
		const std::lock_guard lock { m_mutex };
		if ( --m_pending_work == 0 ) ready = std::move( m_work_ready );
	}
	if ( ready ) ready->post();
}

void FollowState::failWork( std::string error )
{
	const std::lock_guard lock { m_mutex };
	if ( m_work_error.empty() ) m_work_error = std::move( error );
}

folly::coro::Task< std::string > FollowState::waitForWork()
{
	for ( ;; )
	{
		std::shared_ptr< folly::coro::Baton > ready;
		{
			const std::lock_guard lock { m_mutex };
			if ( m_pending_work == 0 ) co_return m_work_error;

			ready = m_work_ready;
		}
		co_await *ready;
	}
}

void FollowState::setPersistence( std::shared_ptr< SessionPersistence > persistence, const DownloadSessionUrlID id )
{
	m_persistence = std::move( persistence );
	m_id = id;
}

folly::coro::Task<> FollowState::commitImport( const ImportOutcome& outcome )
{
	if ( m_persistence ) co_await m_persistence->recordImport( m_id, outcome );

	imported( outcome );
}

folly::coro::Task<> FollowState::selectParser( std::string parser, std::string url_class, std::string origin )
{
	if ( m_persistence )
		co_await m_persistence->selectParser( m_id, std::move( parser ), std::move( url_class ), std::move( origin ) );
}

void FollowState::imported( const ImportOutcome& outcome )
{
	const std::lock_guard lock { m_mutex };
	Json::Value item { Json::objectValue };
	item[ "existing" ] = outcome.existing;
	if ( outcome.record_id ) item[ "recordId" ] = *outcome.record_id;

	m_imports.append( std::move( item ) );
}

void FollowState::finish( const std::string_view status, const std::string_view error )
{
	folly::coro::Baton* ready {};
	{
		const std::lock_guard lock { m_mutex };
		if ( m_result ) return;

		Json::Value result { Json::objectValue };
		result[ "status" ] = std::string { status };
		result[ "imports" ] = std::move( m_imports );
		if ( !error.empty() ) result[ "error" ] = std::string { error };

		m_result.emplace( std::move( result ) );
		ready = m_ready.get();
	}
	if ( ready ) ready->post();
}

Json::Value FollowState::imports()
{
	const std::lock_guard lock { m_mutex };
	if ( m_result ) return std::as_const( *m_result )[ "imports" ];

	return m_imports;
}

folly::coro::Task< Json::Value > FollowState::wait()
{
	folly::coro::Baton* ready {};
	{
		const std::lock_guard lock { m_mutex };
		if ( m_result ) co_return *m_result;

		if ( !m_ready ) m_ready = std::make_unique< folly::coro::Baton >();

		ready = m_ready.get();
	}
	co_await *ready;
	const std::lock_guard lock { m_mutex };
	co_return *m_result;
}

} // namespace idhan::downloader
