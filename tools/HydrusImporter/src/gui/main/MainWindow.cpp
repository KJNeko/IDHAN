#include "MainWindow.hpp"

#include <moc_MainWindow.cpp>

#include <QCoreApplication>
#include <QLabel>
#include <QLocale>
#include <QTimer>
#include <QUrl>

#include <idhan/IDHANClient.hpp>

#include "NET_CONSTANTS.hpp"
#include "SettingsDialog.hpp"
#include "TagIdCache.hpp"
#include "gui/hydrus/HydrusImporterWidget.hpp"
#include "gui/hydrus/tag_management/TagManagementWidget.hpp"
#include "gui/recordtag/RecordTagWidget.hpp"
#include "ptr/gui/PTRDownloadWidget.hpp"
#include "ptr/gui/PTRFlattenWidget.hpp"
#include "ptr/gui/PTRImportWidget.hpp"
#include "ui_MainWindow.h"

MainWindow::MainWindow( QWidget* parent ) : QMainWindow( parent ), ui( new Ui::MainWindow )
{
	QString hostname;
	qint16 port;
	bool use_tls = false;

	if ( const auto env_url { qgetenv( "IDHAN_URL" ) }; !env_url.isEmpty() )
	{
		QUrl url { env_url };
		if ( url.scheme().isEmpty() )
		{
			url = QUrl( "http://" + env_url );
		}

		hostname = url.host();
		port = static_cast< qint16 >( url.port( idhan::IDHAN_DEFAULT_PORT ) );
		use_tls = url.scheme() == "https";
	}
	else
	{
		hostname = settings.value( "hostname", "localhost" ).toString();
		port = static_cast< qint16 >(
			settings.value( "port", static_cast< uint >( idhan::IDHAN_DEFAULT_PORT ) ).toUInt() );
		use_tls = settings.value( "use_tls", false ).toBool();
	}

	m_client = std::make_unique< idhan::IDHANClient >(
		*QCoreApplication::instance(), "Importer", hostname, port, settings.value( "key", "" ).toString(), use_tls );

	ui->setupUi( this );

	auto* tag_label = new QLabel( this );
	auto* hash_label = new QLabel( this );
	auto* missing_label = new QLabel( this );
	ui->statusbar->addPermanentWidget( tag_label );
	ui->statusbar->addPermanentWidget( hash_label );
	ui->statusbar->addPermanentWidget( missing_label );
	missing_label->hide();

	const auto update_cache_labels = [ tag_label, hash_label, missing_label ]()
	{
		const QLocale locale;
		const auto update = [ &locale ]( QLabel* label, const auto& stats, const QString& count )
		{
			label->setText( tr( "%1 · %2" ).arg( count, locale.formattedDataSize( stats.estimated_bytes ) ) );
			label->setToolTip( tr( "Estimated cache size: %1 bytes" ).arg( locale.toString( stats.estimated_bytes ) ) );
		};

		if ( const auto tags = idhan::hydrus::tryTagCacheStats() )
			update( tag_label, *tags, tr( "Cached tags: %L1" ).arg( tags->entries ) );
		if ( const auto hashes = idhan::hydrus::tryHashCacheStats() )
		{
			update( hash_label, hashes->records, tr( "Cached hashes: %L1" ).arg( hashes->records.entries ) );
			if ( const auto& missing = hashes->missing )
				update( missing_label, *missing, tr( "Cached missing hashes: %L1" ).arg( missing->entries ) );
			missing_label->setVisible( hashes->missing.has_value() );
		}
	};

	auto* cache_timer = new QTimer( this );
	connect( cache_timer, &QTimer::timeout, this, update_cache_labels );
	update_cache_labels();
	cache_timer->start( 1000 );

	connect( ui->actionOptions, &QAction::triggered, this, &MainWindow::openSettings );
	connect( &heartbeat_timer, &QTimer::timeout, this, &MainWindow::checkHeartbeat );

#ifndef IMPORTER_TESTS
	if ( settings.value( "first_launch", true ).toBool() )
	{
		showSettings();
	}
	else
#endif
	{
		heartbeat_timer.start( 10000 );

		checkHeartbeat();
	}

	buildTabs();
}

void MainWindow::buildTabs()
{
	m_hydrusTabIndex = ui->importTabs->addTab( new HydrusImporterWidget( this ), "Hydrus Importer" );
	m_ptrTabIndex = ui->importTabs->addTab( createPTRWidget(), "PTR Importer" );

	ui->importTabs->addTab( new TagManagementWidget( this ), "Tag Management" );

	m_recordTagWidget = new RecordTagWidget( this );
	m_recordTagTabIndex = ui->importTabs->addTab( m_recordTagWidget, "Record Tag Editor" );
	connect( m_recordTagWidget, &RecordTagWidget::detachRequested, this, &MainWindow::onDetachRecordTag );

	ui->importTabs->setCurrentIndex( m_hydrusTabIndex );
}

QWidget* MainWindow::createPTRWidget()
{
	auto* ptr_tabs = new QTabWidget( this );
	auto* download_widget = new PTRDownloadWidget( ptr_tabs );
	auto* flatten_widget = new PTRFlattenWidget( ptr_tabs );
	auto* import_widget = new PTRImportWidget( ptr_tabs );
	ptr_tabs->addTab( download_widget, "Download" );
	ptr_tabs->addTab( flatten_widget, "Flatten" );
	ptr_tabs->addTab( import_widget, "Import" );

	connect( download_widget, &PTRDownloadWidget::directoryChanged, import_widget, &PTRImportWidget::setDirectory );
	connect( download_widget, &PTRDownloadWidget::directoryChanged, flatten_widget, &PTRFlattenWidget::setDirectory );

	connect( flatten_widget, &PTRFlattenWidget::outputDirectoryChanged, import_widget, &PTRImportWidget::setDirectory );

	return ptr_tabs;
}

MainWindow::~MainWindow()
{
	delete ui;
}

void MainWindow::showSettings()
{
	ui->actionOptions->trigger();
}

void MainWindow::openSettings()
{
	auto dialog { new SettingsDialog( nullptr ) };
	dialog->setWindowModality( Qt::ApplicationModal );
	this->setDisabled( true );
	dialog->show();
	dialog->setEnabled( true );
	connect(
		dialog,
		&SettingsDialog::finished,
		this,
		[ this, dialog ]()
		{
			this->setDisabled( false );
			dialog->deleteLater();

			if ( qgetenv( "IDHAN_URL" ).isEmpty() )
			{
				auto& client { idhan::IDHANClient::instance() };
				client.openConnection(
					settings.value( "hostname", "localhost" ).toString(),
					static_cast< qint16 >( settings.value( "port", idhan::IDHAN_DEFAULT_PORT ).toInt() ),
					settings.value( "key" ).toString(),
					settings.value( "use_tls", false ).toBool() );
			}

			heartbeat_timer.start( 10000 );

			checkHeartbeat();
		} );
}

void MainWindow::checkHeartbeat()
{
	using namespace idhan;

	auto& client { IDHANClient::instance() };

	auto future { client.queryVersion() };

	auto* watcher { new QFutureWatcher< VersionInfo >() };
	watcher->setFuture( future );

	auto handleFuture = [ watcher, this ]()
	{
		try
		{
			const auto result { watcher->result() };

			ui->statusbar->showMessage(
				QString( "Connected to IDHAN v%1 (Build: %4, Commit: %5)" )
					.arg( result.server.str )
					.arg( result.build_type )
					.arg( result.commit ) );
		}
		catch ( std::exception& e )
		{
			ui->statusbar->showMessage( QString( "Failed to connect to server: %1" ).arg( e.what() ) );
		}
		catch ( ... )
		{
			ui->statusbar->showMessage( "Failed to connect to server" );
		}

		watcher->deleteLater();
	};

	connect( watcher, &QFutureWatcher< VersionInfo >::finished, handleFuture );
}

void MainWindow::on_actionImport_Hydrus_triggered()
{
	ui->importTabs->setCurrentIndex( m_hydrusTabIndex );
}

void MainWindow::on_actionImport_PTR_triggered()
{
	ui->importTabs->setCurrentIndex( m_ptrTabIndex );
}

void MainWindow::onDetachRecordTag()
{
	if ( m_recordTagDialog != nullptr ) return;

	m_recordTagTabIndex = ui->importTabs->indexOf( m_recordTagWidget );
	ui->importTabs->removeTab( m_recordTagTabIndex );

	m_recordTagDialog = new QDialog( nullptr, Qt::Window );
	m_recordTagDialog->setWindowTitle( "Record Tag Editor" );
	m_recordTagDialog->resize( 800, 600 );

	m_recordTagWidget->setParent( m_recordTagDialog );
	auto* layout = new QVBoxLayout( m_recordTagDialog );
	layout->setContentsMargins( 0, 0, 0, 0 );
	layout->addWidget( m_recordTagWidget );
	m_recordTagDialog->setLayout( layout );

	connect( m_recordTagDialog, &QDialog::finished, this, &MainWindow::onReattachRecordTag );

	m_recordTagDialog->show();
}

void MainWindow::onReattachRecordTag( [[maybe_unused]] int result )
{
	if ( m_recordTagDialog == nullptr ) return;

	m_recordTagWidget->setParent( this );
	m_recordTagDialog->hide();
	m_recordTagDialog->deleteLater();
	m_recordTagDialog = nullptr;

	m_recordTagTabIndex = ui->importTabs->insertTab( m_recordTagTabIndex, m_recordTagWidget, "Record Tag Editor" );
	ui->importTabs->setCurrentIndex( m_recordTagTabIndex );
}
