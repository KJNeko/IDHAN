#include "PTRDownloadWidget.hpp"

#include <QFileDialog>
#include <QHeaderView>
#include <QStandardPaths>
#include <QTime>

#include "PTRWidgetStyle.hpp"
#include "ptr/PTRDownloader.hpp"
#include "ui_PTRDownloadWidget.h"

using idhan::hydrus::ptr::PTRDownloader;
using ptrui::number;

PTRDownloadWidget::PTRDownloadWidget( QWidget* parent ) : QWidget( parent ), ui( new Ui::PTRDownloadWidget )
{
	ui->setupUi( this );
	ptrui::apply( this, ui->downloadButton, ui->statusLabel );
	ptrui::emphasize( ui->sourceLabel, 0 );
	ptrui::emphasize( ui->activityLabel, 1 );
	for ( auto* label : { ui->updatesValue, ui->localValue, ui->downloadedValue, ui->failedValue } )
		ptrui::emphasize( label, 3 );

	auto* table = ui->historyView;
	table->verticalHeader()->setDefaultSectionSize( fontMetrics().height() + 14 );
	auto* header = table->horizontalHeader();
	header->setSectionResizeMode( QHeaderView::Fixed );
	header->setSectionResizeMode( 1, QHeaderView::Stretch );
	header->resizeSection( 0, fontMetrics().horizontalAdvance( "00:00:00" ) + 30 );
	header->resizeSection( 2, fontMetrics().horizontalAdvance( "999.99 MiB" ) + 28 );
	header->resizeSection( 3, fontMetrics().horizontalAdvance( "Already local" ) + 52 );
	table->setTextElideMode( Qt::ElideMiddle );
	connect( &m_timer, &QTimer::timeout, this, &PTRDownloadWidget::updateTiming );
	connect( ui->selectDirectory, &QToolButton::clicked, this, &PTRDownloadWidget::onSelectDirectory );
	connect(
		ui->directoryPath,
		&QLineEdit::textChanged,
		this,
		[ this ]( const QString& path )
		{
			reset();
			emit directoryChanged( path );
		} );
	connect( ui->downloadButton, &QPushButton::clicked, this, &PTRDownloadWidget::onDownload );
	connect(
		ui->cancelButton,
		&QPushButton::clicked,
		this,
		[ this ]
		{
			ui->cancelButton->setEnabled( false );
			ui->statusLabel->setText( tr( "Cancelling…" ) );
			m_downloader->cancel();
		} );
	ui->directoryPath->setText( QStandardPaths::writableLocation( QStandardPaths::DownloadLocation ) + "/ptrfiles" );
}

PTRDownloadWidget::~PTRDownloadWidget()
{
	if ( m_downloader ) m_downloader->disconnect( this );
	delete ui;
}

void PTRDownloadWidget::setRunning( bool running )
{
	m_downloading = running;
	ui->directoryPath->setEnabled( !running );
	ui->selectDirectory->setEnabled( !running );
	ui->downloadButton->setVisible( !running );
	ui->downloadButton->setEnabled( !running && !ui->directoryPath->text().isEmpty() );
	ui->cancelButton->setVisible( running );
	ui->cancelButton->setEnabled( running );
}

void PTRDownloadWidget::reset()
{
	setRunning( false );
	m_queued = m_local = m_processed = m_saved = m_failed = 0;
	m_received = m_bytes = 0;
	ui->historyView->setRowCount( 0 );
	ui->historyStack->setCurrentWidget( ui->emptyHistory );
	ui->emptyHistory->setText( tr( "Verified files and download errors will appear here." ) );
	ui->statusLabel->setText( tr( "Ready to download" ) );
	ui->timing->setText( tr( "Elapsed  0:00:00" ) );
	for ( auto* value : { ui->updatesValue, ui->localValue, ui->fileCountLabel, ui->byteCountLabel } )
		value->setText( "—" );
	ui->downloadedValue->setText( "0" );
	ui->failedValue->setText( "0" );
	for ( auto* bar : { ui->progressBar, ui->transferBar } )
	{
		bar->setRange( 0, 100 );
		bar->setValue( 0 );
	}
}

void PTRDownloadWidget::onSelectDirectory()
{
	const auto dir = QFileDialog::getExistingDirectory(
		this,
		tr( "Select PTR download directory" ),
		ui->directoryPath->text(),
		QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks );
	if ( !dir.isEmpty() ) ui->directoryPath->setText( dir );
}

void PTRDownloadWidget::onDownload()
{
	if ( m_downloading || ui->directoryPath->text().isEmpty() ) return;
	reset();
	setRunning( true );
	m_elapsed.start();
	m_timer.start( 1000 );
	ui->progressBar->setRange( 0, 0 );
	ui->statusLabel->setText( tr( "Reading metadata…" ) );
	try
	{
		m_downloader = std::make_unique< PTRDownloader >( ui->directoryPath->text().toStdString() );
		auto* worker = m_downloader.get();
		connect( worker, &PTRDownloader::metadataReceived, this, &PTRDownloadWidget::onMetadataReceived );
		connect( worker, &PTRDownloader::fileDownloading, this, &PTRDownloadWidget::onFileDownloading );
		connect( worker, &PTRDownloader::transferProgress, this, &PTRDownloadWidget::onTransferProgress );
		connect( worker, &PTRDownloader::fileFinished, this, &PTRDownloadWidget::onFileFinished );
		connect( worker, &PTRDownloader::finished, this, &PTRDownloadWidget::onDownloadFinished );
		connect( worker, &PTRDownloader::progress, ui->statusLabel, &QLabel::setText );
		worker->startSync();
	}
	catch ( const std::exception& e )
	{
		onDownloadFinished( false, QString::fromUtf8( e.what() ) );
	}
}

void PTRDownloadWidget::onMetadataReceived( int updates, int local, int queued )
{
	m_local = local;
	m_queued = queued;
	ui->updatesValue->setText( number( updates ) );
	ui->localValue->setText( number( local ) );
	ui->fileCountLabel->setText( queued ? ptrui::progressText( 0, queued ) : tr( "Up to date" ) );
	ui->progressBar->setRange( 0, std::max( 1, queued ) );
	ui->progressBar->setValue( 0 );
}

void PTRDownloadWidget::onFileDownloading( const QString& hash, int current, int total )
{
	ui->statusLabel->setText(
		tr( "Downloading file %1 of %2   ·   %3…" ).arg( number( current ), number( total ), hash.left( 12 ) ) );
	ui->statusLabel->setToolTip( hash );
	onTransferProgress( 0, -1 );
}

void PTRDownloadWidget::onTransferProgress( qint64 received, qint64 total )
{
	m_received = received;
	ui->transferBar->setRange( 0, total > 0 ? 1000 : 0 );
	if ( total > 0 ) ui->transferBar->setValue( static_cast< int >( 1000 * received / total ) );
	const QLocale locale;
	auto text = locale.formattedDataSize( received );
	if ( total > 0 ) text += " / " + locale.formattedDataSize( total );
	ui->byteCountLabel->setText( text );
}

void PTRDownloadWidget::onFileFinished( const QString& hash, qint64 bytes, const QString& error )
{
	m_received = 0;
	QString result;
	if ( !error.isEmpty() )
	{
		ui->failedValue->setText( number( ++m_failed ) );
		result = tr( "Failed" );
	}
	else if ( bytes == 0 )
	{
		ui->localValue->setText( number( ++m_local ) );
		result = tr( "Already local" );
	}
	else
	{
		m_bytes += bytes;
		ui->downloadedValue->setText( number( ++m_saved ) );
		result = tr( "Verified" );
	}
	++m_processed;
	ui->progressBar->setValue( m_processed );
	ui->fileCountLabel->setText( ptrui::progressText( m_processed, m_queued ) );

	auto* table = ui->historyView;
	constexpr int limit = 100;
	if ( table->rowCount() == limit ) table->removeRow( limit - 1 );
	table->insertRow( 0 );
	const QStringList cells {
		QTime::currentTime().toString( "HH:mm:ss" ), hash, bytes ? QLocale().formattedDataSize( bytes ) : "—", result
	};
	for ( int column = 0; column < 4; ++column )
	{
		auto* item = new QTableWidgetItem( cells[ column ] );
		if ( column == 1 ) item->setToolTip( hash );
		if ( !error.isEmpty() ) item->setToolTip( error );
		table->setItem( 0, column, item );
	}
	ui->historyStack->setCurrentWidget( table );
}

void PTRDownloadWidget::updateTiming()
{
	const auto ms = m_elapsed.elapsed();
	auto text = tr( "Elapsed  %1" ).arg( ptrui::durationText( ms / 1000 ) );
	if ( ms >= 1000 && ( m_bytes || m_received ) )
		text += tr( "    ·    %1/s" ).arg( QLocale().formattedDataSize( ( m_bytes + m_received ) * 1000 / ms ) );
	if ( m_downloading && m_processed && m_processed < m_queued && ms >= 5000 )
		text += tr( "    ·    ~%1 left" )
		            .arg( ptrui::durationText( ms * ( m_queued - m_processed ) / m_processed / 1000 ) );
	ui->timing->setText( text );
}

void PTRDownloadWidget::onDownloadFinished( bool success, const QString& message )
{
	setRunning( false );
	m_timer.stop();
	m_received = 0;
	updateTiming();
	ui->statusLabel->setToolTip( {} );
	ui->statusLabel->setText( message );
	if ( !m_queued )
	{
		ui->progressBar->setRange( 0, 100 );
		ui->progressBar->setValue( success ? 100 : 0 );
	}
	ui->transferBar->setRange( 0, 100 );
	ui->transferBar->setValue( success && m_saved ? 100 : 0 );
	ui->byteCountLabel->setText( m_bytes ? tr( "%1 saved" ).arg( QLocale().formattedDataSize( m_bytes ) ) : "—" );
	if ( !m_processed )
		ui->emptyHistory->setText(
			success ? tr( "All files are already on disk." ) : tr( "No files completed this run." ) );
}
