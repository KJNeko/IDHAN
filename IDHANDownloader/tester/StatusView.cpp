#include "StatusView.hpp"

#include <cpptui.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "idhan/downloader/bindings/fetch/NetworkContext.hpp"

namespace idhan::downloader::tester
{

using Stage = RunStatus::Stage;
using Transfer = network::NetworkStatus::Transfer;
using TransferState = Transfer::State;

static constexpr int refresh_interval_ms { 200 };
static constexpr int progress_cells { 16 };
static constexpr std::chrono::seconds notice_duration { 3 };

static std::string formatDuration( const std::chrono::steady_clock::duration duration )
{
	const auto milliseconds { std::chrono::duration_cast< std::chrono::milliseconds >( duration ).count() };
	if ( milliseconds < 0 ) return "0.0s";

	if ( milliseconds < 60'000 ) return std::format( "{:.1f}s", static_cast< double >( milliseconds ) / 1000.0 );

	return std::format( "{}m{:02}s", milliseconds / 60'000, ( milliseconds / 1000 ) % 60 );
}

static std::string formatBytes( const std::int64_t bytes )
{
	if ( bytes < 1024 ) return std::format( "{} B", bytes );

	auto value { static_cast< double >( bytes ) / 1024.0 };
	if ( value < 1024.0 ) return std::format( "{:.1f} KiB", value );

	value /= 1024.0;
	if ( value < 1024.0 ) return std::format( "{:.1f} MiB", value );

	return std::format( "{:.2f} GiB", value / 1024.0 );
}

static std::string formatPolicy( const network::HostLanePolicy& policy )
{
	std::string text { "unlimited" };
	if ( policy.rate )
		text = std::format(
			"{}/{}s{}", policy.rate->requests, policy.rate->window.count(), policy.rate->spread ? " spread" : "" );

	return std::format( "{}, {} in flight", text, policy.concurrency );
}

static cpptui::StyledText stageText( const Stage stage )
{
	const auto& theme { cpptui::Theme::current() };
	switch ( stage )
	{
		case Stage::matching:
			return cpptui::StyledText {}.colored( "matching", theme.secondary );
		case Stage::probing:
			return cpptui::StyledText {}.colored( "probing", theme.secondary );
		case Stage::running:
			return cpptui::StyledText {}.colored( "running", theme.primary );
		case Stage::downloading:
			return cpptui::StyledText {}.colored( "downloading", theme.primary );
		case Stage::finished:
			return cpptui::StyledText {}.colored( "done", theme.success );
		case Stage::failed:
			return cpptui::StyledText {}.colored( "failed", theme.error );
	}
	return cpptui::StyledText { "unknown" };
}

static cpptui::StyledText laneState( const network::NetworkStatus::Lane& lane, const network::NetworkStatus& network )
{
	const auto& theme { cpptui::Theme::current() };
	if ( lane.paused_until > network.taken )
		return cpptui::StyledText {}.colored(
			std::format(
				"429 pause {} (backoff {})",
				formatDuration( lane.paused_until - network.taken ),
				formatDuration( lane.backoff ) ),
			theme.error );

	const bool waiting { lane.queued != 0 };
	if ( waiting && lane.saturated )
		return cpptui::StyledText {}.colored( "in flight full", theme.warning );

	if ( waiting && lane.ready_at > network.taken )
		return cpptui::StyledText {}.colored(
			std::format( "rate wait {}", formatDuration( lane.ready_at - network.taken ) ), theme.warning );

	if ( lane.active != 0 ) return cpptui::StyledText {}.colored( "active", theme.success );

	return cpptui::StyledText { "idle" };
}

static cpptui::StyledText progressText( const Transfer& transfer )
{
	const auto& theme { cpptui::Theme::current() };
	if ( transfer.state == TransferState::queued ) return cpptui::StyledText { "" };

	if ( transfer.state != TransferState::active ) return cpptui::StyledText { formatBytes( transfer.received ) };

	if ( !transfer.expected || *transfer.expected <= 0 ) return cpptui::StyledText { formatBytes( transfer.received ) };

	const auto fraction {
		std::clamp( static_cast< double >( transfer.received ) / static_cast< double >( *transfer.expected ), 0.0, 1.0 )
	};
	const auto filled { static_cast< int >( fraction * progress_cells ) };
	std::string bar {};
	for ( int cell {}; cell < filled; ++cell ) bar += "█";

	std::string empty {};
	for ( int cell { filled }; cell < progress_cells; ++cell ) empty += "░";

	return cpptui::StyledText {}
		.colored( bar, theme.primary )
		.colored( empty, theme.border )
		.add(
			std::format(
				" {:3.0f}% {} / {}",
				fraction * 100.0,
				formatBytes( transfer.received ),
				formatBytes( *transfer.expected ) ) );
}

static cpptui::StyledText transferState( const Transfer& transfer )
{
	const auto& theme { cpptui::Theme::current() };
	if ( transfer.state == TransferState::queued ) return cpptui::StyledText {}.colored( "queued", theme.warning );

	const bool failed { transfer.state == TransferState::failed };
	if ( transfer.status == 0 )
	{
		if ( failed ) return cpptui::StyledText {}.colored( "failed", theme.error );

		return cpptui::StyledText {}.colored( "connecting", theme.secondary );
	}

	const bool ok { !failed && transfer.status >= 200 && transfer.status < 400 };
	if ( !ok ) return cpptui::StyledText {}.colored( std::format( "HTTP {}", transfer.status ), theme.error );

	const auto color { transfer.state == TransferState::active ? theme.primary : theme.success };
	return cpptui::StyledText {}.colored( std::format( "HTTP {}", transfer.status ), color );
}

static std::vector< cpptui::StyledText > transferRow(
	const Transfer& transfer,
	const network::NetworkStatus::Clock::time_point now )
{
	const bool done { transfer.state == TransferState::finished || transfer.state == TransferState::failed };
	const auto elapsed { ( done ? transfer.ended : now ) - transfer.since };
	const auto speed {
		transfer.state == TransferState::queued ? std::string {} : formatBytes( transfer.bytes_per_second ) + "/s"
	};
	const auto url { transfer.error.empty() ? transfer.url : transfer.url + "  (" + transfer.error + ")" };
	return { transferState( transfer ),
		     cpptui::StyledText { transfer.lane },
		     progressText( transfer ),
		     cpptui::StyledText { formatDuration( elapsed ) },
		     cpptui::StyledText { speed },
		     cpptui::StyledText { url } };
}

static cpptui::StyledText logText( const RunStatus::LogLine& line )
{
	const auto& theme { cpptui::Theme::current() };
	if ( line.level >= spdlog::level::err ) return cpptui::StyledText {}.colored( line.text, theme.error );

	if ( line.level == spdlog::level::warn ) return cpptui::StyledText {}.colored( line.text, theme.warning );

	if ( line.level < spdlog::level::info ) return cpptui::StyledText {}.colored( line.text, theme.secondary );

	return cpptui::StyledText { line.text };
}

static std::shared_ptr< cpptui::TableScrollable > makeTable(
	std::vector< cpptui::StyledText > columns,
	std::vector< int > widths )
{
	auto table { std::make_shared< cpptui::TableScrollable >() };
	table->columns = std::move( columns );
	table->col_widths = std::move( widths );
	table->selected_index = -1;
	return table;
}

static std::shared_ptr< cpptui::Border > framed( const std::string& title, std::shared_ptr< cpptui::Widget > content )
{
	auto border { std::make_shared< cpptui::Border >( cpptui::BorderStyle::Rounded ) };
	border->set_title( " " + title + " ", cpptui::Alignment::Left );
	border->add( std::move( content ) );
	return border;
}

static int visibleRows( const cpptui::TableScrollable& table )
{
	return std::max( table.height - 1, 1 );
}

static bool atTail( const cpptui::TableScrollable& table )
{
	return table.scroll_offset + visibleRows( table ) >= static_cast< int >( table.rows.size() );
}

static void settleScroll( cpptui::TableScrollable& table, const bool follow_tail )
{
	const auto last_offset { std::max( static_cast< int >( table.rows.size() ) - visibleRows( table ), 0 ) };
	table.scroll_offset = follow_tail ? last_offset : std::min( table.scroll_offset, last_offset );
}

struct StatusWidgets
{
	std::shared_ptr< cpptui::Label > summary {};
	std::shared_ptr< cpptui::TableScrollable > runs {};
	std::shared_ptr< cpptui::TableScrollable > lanes {};
	std::shared_ptr< cpptui::TableScrollable > requests {};
	std::shared_ptr< cpptui::TableScrollable > logs {};
	std::size_t settled_runs {};
	std::size_t history {};
	std::string notice {};
	RunStatus::Clock::time_point notice_until {};
};

static void showNotice( StatusWidgets& widgets, std::string notice )
{
	widgets.notice = std::move( notice );
	widgets.notice_until = RunStatus::Clock::now() + notice_duration;
}

static void copySelectedLog( StatusWidgets& widgets )
{
	const auto& table { *widgets.logs };
	const auto index { table.selected_index };
	if ( index < 0 )
	{
		showNotice( widgets, "click a log line to select it first" );
		return;
	}


	if ( index >= static_cast< int >( table.rows.size() ) ) return;

	cpptui::copy_to_clipboard( table.rows[ static_cast< std::size_t >( index ) ].front().plain_text() );
	showNotice( widgets, "copied 1 log line" );
}

static void copyLog( StatusWidgets& widgets )
{
	std::string text {};
	for ( const auto& row : widgets.logs->rows )
	{
		text += row.front().plain_text();
		text += '\n';
	}

	cpptui::copy_to_clipboard( text );
	showNotice( widgets, std::format( "copied {} log lines", widgets.logs->rows.size() ) );
}

static void refreshRuns( StatusWidgets& widgets, const RunStatus::Snapshot& snapshot )
{
	const auto now { RunStatus::Clock::now() };
	auto& table { *widgets.runs };
	const bool following { atTail( table ) };
	table.rows.resize( snapshot.first_run );
	for ( const auto& run : snapshot.runs )
	{
		const auto elapsed { run.ended.value_or( now ) - run.started };
		const auto url { run.error.empty() ? run.url : run.url + "  (" + run.error + ")" };
		table.rows.push_back( { cpptui::StyledText { std::to_string( table.rows.size() + 1 ) },
		                        stageText( run.stage ),
		                        cpptui::StyledText { run.parser },
		                        cpptui::StyledText { run.url_class },
		                        cpptui::StyledText { formatDuration( elapsed ) },
		                        cpptui::StyledText { url } } );
	}

	widgets.settled_runs = snapshot.settled_runs;
	settleScroll( table, following );
}

static void refreshNetwork( StatusWidgets& widgets, network::NetworkStatus network, const RunStatus::Snapshot& snapshot )
{
	std::ranges::sort( network.lanes, {}, &network::NetworkStatus::Lane::key );
	std::vector< std::vector< cpptui::StyledText > > lane_rows {};
	for ( const auto& lane : network.lanes )
	{
		lane_rows.push_back( { cpptui::StyledText { lane.key },
		                       cpptui::StyledText { formatPolicy( lane.policy ) },
		                       cpptui::StyledText { std::to_string( lane.active ) },
		                       cpptui::StyledText { std::to_string( lane.queued ) },
		                       laneState( lane, network ) } );
	}

	widgets.lanes->rows = std::move( lane_rows );
	settleScroll( *widgets.lanes, false );

	auto& table { *widgets.requests };
	const bool following { atTail( table ) };
	table.rows.resize( widgets.history );
	for ( const auto& transfer : snapshot.requests ) table.rows.push_back( transferRow( transfer, network.taken ) );

	widgets.history = table.rows.size();
	std::ranges::sort(
		network.transfers,
		[]( const auto& left, const auto& right )
		{ return std::tie( left.state, left.since ) < std::tie( right.state, right.since ); } );
	for ( const auto& transfer : network.transfers ) table.rows.push_back( transferRow( transfer, network.taken ) );

	settleScroll( table, following );
}

static void refreshLogs( StatusWidgets& widgets, const RunStatus::Snapshot& snapshot )
{
	auto& table { *widgets.logs };
	const bool following { atTail( table ) };
	for ( const auto& line : snapshot.logs ) table.rows.push_back( { logText( line ) } );

	settleScroll( table, following );
}

static void refreshSummary( StatusWidgets& widgets, const RunStatus::Snapshot& snapshot )
{
	auto state { std::string { "running" } };
	if ( snapshot.exit_code )
		state = std::format( "finished with exit code {}, press q to quit", *snapshot.exit_code );

	if ( RunStatus::Clock::now() < widgets.notice_until ) state += "  |  " + widgets.notice;

	const auto open_done { std::ranges::count_if( snapshot.runs, []( const auto& run ) { return run.ended.has_value(); } ) };
	const auto done { snapshot.first_run + static_cast< std::size_t >( open_done ) };
	const auto running { snapshot.runs.size() - static_cast< std::size_t >( open_done ) };
	widgets.summary->set_text(
		std::format(
			" {}  |  URLs {} done, {} running, {} queued  |  imports {}  |  {}",
			formatDuration( RunStatus::Clock::now() - snapshot.started ),
			done,
			running,
			snapshot.queued,
			snapshot.imports,
			state ) );
}

static void refresh( StatusWidgets& widgets, const RunStatus& status )
{
	const auto snapshot { status.snapshot(
		{ .runs = widgets.settled_runs, .logs = widgets.logs->rows.size(), .requests = widgets.history } ) };
	refreshSummary( widgets, snapshot );
	refreshRuns( widgets, snapshot );
	refreshNetwork( widgets, network::ctx()->status(), snapshot );
	refreshLogs( widgets, snapshot );
}

void runStatusView( const RunStatus& status )
{
	cpptui::App app;
	cpptui::Theme::set_theme( cpptui::Theme::Dark() );

	StatusWidgets widgets {
		.summary = std::make_shared< cpptui::Label >( "" ),
		.runs = makeTable( { "#", "Stage", "Parser", "Class", "Time", "URL" }, { 4, 12, 14, 14, 8, 10 } ),
		.lanes = makeTable( { "Lane", "Limit", "Active", "Queued", "State" }, { 22, 22, 7, 7, 10 } ),
		.requests = makeTable( { "State", "Lane", "Progress", "Time", "Speed", "URL" }, { 11, 22, 44, 8, 13, 10 } ),
		.logs = makeTable( { "Log" }, {} ),
	};
	widgets.summary->fixed_height = 1;

	auto top { std::make_shared< cpptui::Horizontal >() };
	top->fixed_height = 12;
	top->add( framed( "Parser runs", widgets.runs ) );
	top->add( framed( "Host lanes", widgets.lanes ) );

	auto shortcuts { std::make_shared< cpptui::ShortcutBar >() };
	shortcuts->fixed_height = 1;
	shortcuts->add( "q", "Quit" );
	shortcuts->add( "Tab", "Focus pane" );
	shortcuts->add( "Up/Down", "Scroll" );
	shortcuts->add( "c", "Copy selected log line" );
	shortcuts->add( "C", "Copy whole log" );

	auto root { std::make_shared< cpptui::Vertical >() };
	root->add( widgets.summary );
	root->add( top );
	root->add( framed( "Requests", widgets.requests ) );
	root->add( framed( "Log", widgets.logs ) );
	root->add( shortcuts );

	app.register_exit_key( 'q' );
	app.register_exit_key( 'Q' );
	app.register_key( 'c', [ &widgets ] { copySelectedLog( widgets ); } );
	app.register_key( 'C', [ &widgets ] { copyLog( widgets ); } );
	widgets.logs->on_submit = [ &widgets ]( int ) { copySelectedLog( widgets ); };
	refresh( widgets, status );
	app.add_timer( refresh_interval_ms, [ &widgets, &status ] { refresh( widgets, status ); } );
	app.run( root );
}

} // namespace idhan::downloader::tester
