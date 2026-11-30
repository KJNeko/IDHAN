#include <QFuture>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>

#include "idhan/IDHANClient.hpp"

namespace idhan
{

static DownloadSessionSummary parseDownloadSessionSummary( const QJsonObject& object )
{
	return DownloadSessionSummary {
		static_cast< DownloadSessionID >( object[ "id" ].toInteger() ),
		object[ "name" ].toString(),
		object[ "is_subscription" ].toBool()
	};
}

static QJsonArray toJsonArray( const QStringList& urls )
{
	QJsonArray array {};
	for ( const auto& url : urls ) array.append( url );

	return array;
}

QFuture< std::vector< DownloadSessionSummary > > IDHANClient::listDownloadSessions()
{
	auto promise { std::make_shared< QPromise< std::vector< DownloadSessionSummary > > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto document { QJsonDocument::fromJson( response->readAll() ) };

		std::vector< DownloadSessionSummary > sessions {};
		for ( const auto& row : document.array() ) sessions.push_back( parseDownloadSessionSummary( row.toObject() ) );

		promise->addResult( std::move( sessions ) );
		promise->finish();
		response->deleteLater();
	};

	sendClientGet( "/download/session", handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< DownloadSessionStatus > IDHANClient::getDownloadSessionStatus( const DownloadSessionID session_id )
{
	auto promise { std::make_shared< QPromise< DownloadSessionStatus > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto object { QJsonDocument::fromJson( response->readAll() ).object() };

		DownloadSessionStatus status {
			static_cast< DownloadSessionID >( object[ "id" ].toInteger() ),
			object[ "name" ].toString(),
			object[ "is_subscription" ].toBool(),
			static_cast< std::size_t >( object[ "pending" ].toInteger() ),
			static_cast< std::size_t >( object[ "running" ].toInteger() ),
			object[ "failed" ].toBool(),
			object[ "results" ],
			object[ "urls" ].toArray()
		};

		promise->addResult( std::move( status ) );
		promise->finish();
		response->deleteLater();
	};

	const auto path { QString( "/download/session/%1" ).arg( session_id ) };
	sendClientGet( path, handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< DownloadSessionSummary > IDHANClient::createDownloadSession( const QString& name, const QStringList& urls )
{
	auto promise { std::make_shared< QPromise< DownloadSessionSummary > >() };
	promise->start();

	QJsonObject body {};
	body[ "urls" ] = toJsonArray( urls );
	if ( !name.isEmpty() ) body[ "name" ] = name;

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto object { QJsonDocument::fromJson( response->readAll() ).object() };

		promise->addResult( parseDownloadSessionSummary( object ) );
		promise->finish();
		response->deleteLater();
	};

	sendClientPost( QJsonDocument { body }, "/download/session", handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< std::size_t > IDHANClient::addDownloadSessionUrls(
	const DownloadSessionID session_id,
	const QStringList& urls )
{
	auto promise { std::make_shared< QPromise< std::size_t > >() };
	promise->start();

	QJsonObject body {};
	body[ "urls" ] = toJsonArray( urls );

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto object { QJsonDocument::fromJson( response->readAll() ).object() };

		promise->addResult( static_cast< std::size_t >( object[ "queued" ].toInteger() ) );
		promise->finish();
		response->deleteLater();
	};

	const auto path { QString( "/download/session/%1/urls" ).arg( session_id ) };
	sendClientPost( QJsonDocument { body }, path, handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< void > IDHANClient::deleteDownloadSession( const DownloadSessionID session_id )
{
	auto promise { std::make_shared< QPromise< void > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		promise->finish();
		response->deleteLater();
	};

	const auto path { QString( "/download/session/%1" ).arg( session_id ) };
	sendClientJson( DELETE, path, handleResponse, defaultErrorHandler( promise ), QJsonDocument {} );

	return promise->future();
}

} // namespace idhan
