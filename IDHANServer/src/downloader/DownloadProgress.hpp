#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "IDHANTypes.hpp"
#include "events/ServerEvents.hpp"
#include "idhan/downloader/ProgressObserver.hpp"
#include "idhan/downloader/SensitiveQuery.hpp"

namespace idhan::downloader
{

inline void publishDownloadProgress(
	const std::string_view type,
	std::string entity,
	Json::Value data,
	std::optional< std::string > session )
{
	data[ "type" ] = std::string { type };
	Json::StreamWriterBuilder writer;
	writer[ "indentation" ] = "";
	auto encoded { http::ValidatedJson::parse( Json::writeString( writer, data ) ) };
	if ( encoded )
		server::events().publish(
			std::string { type },
			std::move( entity ),
			std::move( *encoded ),
			{ .retain_snapshot = type == "downloader.stats",
			  .coalesce = type == "downloader.stats" || type == "item.request.progress"
		               || type == "subscription.progress",
			  .session = std::move( session ) } );
}

inline ProgressObserver downloadProgress( const DownloadSessionID session, const SessionUrlID item )
{
	return [ session, item ]( const std::string_view type, Json::Value data )
	{
		data[ "session_id" ] = session;
		data[ "item_id" ] = item;
		auto session_key { std::to_string( session ) };
		auto entity { session_key + "/" + std::to_string( item ) };
		if ( data.isMember( "request_id" ) ) entity += "/" + data[ "request_id" ].asString();
		publishDownloadProgress( type, std::move( entity ), std::move( data ), std::move( session_key ) );
	};
}

inline void describeSubscription( Json::Value& data, const std::string& generator, const std::string& parameters )
{
	if ( !generator.empty() ) data[ "generator" ] = generator;
	if ( parameters.empty() ) return;


	const Json::CharReaderBuilder builder;
	const std::unique_ptr< Json::CharReader > reader { builder.newCharReader() };
	Json::Value parsed;
	if ( !reader->parse( parameters.data(), parameters.data() + parameters.size(), &parsed, nullptr )
	     || !parsed.isObject() )
		return;


	for ( auto& value : parsed )
	{
		if ( !value.isString() ) continue;
		if ( auto redacted { redactUrls( value.asString() ) } ) value = std::move( *redacted );
	}

	data[ "parameters" ] = std::move( parsed );
}

inline ProgressObserver subscriptionProgress(
	const SubscriptionID subscription,
	const std::optional< DownloadSessionID > session = std::nullopt,
	const std::optional< SessionUrlID > root = std::nullopt )
{
	return [ subscription, session, root ]( const std::string_view type, Json::Value data )
	{
		data[ "subscription_id" ] = subscription;
		std::optional< std::string > session_key;
		if ( session )
		{
			data[ "session_id" ] = *session;
			session_key = std::to_string( *session );
		}
		auto entity { std::to_string( subscription ) };
		if ( root )
		{
			data[ "root_item_id" ] = *root;
			entity += "/" + std::to_string( *root );
		}
		publishDownloadProgress( type, std::move( entity ), std::move( data ), std::move( session_key ) );
	};
}

} // namespace idhan::downloader
