#include "PTRFlattenWorker.hpp"

#include <QLocale>
#include <QLockFile>

#include <spdlog/spdlog.h>

#include <utility>

#include "ptr/flatten/RunFlatten.hpp"

namespace idhan::hydrus::ptr
{

PTRFlattenWorker::PTRFlattenWorker(
	std::filesystem::path ptr_directory,
	std::filesystem::path output_directory,
	const FlattenOptions options,
	QObject* parent ) :
  QObject( parent ),
  QRunnable(),
  m_ptr_directory( std::move( ptr_directory ) ),
  m_output_directory( std::move( output_directory ) ),
  m_options( options )
{
	setAutoDelete( false );

	qRegisterMetaType< FlattenLiveStats >( "idhan::hydrus::ptr::FlattenLiveStats" );
}

PTRFlattenWorker::~PTRFlattenWorker() = default;

void PTRFlattenWorker::run()
{
	spdlog::info( "PTR flatten worker started: {} -> {}", m_ptr_directory.string(), m_output_directory.string() );

	std::error_code ec;
	std::filesystem::create_directories( m_output_directory, ec );
	if ( ec )
	{
		emit finished( false, QString::fromStdString( ec.message() ) );
		return;
	}
	QLockFile lock( QString::fromStdString( ( m_output_directory / COMPACT_LOCK_FILENAME ).string() ) );
	lock.setStaleLockTime( 0 );
	if ( !lock.tryLock() )
	{
		emit finished( false, "Cannot lock the compact directory. Check permissions and active imports or flattens." );
		return;
	}

	FlattenCallbacks callbacks {};

	callbacks.cancelled = [ this ] { return m_cancelled.load(); };

	callbacks.statsUpdated = [ this ]( const FlattenLiveStats& stats ) { emit statsUpdated( stats ); };

	const auto outcome = runFlatten( m_ptr_directory, m_output_directory, callbacks, m_options );
	lock.unlock();
	if ( outcome.cancelled )
	{
		emit finished( false, "Cancelled" );
		return;
	}

	if ( !outcome.success )
	{
		emit finished( false, QString::fromStdString( outcome.message ) );
		return;
	}
	const auto& stats = outcome.manifest.stats;
	const auto number = []( std::uint64_t count ) { return QLocale().toString( static_cast< qulonglong >( count ) ); };
	if ( stats.skipped_files || stats.skipped_missing_definitions )
	{
		emit finished(
			true,
			QString( "Completed with gaps — %1 skipped files, %2 missing definitions" )
				.arg( number( stats.skipped_files ), number( stats.skipped_missing_definitions ) ) );
		return;
	}
	emit finished( true, QString( "Ready to import — %1 mappings" ).arg( number( stats.mappings_after_collapse ) ) );
}

} // namespace idhan::hydrus::ptr
