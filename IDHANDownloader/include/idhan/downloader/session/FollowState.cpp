#include "FollowState.hpp"

#include <stdexcept>
#include <string>
#include <utility>

#include "ParserHost.hpp"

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

void FollowState::beginImport()
{
	const std::lock_guard lock { m_mutex };
	if ( m_result ) throw std::runtime_error { "Download task has completed" };

	if ( m_pending_imports++ == 0 ) m_imports_ready.reset();
}

void FollowState::endImport()
{
	const std::lock_guard lock { m_mutex };
	if ( --m_pending_imports == 0 ) m_imports_ready.post();
}

folly::coro::Task<> FollowState::waitImports()
{
	{
		const std::lock_guard lock { m_mutex };
		if ( m_pending_imports == 0 ) co_return;
	}
	co_await m_imports_ready;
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

Json::Value FollowState::result()
{
	const std::lock_guard lock { m_mutex };
	return m_result.value();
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
