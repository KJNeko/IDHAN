#include "RunStatus.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace idhan::downloader::tester
{

std::size_t RunStatus::begin( std::string url )
{
	const std::scoped_lock lock { m_mutex };
	m_runs.push_back( ParserRun { .url = std::move( url ) } );
	return m_runs.size() - 1;
}

void RunStatus::stage( const std::size_t run_index, const Stage stage, std::string parser, std::string url_class )
{
	const std::scoped_lock lock { m_mutex };
	auto& run { m_runs.at( run_index ) };
	run.stage = stage;
	if ( !parser.empty() ) run.parser = std::move( parser );

	if ( !url_class.empty() ) run.url_class = std::move( url_class );
}

void RunStatus::end( const std::size_t run_index, const Stage stage, std::string error )
{
	const std::scoped_lock lock { m_mutex };
	auto& run { m_runs.at( run_index ) };
	run.stage = stage;
	run.ended = Clock::now();
	run.error = std::move( error );
	for ( ; m_settled_runs < m_runs.size(); ++m_settled_runs )
	{
		if ( !m_runs[ m_settled_runs ].ended ) break;
	}
}

void RunStatus::queue( const std::size_t queued )
{
	const std::scoped_lock lock { m_mutex };
	m_queued = queued;
}

void RunStatus::imported()
{
	const std::scoped_lock lock { m_mutex };
	++m_imports;
}

void RunStatus::log( const spdlog::level::level_enum level, std::string text )
{
	const std::scoped_lock lock { m_mutex };
	m_logs.push_back( LogLine { .level = level, .text = std::move( text ) } );
}

void RunStatus::request( network::NetworkStatus::Transfer transfer )
{
	const std::scoped_lock lock { m_mutex };
	m_requests.push_back( std::move( transfer ) );
}

void RunStatus::finish( const int exit_code )
{
	const std::scoped_lock lock { m_mutex };
	m_exit_code = exit_code;
}

template < typename T >
static std::vector< T > tail( const std::vector< T >& items, const std::size_t first )
{
	const auto start { std::min( first, items.size() ) };
	return { items.begin() + static_cast< std::ptrdiff_t >( start ), items.end() };
}

std::size_t RunStatus::imports() const
{
	const std::scoped_lock lock { m_mutex };
	return m_imports;
}

RunStatus::Snapshot RunStatus::snapshot( const Position from ) const
{
	const std::scoped_lock lock { m_mutex };
	return Snapshot {
		.first_run = std::min( from.runs, m_runs.size() ),
		.settled_runs = m_settled_runs,
		.runs = tail( m_runs, from.runs ),
		.logs = tail( m_logs, from.logs ),
		.requests = tail( m_requests, from.requests ),
		.queued = m_queued,
		.imports = m_imports,
		.exit_code = m_exit_code,
		.started = m_started
	};
}

std::vector< RunStatus::LogLine > RunStatus::logs() const
{
	const std::scoped_lock lock { m_mutex };
	return m_logs;
}

} // namespace idhan::downloader::tester
