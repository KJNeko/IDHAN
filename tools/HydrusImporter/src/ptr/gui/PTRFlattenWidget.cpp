#include "PTRFlattenWidget.hpp"

#include <QFileDialog>
#include <QLocale>
#include <QStandardPaths>
#include <QThreadPool>

#include <filesystem>

#include "PTRWidgetStyle.hpp"
#include "ptr/PTRFlattenWorker.hpp"
#include "ptr/flatten/ParallelFor.hpp"
#include "ptr/flatten/RunFlatten.hpp"
#include "ui_PTRFlattenWidget.h"

PTRFlattenWidget::PTRFlattenWidget( QWidget* parent ) : QWidget( parent ), ui( new Ui::PTRFlattenWidget )
{
	ui->setupUi( this );
	ui->workers->setSpecialValueText( tr( "Automatic (%1)" ).arg( idhan::hydrus::ptr::defaultWorkerCount() ) );

	ptrui::apply( this, ui->flattenButton, ui->statusLabel );
	ui->paths->setContentsMargins( 0, 0, 0, 0 );
	ui->settings->setStyleSheet( "QGroupBox#settings {border: none; margin:0; padding:0;}" );
	ptrui::emphasize( ui->sourceLabel, 0 );
	ptrui::emphasize( ui->outputLabel, 0 );
	const auto width = std::max( ui->sourceLabel->sizeHint().width(), ui->outputLabel->sizeHint().width() );
	ui->sourceLabel->setMinimumWidth( width );
	ui->outputLabel->setMinimumWidth( width );
	for ( auto* value :
	      { ui->eventsScannedValue, ui->chainsCollapsedValue, ui->recordsFlattenedValue, ui->chunksWrittenValue } )
		ptrui::emphasize( value, 3 );
	ui->chainsCollapsedPanel->setToolTip(
		tr( "Events superseded by later changes, discarded removals and unresolved mappings." ) );
	connect( &m_timer, &QTimer::timeout, this, &PTRFlattenWidget::updateTiming );
	connect( ui->keepTerminalDeletes, &QCheckBox::toggled, this, &PTRFlattenWidget::resetStats );
	connect( ui->sourcePath, &QLineEdit::textChanged, this, &PTRFlattenWidget::onSourceEdited );
	connect( ui->outputPath, &QLineEdit::textChanged, this, &PTRFlattenWidget::resetStats );
	setDirectory( QStandardPaths::writableLocation( QStandardPaths::DownloadLocation ) + "/ptrfiles" );
	connect( ui->selectSource, &QToolButton::clicked, this, &PTRFlattenWidget::onSelectSource );
	connect( ui->selectOutput, &QToolButton::clicked, this, &PTRFlattenWidget::onSelectOutput );
	connect( ui->flattenButton, &QPushButton::clicked, this, &PTRFlattenWidget::onFlatten );
	connect( ui->cancelButton, &QPushButton::clicked, this, &PTRFlattenWidget::onCancel );

	connect(
		ui->outputPath,
		&QLineEdit::textEdited,
		this,
		[ this ] { m_output_overridden = !ui->outputPath->text().isEmpty(); } );
}

QString PTRFlattenWidget::defaultOutputFor( const QString& source )
{
	if ( source.isEmpty() ) return {};
	return QString::fromStdString(
		( std::filesystem::path( source.toStdString() ) / idhan::hydrus::ptr::COMPACT_SUBDIRECTORY ).string() );
}

PTRFlattenWidget::~PTRFlattenWidget()
{
	if ( m_worker )
	{
		m_worker->requestCancel();
		m_worker->disconnect();
		m_pool.waitForDone();
	}
	delete ui;
}

void PTRFlattenWidget::setDirectory( const QString& path )
{
	if ( m_flattening ) return;
	ui->sourcePath->setText( path );
}

void PTRFlattenWidget::onSourceEdited( const QString& path )
{
	if ( !m_output_overridden ) ui->outputPath->setText( defaultOutputFor( path ) );
	resetStats();
}

void PTRFlattenWidget::onSelectSource()
{
	const QString dir = QFileDialog::getExistingDirectory(
		this, "Select PTR files directory", ui->sourcePath->text(), QFileDialog::ShowDirsOnly );
	if ( !dir.isEmpty() ) setDirectory( dir );
}

void PTRFlattenWidget::onSelectOutput()
{
	const QString dir = QFileDialog::getExistingDirectory(
		this, "Select output directory", ui->outputPath->text(), QFileDialog::ShowDirsOnly );
	if ( dir.isEmpty() ) return;

	ui->outputPath->setText( dir );
	m_output_overridden = true;
}

void PTRFlattenWidget::onFlatten()
{
	const auto source = ui->sourcePath->text();
	const auto output = ui->outputPath->text();
	if ( m_flattening || source.isEmpty() || output.isEmpty() ) return;

	resetStats();
	setRunning( true );
	m_elapsed.start();
	m_stage_time.start();
	m_timer.start( 1000 );
	ui->statusLabel->setText( tr( "Starting…" ) );
	const auto workers = static_cast< unsigned >( ui->workers->value() );
	const idhan::hydrus::ptr::FlattenOptions options {
		.scan_thread_count = workers,
		.collapse_thread_count = workers,
		.discard_terminal_deletes = !ui->keepTerminalDeletes->isChecked()
	};
	m_worker =
		std::make_unique< idhan::hydrus::ptr::PTRFlattenWorker >( source.toStdString(), output.toStdString(), options );

	connect(
		m_worker.get(), &idhan::hydrus::ptr::PTRFlattenWorker::statsUpdated, this, &PTRFlattenWidget::onStatsUpdated );
	connect( m_worker.get(), &idhan::hydrus::ptr::PTRFlattenWorker::finished, this, &PTRFlattenWidget::onFinishedSync );

	m_pool.start( m_worker.get() );
}

void PTRFlattenWidget::setRunning( bool running )
{
	m_flattening = running;
	ui->settings->setEnabled( !running );
	ui->workers->setEnabled( !running );
	ui->keepTerminalDeletes->setEnabled( !running );
	ui->flattenButton->setVisible( !running );
	ui->flattenButton->setEnabled( !running && !ui->sourcePath->text().isEmpty() && !ui->outputPath->text().isEmpty() );
	ui->cancelButton->setVisible( running );
	ui->cancelButton->setEnabled( running );
}

void PTRFlattenWidget::resetStats()
{
	if ( m_flattening ) return;
	setRunning( false );
	m_stats = {};
	m_stage = m_stats.stage;
	ui->statusLabel->setText( tr( "Ready to flatten" ) );
	ui->stageTitle->setText( tr( "Stage progress" ) );
	ui->stageCount->setText( "—" );
	ui->timing->setText( tr( "Elapsed  0:00:00" ) );
	ui->progressBar->setRange( 0, 100 );
	ui->progressBar->setValue( 0 );
	ui->terminalDeletesLabel->setText(
		ui->keepTerminalDeletes->isChecked() ? tr( "Final removals kept" ) : tr( "Final removals dropped" ) );
	for ( auto* value :
	      { ui->eventsScannedValue,
	        ui->recordsFlattenedValue,
	        ui->chainsCollapsedValue,
	        ui->chunksWrittenValue,
	        ui->terminalDeletesValue,
	        ui->terminalDeleteRecordsValue,
	        ui->skippedFilesValue,
	        ui->skippedMissingDefinitionsValue,
	        ui->definedTagsValue,
	        ui->unusedTagsValue } )
		value->setText( "—" );
}

void PTRFlattenWidget::onCancel()
{
	if ( m_worker ) m_worker->requestCancel();
	ui->cancelButton->setEnabled( false );
	ui->statusLabel->setText( "Cancelling…" );
}

void PTRFlattenWidget::updateTiming()
{
	auto text = tr( "Elapsed  %1" ).arg( ptrui::durationText( m_elapsed.elapsed() / 1000 ) );
	const auto ms = m_stage_time.elapsed();
	if ( m_flattening
	     && ( m_stage == idhan::hydrus::ptr::FlattenStage::Scan
	          || m_stage == idhan::hydrus::ptr::FlattenStage::Collapse )
	     && m_stats.total && ms >= 1000 && m_stats.completed && ui->cancelButton->isEnabled() )
	{
		const bool scan = m_stage == idhan::hydrus::ptr::FlattenStage::Scan;
		const auto count = scan ? m_stats.events_scanned : m_stats.records_flattened;
		const auto rate = count * 1000 / static_cast< qulonglong >( ms );
		text += tr( "    ·    %1 %2" ).arg( QLocale().toString( rate ), scan ? tr( "events/s" ) : tr( "records/s" ) );
		const auto left = static_cast< qint64 >( m_stats.total - m_stats.completed ) * ms
		                / static_cast< qint64 >( m_stats.completed ) / 1000;
		if ( left > 0 ) text += tr( "    ·    ~%1 left in stage" ).arg( ptrui::durationText( left ) );
	}
	ui->timing->setText( text );
}

void PTRFlattenWidget::onStatsUpdated( const idhan::hydrus::ptr::FlattenLiveStats& stats )
{
	const auto number = []( std::uint64_t n ) { return QLocale().toString( static_cast< qulonglong >( n ) ); };
	using idhan::hydrus::ptr::FlattenStage;
	if ( stats.stage != m_stage )
	{
		m_stage_time.restart();
		m_stage = stats.stage;
	}
	m_stats = stats;
	QString stage;
	switch ( stats.stage )
	{
		case FlattenStage::Metadata:
			stage = "1 / 5   Loading metadata";
			break;
		case FlattenStage::Scan:
			stage = "2 / 5   Scanning files";
			break;
		case FlattenStage::Collapse:
			stage = "3 / 5   Collapsing buckets";
			break;
		case FlattenStage::Relations:
			stage = "4 / 5   Writing relationships and tag dictionary";
			break;
		case FlattenStage::Publish:
			stage = "5 / 5   Publishing output";
			break;
	}
	ui->progressBar->setRange( 0, static_cast< int >( stats.total ) );
	ui->progressBar->setValue( static_cast< int >( stats.completed ) );
	ui->stageTitle->setText(
		stats.stage == FlattenStage::Scan ?
			tr( "Update files" ) :
		stats.stage == FlattenStage::Collapse ?
			tr( "Buckets" ) :
			tr( "Stage progress" ) );
	ui->stageCount->setText(
		stats.total ? ptrui::progressText( static_cast< int >( stats.completed ), static_cast< int >( stats.total ) ) :
					  tr( "Working…" ) );
	if ( ui->cancelButton->isEnabled() ) ui->statusLabel->setText( stage );
	updateTiming();

	ui->eventsScannedValue->setText( number( stats.events_scanned ) );
	ui->recordsFlattenedValue->setText( number( stats.records_flattened ) );
	ui->chainsCollapsedValue->setText( number( stats.chains_collapsed ) );
	ui->terminalDeletesValue->setText( number( stats.terminal_deletes ) );
	ui->terminalDeleteRecordsValue->setText( number( stats.terminal_delete_records ) );
	ui->chunksWrittenValue->setText( number( stats.chunks_written ) );
	ui->skippedFilesValue->setText( number( stats.skipped_files ) );
	ui->skippedMissingDefinitionsValue->setText( number( stats.skipped_missing_definitions ) );

	if ( stats.tags_counted )
	{
		ui->definedTagsValue->setText( number( stats.defined_tags ) );
		ui->unusedTagsValue->setText( number( stats.defined_tags - stats.used_tags ) );
	}
}

void PTRFlattenWidget::onFinishedSync( const bool success, const QString& message )
{
	m_pool.waitForDone();
	m_timer.stop();
	setRunning( false );
	updateTiming();
	if ( success || !ui->progressBar->maximum() )
	{
		ui->progressBar->setRange( 0, 100 );
		ui->progressBar->setValue( success ? 100 : 0 );
	}
	ui->stageTitle->setText( tr( "Stage progress" ) );
	ui->stageCount->setText( success ? tr( "5 / 5    100%" ) : tr( "Stopped" ) );
	ui->statusLabel->setText( message );
	if ( success ) emit outputDirectoryChanged( ui->outputPath->text() );
}
