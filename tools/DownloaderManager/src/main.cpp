#include <QApplication>
#include <QCommandLineParser>

#include "MainWindow.hpp"

int main( int argc, char** argv )
{
	QApplication app { argc, argv };
	app.setApplicationName( "IDHAN Downloader Manager" );

	QCommandLineParser parser {};
	parser.addHelpOption();
	const QCommandLineOption host_option { "host", "Server address as [scheme://]host[:port].", "host" };
	const QCommandLineOption auth_option { "auth", "API key used to authenticate with the server.", "key" };
	parser.addOption( host_option );
	parser.addOption( auth_option );
	parser.process( app );

	ConnectionOverrides overrides {};
	if ( parser.isSet( host_option ) ) overrides.host = parser.value( host_option );

	if ( parser.isSet( auth_option ) ) overrides.key = parser.value( auth_option );

	MainWindow window { overrides };
	window.show();

	return app.exec();
}
