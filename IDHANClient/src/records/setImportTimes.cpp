#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "IDHANClient.hpp"

namespace idhan
{

QFuture< std::int64_t > IDHANClient::setImportTimes(
	const std::vector< std::pair< std::string, std::int64_t > >& import_times )
{
	std::vector< StoredFileHistory > files;
	files.reserve( import_times.size() );
	for ( const auto& [ sha256, import_time ] : import_times ) files.emplace_back( sha256, import_time, 0 );
	return importStoredHistory( files );
}

QFuture< std::int64_t > IDHANClient::importStoredHistory( const std::vector< StoredFileHistory >& files )
{
	QJsonArray records {};
	for ( const auto& [ sha256, import_time, size ] : files )
	{
		QJsonObject record {};
		record[ "sha256" ] = QString::fromStdString( sha256 );
		record[ "import_time" ] = static_cast< qint64 >( import_time );
		if ( size > 0 ) record[ "size" ] = static_cast< qint64 >( size );
		records.append( record );
	}

	return postHistory( "/records/import-times", records );
}

QFuture< std::int64_t > IDHANClient::importDeletedHistory( const std::vector< DeletedFileHistory >& files )
{
	QJsonArray records;
	for ( const auto& file : files )
	{
		QJsonObject record;
		record[ "sha256" ] = QString::fromStdString( file.sha256 );
		if ( file.import_time ) record[ "import_time" ] = static_cast< qint64 >( *file.import_time );
		record[ "delete_time" ] = static_cast< qint64 >( file.delete_time );
		record[ "size" ] = static_cast< qint64 >( file.size );
		records.append( record );
	}
	return postHistory( "/records/deleted-history", records );
}

QFuture< std::int64_t > IDHANClient::postHistory( const UrlVariant& path, const QJsonArray& records )
{
	auto promise { std::make_shared< QPromise< std::int64_t > >() };
	promise->start();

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

	sendClientPost( std::move( doc ), path, handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

} // namespace idhan
