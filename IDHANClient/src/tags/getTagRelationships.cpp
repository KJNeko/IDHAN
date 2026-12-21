#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "IDHANClient.hpp"
#include "logging/logger.hpp"

namespace idhan
{

QFuture< IDHANClient::TagRelationshipInfo > IDHANClient::getTagRelationships(
	const TagID tag_id,
	const TagDomainID tag_domain_id )
{
	const auto promise { std::make_shared< QPromise< TagRelationshipInfo > >() };
	promise->start();

	auto handleResponse = [ promise ]( QNetworkReply* response )
	{
		const auto data { response->readAll() };
		if ( !response->isFinished() ) throw std::runtime_error( "Failed to read response" );
		const QJsonDocument doc { QJsonDocument::fromJson( data ) };

		TagRelationshipInfo results {};

		const auto& object { doc.object() };

		for ( const auto& aliased_id : object[ "aliased" ].toArray() )
		{
			const auto aliased_id_int = aliased_id.toInteger();
			results.m_aliased.emplace_back( aliased_id_int );
		}

		for ( const auto& alias : object[ "aliases" ].toArray() )
		{
			const auto implied_by_id_int = alias.toInteger();
			results.m_aliases.emplace_back( implied_by_id_int );
		}

		for ( const auto& parent_id : object[ "parents" ].toArray() )
		{
			const auto parent_id_int = parent_id.toInteger();
			results.m_parents.emplace_back( parent_id_int );
		}

		for ( const auto& child_id : object[ "children" ].toArray() )
		{
			const auto child_id_int = child_id.toInteger();
			results.m_children.emplace_back( child_id_int );
		}

		for ( const auto& older_id : object[ "older_siblings" ].toArray() )
		{
			const auto older_id_int = older_id.toInteger();
			results.m_older_siblings.emplace_back( older_id_int );
		}

		for ( const auto& younger_id : object[ "younger_siblings" ].toArray() )
		{
			const auto younger_id_int = younger_id.toInteger();
			results.m_younger_siblings.emplace_back( younger_id_int );
		}

		promise->addResult( std::move( results ) );
		promise->finish();

		response->deleteLater();
	};

	QUrl url {};
	url.setPath( QString( "/tags/%1/%2/relationships" ).arg( tag_domain_id ).arg( tag_id ) );

	sendClientGet( url, handleResponse, defaultErrorHandler( promise ) );

	return promise->future();
}

QFuture< void > IDHANClient::postRelationshipPairs(
	const TagDomainID tag_domain_id,
	const std::vector< std::pair< TagID, TagID > >& pairs,
	const QString& path,
	const QString& first_key,
	const QString& second_key,
	void ( *logFailure )( const std::string& ) )
{
	if ( pairs.empty() )
	{
#if QT_VERSION >= QT_VERSION_CHECK( 6, 6, 0 )
		return QtFuture::makeReadyVoidFuture();
#else
		return QFuture< void > {};
#endif
	}

	QJsonArray array;
	for ( const auto& [ first, second ] : pairs )
	{
		array.append(
			QJsonObject {
				{ first_key, static_cast< qint64 >( first ) }, { second_key, static_cast< qint64 >( second ) } } );
	}

	QUrl url;
	url.setPath( path );
	QUrlQuery query;
	query.addQueryItem( "tag_domain_id", QString::number( tag_domain_id ) );
	url.setQuery( query );

	auto promise { std::make_shared< QPromise< void > >() };
	promise->start();
	auto handleResponse = [ promise ]( QNetworkReply* reply )
	{
		promise->finish();
		reply->deleteLater();
	};

	auto handleError { logFailure ? defaultErrorHandler( promise, logFailure ) : defaultErrorHandler( promise ) };
	sendClientPost( QJsonDocument { array }, url, handleResponse, handleError );
	return promise->future();
}

} // namespace idhan
