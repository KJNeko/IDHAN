#include "ImportTimesWidget.hpp"

#include <moc_ImportTimesWidget.cpp>

#include <QThreadPool>

#include "ImportTimesWorker.hpp"
#include "ui_ImportTimesWidget.h"

ImportTimesWidget::ImportTimesWidget( idhan::hydrus::HydrusImporter* importer, QWidget* parent ) :
  QWidget( parent ),
  ui( new Ui::ImportTimesWidget() ),
  m_importer( importer )
{
	ui->setupUi( this );
	m_status = new idhan::hydrus::ImportServiceStatus( ui->statusLabel, ui->timingLabel, this );

	m_worker = new ImportTimesWorker( this, m_importer );

	connect( m_worker, &ImportTimesWorker::processedMaxFiles, this, &ImportTimesWidget::processedMaxFiles );
	connect( m_worker, &ImportTimesWorker::processedFiles, this, &ImportTimesWidget::processedFiles );
	connect( m_worker, &ImportTimesWorker::statusMessage, this, &ImportTimesWidget::statusMessage );
	connect(
		m_worker,
		&ImportTimesWorker::errorOccurred,
		m_status,
		&idhan::hydrus::ImportServiceStatus::fail,
		Qt::QueuedConnection );
	connect( m_worker, &ImportTimesWorker::preprocessingFinished, this, &ImportTimesWidget::preprocessingFinished );
	connect( m_worker, &ImportTimesWorker::finished, this, &ImportTimesWidget::importFinished );
}

ImportTimesWidget::~ImportTimesWidget()
{
	delete ui;
}

void ImportTimesWidget::startPreImport()
{
	m_status->begin( "Queued for preprocessing" );
	QThreadPool::globalInstance()->start( m_worker );
}

void ImportTimesWidget::startImport()
{
	if ( !ui->cbShouldImport->isChecked() )
	{
		m_status->finish( "Skipped" );
		return;
	}

	if ( !m_preprocessed ) return;

	m_status->begin( "Queued for import" );
	QThreadPool::globalInstance()->start( m_worker );
}

void ImportTimesWidget::statusMessage( const QString& msg )
{
	m_status->setOperation( msg );
}

void ImportTimesWidget::preprocessingFinished( const bool success )
{
	m_preprocessed = success;
	if ( success ) m_status->finish( "Ready to import" );
	emit preprocessingComplete( success );
}

void ImportTimesWidget::importFinished()
{
	m_status->finish( "Finished" );
}

void ImportTimesWidget::processedMaxFiles( const std::size_t count )
{
	m_max_files = count;
	ui->fileCount->setText( QString( "Files: %L1" ).arg( count ) );
	ui->progressBar->setMaximum( 100 );
}

void ImportTimesWidget::processedFiles( const std::size_t count, const std::size_t updated )
{
	m_status->recordProgress();
	ui->fileCount->setText(
		QString( "Files: %L1 (%L2 processed)\nBackdated in IDHAN: %L3" )
			.arg( m_max_files )
			.arg( count )
			.arg( updated ) );
	ui->progressBar->setValue( m_max_files == 0 ? 0 : static_cast< int >( ( count * 100 ) / m_max_files ) );
}
