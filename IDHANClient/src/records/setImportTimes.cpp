#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "IDHANClient.hpp"

namespace idhan
{

QFuture< std::int64_t > IDHANClient::setImportTimes(
	const std::vector< std::pair< std::string, std::int64_t > >& import_times )
{
	auto promise { std::make_shared< QPromise< std::int64_t > >() };

	QJsonArray records {};
	for ( const auto& [ sha256, import_time ] : import_times )
	{
		QJsonObject record {};
		record[ "sha256" ] = QString::fromStdString( sha256 );
		record[ "import_time" ] = static_cast< qint64 >( import_time );
		records.append( record );
	}

	QJsonObject object {};
	object.insert( "records", records );

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto data { response->readAll() };
		if ( !response->isFinished() ) throw std::runtime_error( "Failed to read response" );

		const QJsonDocument doc { QJsonDocument::fromJson( data ) };
		const auto updated { doc.object()[ "updated" ].toInteger() };

		promise->addResult( updated );
		promise->finish();
		response->deleteLater();
	};

	QJsonDocument doc {};
	doc.setObject( std::move( object ) );

	sendClientPost( std::move( doc ), "/records/import-times", handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

} // namespace idhan
