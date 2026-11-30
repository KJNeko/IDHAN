#include "MainWindow.hpp"

#include <moc_MainWindow.cpp>

#include <QCoreApplication>
#include <QMenuBar>
#include <QStatusBar>
#include <QTabWidget>
#include <QUrl>

#include <idhan/IDHANClient.hpp>

#include "ConnectionDialog.hpp"
#include "NET_CONSTANTS.hpp"
#include "SecretsWidget.hpp"
#include "SessionsWidget.hpp"

struct ConnectionInfo
{
	QString hostname;
	qint16 port;
	bool use_tls;
};

static ConnectionInfo parseHostAddress( const QString& address )
{
	QUrl url { address };
	if ( url.scheme().isEmpty() || url.host().isEmpty() ) url = QUrl( "http://" + address );

	return { url.host(), static_cast< qint16 >( url.port( idhan::IDHAN_DEFAULT_PORT ) ), url.scheme() == "https" };
}

static std::optional< QString > hostOverride( const ConnectionOverrides& overrides )
{
	if ( overrides.host.has_value() ) return overrides.host;

	const auto env_url { qgetenv( "IDHAN_URL" ) };
	if ( env_url.isEmpty() ) return std::nullopt;

	return QString::fromUtf8( env_url );
}

static ConnectionInfo readConnectionInfo( const QSettings& settings, const ConnectionOverrides& overrides )
{
	const auto host { hostOverride( overrides ) };
	if ( host.has_value() ) return parseHostAddress( *host );

	return {
		settings.value( "hostname", "localhost" ).toString(),
		static_cast< qint16 >( settings.value( "port", static_cast< uint >( idhan::IDHAN_DEFAULT_PORT ) ).toUInt() ),
		settings.value( "use_tls", false ).toBool()
	};
}

MainWindow::MainWindow( ConnectionOverrides overrides, QWidget* parent ) :
  QMainWindow( parent ),
  m_overrides( std::move( overrides ) )
{
	const auto connection { readConnectionInfo( m_settings, m_overrides ) };
	m_client = std::make_unique< idhan::IDHANClient >(
		*QCoreApplication::instance(),
		"DownloaderManager",
		connection.hostname,
		connection.port,
		apiKey(),
		connection.use_tls );

	setWindowTitle( "IDHAN Downloader Manager" );
	resize( 1100, 700 );

	auto* file_menu { menuBar()->addMenu( "&File" ) };
	connect( file_menu->addAction( "&Connection..." ), &QAction::triggered, this, &MainWindow::openConnectionDialog );
	file_menu->addSeparator();
	connect( file_menu->addAction( "&Quit" ), &QAction::triggered, this, &MainWindow::close );

	auto* tabs { new QTabWidget( this ) };
	m_sessions = new SessionsWidget( tabs );
	m_secrets = new SecretsWidget( tabs );
	tabs->addTab( m_sessions, "Sessions" );
	tabs->addTab( m_secrets, "Secrets" );
	setCentralWidget( tabs );

	connect( &m_heartbeat_timer, &QTimer::timeout, this, &MainWindow::checkHeartbeat );
	m_heartbeat_timer.start( 10000 );

	const bool first_launch { m_settings.value( "first_launch", true ).toBool() };
	const bool configured_externally { hostOverride( m_overrides ).has_value() && m_overrides.key.has_value() };
	if ( first_launch && !configured_externally )
	{
		QTimer::singleShot( 0, this, &MainWindow::openConnectionDialog );
		return;
	}

	checkHeartbeat();
}

MainWindow::~MainWindow() = default;

void MainWindow::openConnectionDialog()
{
	ConnectionDialog dialog { m_settings, this };
	if ( dialog.exec() != QDialog::Accepted ) return;

	applyConnectionSettings();
}

void MainWindow::applyConnectionSettings()
{
	const auto connection { readConnectionInfo( m_settings, m_overrides ) };
	m_client->openConnection( connection.hostname, connection.port, apiKey(), connection.use_tls );

	checkHeartbeat();
	m_sessions->refresh();
	m_secrets->refresh();
}

void MainWindow::checkHeartbeat()
{
	auto showVersion = [ this ]( QFuture< idhan::VersionInfo > future )
	{
		try
		{
			const auto version { future.result() };
			statusBar()->showMessage(
				QString( "Connected to IDHAN v%1 (Build: %2, Commit: %3)" )
					.arg( QString::fromStdString( version.server.str ) )
					.arg( version.build_type )
					.arg( version.commit ) );
		}
		catch ( const std::exception& error )
		{
			statusBar()->showMessage( QString( "Failed to connect to server: %1" ).arg( error.what() ) );
		}
	};

	m_client->queryVersion().then( this, showVersion );
}

QString MainWindow::apiKey() const
{
	if ( m_overrides.key.has_value() ) return *m_overrides.key;

	return m_settings.value( "key", "" ).toString();
}
