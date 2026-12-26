#include "PTRImportWidget.hpp"

#include <QDialog>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QLockFile>
#include <QPlainTextEdit>
#include <QPromise>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QStyle>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <filesystem>
#include <stdexcept>

#include "PTRHistoryModel.hpp"
#include "PTRWidgetStyle.hpp"
#include "ptr/flatten/Manifest.hpp"
#include "ptr/flatten/TagSearch.hpp"
#include "ui_PTRImportWidget.h"

using idhan::hydrus::ptr::ImportStep;
using idhan::hydrus::ptr::PTRHistoryEntry;
using idhan::hydrus::ptr::PTRImportWorker;

using ptrui::emphasize;
using ptrui::number;
using ptrui::progressText;

namespace
{

struct SearchResult
{
	QStringList tags;
	QString error;
};

void searchTags(
	QPromise< SearchResult >& promise,
	const QString& source,
	const std::array< std::byte, idhan::hydrus::ptr::SHA256_BYTES >& digest )
{
	using namespace idhan::hydrus::ptr;
	SearchResult result;
	try
	{
		const auto directory = std::filesystem::path( source.toStdString() );
		QLockFile lock( QString::fromStdString( ( directory / COMPACT_LOCK_FILENAME ).string() ) );
		lock.setStaleLockTime( 0 );
		if ( !lock.tryLock() )
			throw std::runtime_error(
				"Cannot lock the compact directory. Check permissions and active imports or flattens." );

		const auto tags = findCompactTags(
			directory,
			digest,
			[ & ]( std::size_t done, std::size_t total )
			{
				if ( promise.isCanceled() ) return false;
				if ( !done ) promise.setProgressRange( 0, static_cast< int >( total ) + 1 );
				const auto status = done == total ?
				                        QObject::tr( "Reading tag names…" ) :
				                        QObject::tr( "Searching chunk %1 of %2…" ).arg( done + 1 ).arg( total );
				promise.setProgressValueAndText( static_cast< int >( done ) + 1, status );
				return true;
			} );
		if ( !tags ) return;
		for ( const auto& tag : *tags ) result.tags.append( QString::fromStdString( tag ) );
	}
	catch ( const std::exception& e )
	{
		result.error = QString::fromUtf8( e.what() );
	}
	promise.addResult( std::move( result ) );
}

void showTagSearch( QWidget* parent, const QString& source )
{
	QDialog dialog( parent );
	dialog.setWindowTitle( QObject::tr( "Find PTR tags by SHA256" ) );
	dialog.resize( 680, 440 );
	auto* layout = new QVBoxLayout( &dialog );
	auto* row = new QHBoxLayout;
	auto* input = new QLineEdit;
	input->setPlaceholderText( QObject::tr( "SHA256 (64 hexadecimal characters)" ) );
	auto* search = new QPushButton( QObject::tr( "Search" ) );
	search->setDefault( true );
	row->addWidget( input );
	row->addWidget( search );
	layout->addLayout( row );
	auto* status = new QLabel( QObject::tr( "Shows direct tags only. Removed tags are excluded." ) );
	status->setTextFormat( Qt::PlainText );
	status->setWordWrap( true );
	layout->addWidget( status );
	auto* output = new QPlainTextEdit;
	output->setReadOnly( true );
	layout->addWidget( output );

	QObject::connect( input, &QLineEdit::textEdited, output, &QPlainTextEdit::clear );
	QObject::connect( input, &QLineEdit::textEdited, status, &QLabel::clear );

	QFutureWatcher< SearchResult > watcher;
	QObject::connect( &watcher, &QFutureWatcherBase::progressTextChanged, status, &QLabel::setText );
	QObject::connect(
		&watcher,
		&QFutureWatcherBase::finished,
		&dialog,
		[ & ]
		{
			input->setEnabled( true );
			search->setEnabled( true );
			search->setText( QObject::tr( "Search" ) );
			if ( watcher.isCanceled() )
			{
				status->setText( QObject::tr( "Search cancelled" ) );
				return;
			}
			const auto result = watcher.result();
			if ( !result.error.isEmpty() )
			{
				status->setText( result.error );
				return;
			}
			status->setText(
				result.tags.isEmpty() ?
					QObject::tr( "No active tags found for this SHA256." ) :
					QObject::tr( "Active tags found: %1" ).arg( result.tags.size() ) );
			output->setPlainText( result.tags.join( '\n' ) );
		} );
	QObject::connect(
		search,
		&QPushButton::clicked,
		&dialog,
		[ & ]
		{
			if ( !input->isEnabled() )
			{
				watcher.cancel();
				search->setEnabled( false );
				return;
			}
			output->clear();
			const auto digest = idhan::hydrus::ptr::decodeSha256Hex( input->text().trimmed().toStdString() );
			if ( !digest )
			{
				status->setText( QObject::tr( "Enter exactly 64 hexadecimal characters." ) );
				return;
			}
			input->setEnabled( false );
			search->setText( QObject::tr( "Cancel" ) );
			status->setText( QObject::tr( "Reading manifest…" ) );
			watcher.setFuture( QtConcurrent::run( searchTags, source, *digest ) );
		} );
	dialog.exec();
	watcher.cancel();
}

} // namespace

PTRImportWidget::PTRImportWidget( QWidget* parent ) :
  QWidget( parent ),
  ui( new Ui::PTRImportWidget ),
  m_history_model( new PTRHistoryModel( this ) )
{
	ui->setupUi( this );
	ui->relationshipRow->hide();
	for ( auto* label : { ui->sourceTag, ui->targetTag } )
	{
		label->setTextFormat( Qt::PlainText );
		label->setSizePolicy( QSizePolicy::Ignored, QSizePolicy::Preferred );
		label->setWordWrap( true );
		emphasize( label, 1 );
	}
	ptrui::apply( this, ui->importButton, ui->statusLabel );
	ui->corpusNoteLabel->setTextFormat( Qt::PlainText );
	ui->warningLabel->setStyleSheet(
		"QLabel { background: palette(base); border-left: 4px solid #d89b27; padding: 6px; }" );
	ui->warningLabel->hide();
	emphasize( ui->sourceLabel, 0 );

	emphasize( ui->historyLabel, 1 );
	for ( auto* label : { ui->recordsValue, ui->mappingsValue, ui->parentsValue, ui->aliasesValue } )
		emphasize( label, 3 );

	auto* table = ui->historyView;
	table->setModel( m_history_model );
	table->verticalHeader()->setDefaultSectionSize( fontMetrics().height() + 14 );
	auto* header = table->horizontalHeader();
	header->setSectionResizeMode( QHeaderView::Stretch );
	header->setMinimumSectionSize( fontMetrics().horizontalAdvance( "Relationships" ) + 16 );
	table->setHorizontalScrollMode( QAbstractItemView::ScrollPerPixel );
	ui->mappingsPanel->setToolTip( tr( "Additions and removals in completed steps this run" ) );
	m_timer.setInterval( 1000 );
	connect( &m_timer, &QTimer::timeout, this, &PTRImportWidget::updateTiming );
	connect( ui->selectDirectory, &QToolButton::clicked, this, &PTRImportWidget::onSelectDirectory );
	connect(
		ui->directoryPath,
		&QLineEdit::textChanged,
		this,
		[ this ]
		{
			if ( m_importing ) return;
			resetRun();
			updateCorpusNote();
		} );
	connect(
		ui->lookupButton, &QPushButton::clicked, this, [ this ] { showTagSearch( this, ui->directoryPath->text() ); } );
	connect( ui->importButton, &QPushButton::clicked, this, &PTRImportWidget::onImport );
	connect( ui->cancelButton, &QPushButton::clicked, this, &PTRImportWidget::onCancel );
	setDirectory( QStandardPaths::writableLocation( QStandardPaths::DownloadLocation ) + "/ptrfiles" );
}

PTRImportWidget::~PTRImportWidget()
{
	if ( m_worker )
	{
		m_worker->requestCancel();
		m_worker->disconnect();
		m_pool.waitForDone();
	}
	delete ui;
}

void PTRImportWidget::setDirectory( const QString& path )
{
	if ( m_importing ) return;
	if ( path == ui->directoryPath->text() )
	{
		resetRun();
		updateCorpusNote();
	}
	else
		ui->directoryPath->setText( path );
}

void PTRImportWidget::setRunning( bool running )
{
	m_importing = running;
	ui->directoryPath->setReadOnly( running );
	ui->directoryPath->setClearButtonEnabled( !running );
	ui->selectDirectory->setEnabled( !running );
	ui->storedFilesOnly->setEnabled( !running );
	ui->lookupButton->setEnabled( m_compact && !running );
	ui->importButton->setVisible( !running );
	ui->importButton->setEnabled( !running && !ui->directoryPath->text().isEmpty() );
	ui->cancelButton->setVisible( running );
	ui->cancelButton->setEnabled( running );
}

void PTRImportWidget::resetRun()
{
	m_cancelled = false;
	m_compact = false;
	m_relationships_pending = false;
	m_relationships_done = false;
	ui->warningLabel->hide();
	ui->warningLabel->clear();
	ui->corpusNoteLabel->setToolTip( {} );
	m_resumed = 0;
	m_records = m_mappings = m_parents = m_aliases = 0;
	m_history_model->clear();
	ui->historyStack->setCurrentWidget( ui->emptyHistory );
	ui->emptyHistory->setText( tr( "Completed steps will appear here." ) );
	ui->historyCount->clear();
	ui->clockLabel->setText( tr( "Elapsed  0:00:00" ) );
	ui->overallTitle->setText( tr( "Overall" ) );
	ui->relationshipRow->hide();
	ui->statusLabel->setText( tr( "Ready to import" ) );
	ui->fileCountLabel->setText( "—" );
	ui->batchTitle->setText( tr( "Current step" ) );
	ui->requestLabel->hide();
	ui->batchCountLabel->setText( "—" );
	for ( auto* bar : { ui->progressBar, ui->subProgressBar } )
	{
		bar->setRange( 0, 100 );
		bar->setValue( 0 );
	}
	setRunning( false );
	updateTotals();
}

void PTRImportWidget::updateCorpusNote()
{
	const auto source = ui->directoryPath->text();
	ui->corpusNoteLabel->setText( tr( "Choose downloaded PTR updates or a flattened directory." ) );
	if ( source.isEmpty() )
	{
		ui->statusLabel->setText( tr( "Choose an import source" ) );
		return;
	}
	const std::filesystem::path path( source.toStdString() );
	std::error_code error;
	if ( !std::filesystem::exists( path / idhan::hydrus::ptr::MANIFEST_FILENAME, error ) ) return;
	try
	{
		const auto manifest = idhan::hydrus::ptr::readManifest( path );
		m_compact = true;
		ui->lookupButton->setEnabled( true );
		m_relationships_pending = !manifest.relations_file.empty();
		ui->corpusNoteLabel->setText(
			tr( "Flattened   ·   %1 chunks%2   ·   %3 tags   ·   %4 mappings   ·   %5" )
				.arg(
					QLocale().toString( static_cast< qulonglong >( manifest.chunks.size() ) ),
					m_relationships_pending ? tr( " + relationships" ) : QString {},
					number( manifest.stats.used_tags ),
					QLocale().toString( static_cast< qulonglong >( manifest.stats.mappings_after_collapse ) ),
					manifest.discard_terminal_deletes ? tr( "Tag additions only" ) : tr( "Includes tag removals" ) ) );
		ui->overallTitle->setText( tr( "Overall" ) );
		const bool removals = !manifest.discard_terminal_deletes && manifest.stats.terminal_deletes != 0;
		const auto steps = manifest.chunks.size() * ( removals ? 2 : 1 ) + m_relationships_pending;
		onFileProcessed( 0, static_cast< int >( steps ) );
		updateTotals();
	}
	catch ( const std::exception& e )
	{
		ui->statusLabel->setText( tr( "Cannot read the compact manifest" ) );
		ui->corpusNoteLabel->setText( QString::fromUtf8( e.what() ) );
		ui->importButton->setEnabled( false );
	}
}

void PTRImportWidget::onSelectDirectory()
{
	const auto dir = QFileDialog::getExistingDirectory(
		this,
		tr( "Select PTR directory" ),
		ui->directoryPath->text(),
		QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks );
	if ( !dir.isEmpty() ) setDirectory( dir );
}

void PTRImportWidget::onImport()
{
	const auto dir = ui->directoryPath->text();
	if ( m_importing || dir.isEmpty() ) return;
	resetRun();
	updateCorpusNote();
	if ( !ui->importButton->isEnabled() ) return;
	setRunning( true );
	m_elapsed.start();
	m_timer.start();
	ui->emptyHistory->setText( tr( "Waiting for the first completed step…" ) );
	onProgress( tr( "Loading metadata…" ) );
	m_worker = std::make_unique< PTRImportWorker >( dir.toStdString(), ui->storedFilesOnly->isChecked() );
	auto* worker = m_worker.get();
	connect(
		worker,
		&PTRImportWorker::warningsUpdated,
		this,
		[ this ]( qint64 count, const QString& latest )
		{
			ui->warningLabel->setText( tr( "Warnings: %1   ·   Latest: %2" ).arg( number( count ), latest ) );
			ui->warningLabel->show();
		} );
	connect( worker, &PTRImportWorker::progress, this, &PTRImportWidget::onProgress );
	connect( worker, &PTRImportWorker::subProgress, this, &PTRImportWidget::onSubProgress );
	connect(
		worker,
		&PTRImportWorker::indexProgress,
		this,
		[ this ]( int current, int total )
		{
			showStep(
				current,
				total,
				tr( "Indexing tag dictionary locally" ),
				tr( "Tags indexed" ),
				tr( "Preparing local lookups. Only tags needed by each step will be requested." ) );
		} );
	connect( worker, &PTRImportWorker::tagProgress, this, &PTRImportWidget::onTagProgress );
	connect( worker, &PTRImportWorker::compactPlan, this, &PTRImportWidget::showPlan );
	connect(
		worker,
		&PTRImportWorker::relationshipsStarted,
		this,
		[ this ]
		{
			ui->parentsValue->setText( tr( "In progress" ) );
			ui->aliasesValue->setText( tr( "In progress" ) );
		} );
	connect( worker, &PTRImportWorker::fileProcessed, this, &PTRImportWidget::onFileProcessed );
	connect( worker, &PTRImportWorker::updateCompleted, this, &PTRImportWidget::onUpdateCompleted );
	connect( worker, &PTRImportWorker::finished, this, &PTRImportWidget::onImportFinished );
	m_pool.start( worker );
}

void PTRImportWidget::showPlan( int chunks, bool hasRelationships, int resumed, bool relationshipsDone )
{
	m_compact = true;
	m_resumed = resumed;
	m_relationships_pending = hasRelationships && !relationshipsDone;
	m_relationships_done = relationshipsDone;
	if ( !hasRelationships )
		ui->corpusNoteLabel->setToolTip( tr( "This import contains only record mappings." ) );
	else if ( !chunks )
		ui->corpusNoteLabel->setToolTip( tr( "This import contains only parents and aliases." ) );
	else
		ui->corpusNoteLabel->setToolTip(
			tr( "All deletions run first, followed by parent and alias additions, then record mapping additions." ) );

	if ( resumed )
		ui->corpusNoteLabel->setText(
			ui->corpusNoteLabel->text() + tr( "   ·   %1 steps already imported" ).arg( number( resumed ) ) );
	updateTotals();
}

void PTRImportWidget::onCancel()
{
	if ( !m_importing || m_cancelled ) return;
	m_cancelled = true;
	ui->cancelButton->setEnabled( false );
	ui->relationshipRow->hide();
	ui->statusLabel->setText( tr( "Cancelling after pending requests…" ) );
	m_worker->requestCancel();
}

void PTRImportWidget::onProgress( const QString& status )
{
	if ( m_cancelled ) return;
	ui->relationshipRow->hide();
	ui->statusLabel->setText( status );
	ui->batchTitle->setText( tr( "Current step" ) );
	ui->requestLabel->hide();
	ui->batchCountLabel->setText( "—" );
	ui->subProgressBar->setRange( 0, 100 );
	ui->subProgressBar->setValue( 0 );
}

void PTRImportWidget::onSubProgress(
	int current,
	int total,
	const QString& status,
	const QString& path,
	const QString& source,
	const QString& target )
{
	const bool relationship = !source.isEmpty() || !target.isEmpty();
	showStep(
		current,
		total,
		status,
		relationship ? tr( "Pairs completed" ) : tr( "Batches completed" ),
		QStringLiteral( "POST " ) + path,
		source,
		target );
}

void PTRImportWidget::onTagProgress(
	int resolved,
	int total,
	const QString& status,
	qint64 requests,
	qint64 submitted,
	qint64 cached,
	qint64 last_size )
{
	auto details = tr( "%1 tag requests submitted   ·   %2 tags sent   ·   %3 cache hits" )
	                   .arg( number( requests ), number( submitted ), number( cached ) );
	if ( requests )
		details += tr( "   ·   Tags in last request: %1" ).arg( number( last_size ) );
	else if ( resolved == total )
		details = tr( "%1 cache hits   ·   No request needed" ).arg( number( cached ) );
	showStep( resolved, total, status, tr( "Tags checked" ), details );
}

void PTRImportWidget::showStep(
	int current,
	int total,
	const QString& status,
	const QString& unit,
	const QString& details,
	const QString& source,
	const QString& target )
{
	if ( m_cancelled ) return;
	// Let long underscore-separated names wrap without changing the original tag.
	const auto showTag = []( QLabel* label, QString name )
	{
		label->setToolTip( name.toHtmlEscaped() );
		label->setText( name.replace( "_", "_\u200b" ) );
	};
	showTag( ui->sourceTag, source );
	showTag( ui->targetTag, target );
	ui->relationshipRow->setVisible( !source.isEmpty() || !target.isEmpty() );
	ui->statusLabel->setText( status );
	ui->batchTitle->setText( unit );
	ui->requestLabel->setText( details );
	ui->requestLabel->show();
	ui->batchCountLabel->setText( progressText( current, total ) );
	ui->subProgressBar->setRange( 0, total );
	ui->subProgressBar->setValue( current );
}

void PTRImportWidget::onFileProcessed( int current, int total )
{
	ui->overallTitle->setText( m_compact ? tr( "Import steps" ) : tr( "Overall files" ) );
	ui->fileCountLabel->setText( progressText( current, total ) );
	ui->progressBar->setRange( 0, std::max( 1, total ) );
	ui->progressBar->setValue( current );
}

void PTRImportWidget::updateTiming()
{
	const auto seconds = m_elapsed.elapsed() / 1000;
	auto text = tr( "Elapsed  %1" ).arg( ptrui::durationText( seconds ) );
	if ( seconds && m_records ) text += tr( "    ·    %1 records/s" ).arg( number( m_records / seconds ) );
	if ( m_importing && m_compact && seconds >= 5 && !m_cancelled )
	{
		const auto finished = ui->progressBar->value() - m_resumed;
		const auto left = ui->progressBar->maximum() - ui->progressBar->value();
		if ( finished > 0 && left > 0 )
		{
			const auto minutes = ( seconds * left / finished + 59 ) / 60;
			if ( minutes > 0 ) text += tr( "    ·    ~%1h %2m left" ).arg( minutes / 60 ).arg( minutes % 60 );
		}
	}
	ui->clockLabel->setText( text );
}

void PTRImportWidget::updateTotals()
{
	ui->recordsValue->setText( number( m_records ) );
	ui->mappingsValue->setText( number( m_mappings ) );
	if ( m_relationships_done )
	{
		ui->parentsValue->setText( tr( "Imported" ) );
		ui->aliasesValue->setText( tr( "Imported" ) );
		return;
	}
	const auto pending = m_importing ? tr( "Queued" ) : tr( "Pending" );
	ui->parentsValue->setText( m_relationships_pending ? pending : number( m_parents ) );
	ui->aliasesValue->setText( m_relationships_pending ? pending : number( m_aliases ) );
}

void PTRImportWidget::onUpdateCompleted( const PTRHistoryEntry& entry )
{
	const auto& stats = entry.stats;
	m_records += stats.records_created;
	m_mappings += qint64( stats.mappings_added ) + stats.mappings_removed;
	m_parents += qint64( stats.parents_added ) + stats.parents_removed;
	m_aliases += qint64( stats.aliases_added ) + stats.aliases_removed;
	if ( entry.step == ImportStep::Relationships ) m_relationships_pending = false;
	updateTotals();
	auto* table = ui->historyView;
	if ( !m_history_model->rowCount() )
	{
		table->setColumnHidden( PTRHistoryModel::FileCount, entry.step != ImportStep::Update );
		ui->historyStack->setCurrentWidget( table );
	}
	const bool follow = table->verticalScrollBar()->value() == 0;
	m_history_model->addEntry( entry );
	if ( follow ) table->scrollToTop();
	ui->historyCount->setText( tr( "·   %1 completed this run" ).arg( number( m_history_model->rowCount() ) ) );
	updateTiming();
}

void PTRImportWidget::onImportFinished( bool success, const QString& message )
{
	m_pool.waitForDone();
	m_timer.stop();
	setRunning( false );
	updateTiming();
	ui->relationshipRow->hide();
	ui->statusLabel->setText( message );
	if ( success )
	{
		ui->progressBar->setRange( 0, 100 );
		ui->progressBar->setValue( 100 );
		if ( !m_history_model->rowCount() )
			ui->emptyHistory->setText(
				m_resumed ? tr( "All steps were already imported." ) : tr( "No changes to import." ) );
	}
	else
	{
		if ( !m_history_model->rowCount() ) ui->emptyHistory->setText( tr( "No steps completed this run." ) );
		if ( m_relationships_pending )
		{
			ui->parentsValue->setText( tr( "Pending" ) );
			ui->aliasesValue->setText( tr( "Pending" ) );
		}
	}
	ui->subProgressBar->setRange( 0, 100 );
	ui->subProgressBar->setValue( success ? 100 : 0 );
	ui->requestLabel->hide();
	ui->batchTitle->setText( tr( "Current step" ) );
	ui->batchCountLabel->setText( success ? tr( "Complete" ) : tr( "Stopped" ) );
}
