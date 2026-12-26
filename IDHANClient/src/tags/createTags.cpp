#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <limits>

#include "idhan/IDHANClient.hpp"
#include "logging/logger.hpp"
#include "splitTag.hpp"

namespace idhan
{

QFuture< std::vector< TagID > > IDHANClient::createTags( const std::vector< std::string >& tags )
{
	std::vector< std::pair< std::string, std::string > > pairs {};
	pairs.reserve( tags.size() );

	for ( const auto& tag : tags )
	{
		const auto& [ ntag, stag ] = splitTag( tag );
		pairs.emplace_back( ntag, stag );
	}

	return createTags( pairs );
}

QFuture< std::vector< TagID > > IDHANClient::createTags(
	const std::vector< std::pair< std::string, std::string > >& tags )
{
	return requestTagIds( tags, false );
}

QFuture< std::vector< TagID > > IDHANClient::lookupTags(
	const std::vector< std::pair< std::string, std::string > >& tags )
{
	return requestTagIds( tags, true );
}

QFuture< std::vector< TagID > > IDHANClient::requestTagIds(
	const std::vector< std::pair< std::string, std::string > >& tags,
	bool lookup_only )
{
	if ( tags.empty() ) throw std::runtime_error( "Expected at least one tag" );

	auto promise { std::make_shared< QPromise< std::vector< TagID > > >() };
	promise->start();

	QJsonArray array {};
	for ( const auto& [ namespace_text, subtag_text ] : tags )
	{
		QJsonObject obj {};
		obj[ "namespace" ] = QString::fromStdString( namespace_text );
		obj[ "subtag" ] = QString::fromStdString( subtag_text );
		array.append( std::move( obj ) );
	}

	const auto expected_count { tags.size() };

	auto handleResponse = [ promise, expected_count, lookup_only ]( auto* response )
	{
		const auto data { response->readAll() };
		if ( !response->isFinished() ) throw std::runtime_error( "Failed to read response" );

		const QJsonDocument document { QJsonDocument::fromJson( data ) };

		std::vector< TagID > tag_ids {};
		tag_ids.reserve( expected_count );

		for ( const auto& obj : document.array() )
		{
			const auto tag_id = lookup_only ? obj.toInteger( -1 ) : obj.toObject()[ "tag_id" ].toInteger( -1 );
			if ( tag_id < ( lookup_only ? 0 : 1 ) || tag_id > std::numeric_limits< TagID >::max() )
				throw std::runtime_error( "Invalid tag ID" );
			tag_ids.emplace_back( static_cast< TagID >( tag_id ) );
		}

		if ( tag_ids.size() != expected_count )
			throw std::runtime_error(
				format_ns::format(
					"IDHAN did not return the correct number of tags back. Expected {} got {}",
					expected_count,
					tag_ids.size() ) );

		promise->addResult( std::move( tag_ids ) );
		promise->finish();
		response->deleteLater();
	};

	QJsonDocument doc { array };

	sendClientPost(
		std::move( doc ),
		lookup_only ? "/tags/lookup" : "/tags/create",
		handleResponse,
		defaultErrorHandler( promise ) );

	return promise->future();
}

} // namespace idhan
