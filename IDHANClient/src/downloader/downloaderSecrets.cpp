#include <QFuture>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>

#include "idhan/IDHANClient.hpp"

namespace idhan
{

QFuture< QStringList > IDHANClient::listDownloaderSecretHosts()
{
	auto promise { std::make_shared< QPromise< QStringList > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto object { QJsonDocument::fromJson( response->readAll() ).object() };

		QStringList hostnames {};
		for ( const auto& hostname : object[ "hostnames" ].toArray() ) hostnames.append( hostname.toString() );

		promise->addResult( std::move( hostnames ) );
		promise->finish();
		response->deleteLater();
	};

	sendClientGet( "/downloader/secrets", handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< void > IDHANClient::setDownloaderSecrets( const QJsonObject& updates )
{
	auto promise { std::make_shared< QPromise< void > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		promise->finish();
		response->deleteLater();
	};

	sendClientPost( QJsonDocument { updates }, "/downloader/secrets", handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

} // namespace idhan
