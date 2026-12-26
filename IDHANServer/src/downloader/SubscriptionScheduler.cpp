#include <folly/coro/Sleep.h>

#include <chrono>
#include <format>
#include <stdexcept>
#include <utility>
#include <vector>

#include "DownloadProgress.hpp"
#include "ServerDownloadSessions.hpp"
#include "idhan/db/DBContext.hpp"
#include "logging/log.hpp"

namespace idhan::downloader
{

static GeneratorParameters subscriptionParameters( const std::string& text )
{
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value values;
	if ( !reader->parse( text.data(), text.data() + text.size(), &values, nullptr ) || !values.isObject() )
		throw std::invalid_argument { "Subscription generator data must be a JSON object" };

	GeneratorParameters parameters;
	for ( auto value = values.begin(); value != values.end(); ++value )
	{
		if ( value->isString() )
			parameters.emplace( value.name(), value->asString() );
		else if ( ( value->type() == Json::intValue || value->type() == Json::uintValue ) && value->isInt64() )
			parameters.emplace( value.name(), value->asInt64() );
		else
			throw std::invalid_argument {
				"Subscription generator parameter must be a string or integer: " + value.name()
			};
	}
	return parameters;
}

runtime::Task<> ServerDownloadSessions::checkSubscriptions()
{
	std::vector< SubscriptionID > skipped_subscriptions;
	std::map< std::string, bool, std::less<> > authorized;
	while ( !m_stopping )
	{
		auto transaction { co_await m_db.transaction() };
		const auto due {
			co_await db::nextSubscription( transaction, runningSubscriptionsOnExecutor(), skipped_subscriptions )
		};
		if ( !due ) co_return;

		std::optional< GeneratorInvocation > invocation;
		std::string error;
		try
		{
			const auto origin { due->origin.empty() ? std::nullopt : std::optional { due->origin } };
			invocation =
				m_downloader.resolveGenerator( due->generator, subscriptionParameters( due->parameters ), origin );
		}
		catch ( const std::exception& failure )
		{
			error = std::format( "Could not prepare generator {}: {}", due->generator, failure.what() );
			log::warn( "Subscription {} cannot start: {}", due->id, error );
		}

		if ( !invocation )
		{
			const auto failure { co_await db::failSubscriptionAdmission( transaction, due->id, std::move( error ) ) };
			co_await transaction.commit();
			if ( failure )
			{
				subscriptionChanged( due->id );
				Json::Value data;
				describeSubscription( data, due->generator, due->parameters );
				data[ "stage" ] = "preparing";
				data[ "message" ] = failure->message;
				data[ "next_run_at" ] = Json::Int64 { failure->next_run_at };
				notifyProgress(
					subscriptionProgress( due->id, due->session_id ), "subscription.error", std::move( data ) );
			}
			continue;
		}

		const auto& parser { invocation->parser };
		const auto known { authorized.find( parser ) };
		const bool checked { known != authorized.end() };
		const bool needs_token { !checked && enabledOAuth( parser ).has_value() };
		if ( needs_token || ( checked && !known->second ) )
		{
			co_await transaction.rollback();
			bool ready {};
			if ( needs_token )
			{
				const auto token { co_await folly::coro::co_awaitTry( oauthAccessToken( parser ) ) };
				ready = token.hasValue() && !token.value().empty();
				authorized.emplace( parser, ready );
			}
			if ( !ready ) skipped_subscriptions.push_back( due->id );
			continue;
		}

		auto work { co_await db::startSubscriptionRun( transaction, *due, std::move( *invocation ) ) };
		co_await transaction.commit();
		if ( work.empty() )
		{
			skipped_subscriptions.push_back( due->id );
			continue;
		}

		const auto& root { work.front() };
		if ( !m_stopping )
		{
			Json::Value data;
			describeSubscription( data, due->generator, due->parameters );
			data[ "mode" ] = due->initial_sync_complete ? "check" : "sync";
			data[ "discovered_count" ] = 0;
			data[ "imported_count" ] = 0;
			data[ "previous_download_count" ] = Json::Int64 { due->previous_download_count };
			notifyProgress(
				subscriptionProgress( due->id, root.session, root.id ), "subscription.started", std::move( data ) );
		}
		itemsAdded( work );
		schedule(
			work,
			due->id,
			due->initial_sync_complete,
			db::SubscriptionRunCounts {
				root.session,
				root.id,
				0,
				0,
				due->previous_download_count,
				due->generator,
				due->parameters,
				due->last_run } );
	}
}

runtime::Task<> ServerDownloadSessions::publishSubscriptionProgress()
{
	std::vector< SessionUrlID > roots;
	for ( const auto& [ session, active ] : m_active )
		if ( active.subscription_run ) roots.push_back( active.subscription_run->root_item );

	const auto progress {
		co_await folly::coro::co_awaitTry( db::subscriptionRunCounts( m_db, std::move( roots ), false ) )
	};
	if ( progress.hasException() )
	{
		log::warn( "Could not read subscription progress: {}", progress.exception().what().c_str() );
		co_return;
	}
	for ( const auto& count : progress.value() )
	{
		const auto active { m_active.find( count.session ) };
		if ( active == m_active.end() || !active->second.subscription || !active->second.subscription_run
		     || active->second.subscription_run->root_item != count.root_item )
			continue;

		auto& run { *active->second.subscription_run };
		if ( run.discovered_count == count.discovered_count && run.imported_count == count.imported_count ) continue;

		run.discovered_count = count.discovered_count;
		run.imported_count = count.imported_count;
		Json::Value data;
		describeSubscription( data, run.generator, run.parameters );
		data[ "mode" ] = active->second.subscription_check ? "check" : "sync";
		data[ "discovered_count" ] = Json::Int64 { count.discovered_count };
		data[ "imported_count" ] = Json::Int64 { count.imported_count };
		if ( run.previous_download_count )
			data[ "previous_download_count" ] = Json::Int64 { *run.previous_download_count };
		notifyProgress(
			subscriptionProgress( *active->second.subscription, count.session, count.root_item ),
			"subscription.progress",
			std::move( data ) );
	}
}

void ServerDownloadSessions::startSubscriptions()
{
	m_work.add( folly::coro::co_withExecutor( m_executor, runSubscriptions() ) );
}

runtime::Task<> ServerDownloadSessions::runSubscriptions()
{
	while ( !m_stopping )
	{
		try
		{
			const auto authorization { co_await folly::coro::co_awaitTry( resumeAuthorizedWork() ) };
			if ( authorization.hasException() ) log::warn( "Could not resume work waiting for OAuth authorization" );
			co_await publishSubscriptionProgress();
			co_await checkSubscriptions();
		}
		catch ( const std::exception& error )
		{
			log::warn( "Subscription scheduler pass failed: {}", error.what() );
		}

		co_await folly::coro::co_withCancellation(
			m_subscription_wake.getToken(), folly::coro::sleepReturnEarlyOnCancel( std::chrono::seconds { 5 } ) );
		m_subscription_wake = {};
	}
}

runtime::Task< db::SubscriptionRunRequest > ServerDownloadSessions::requestSubscription(
	const SubscriptionID id,
	const bool force_sync )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, requestSubscriptionOnExecutor( id, force_sync ) );
}

runtime::Task< db::SubscriptionRunRequest > ServerDownloadSessions::requestSubscriptionOnExecutor(
	const SubscriptionID id,
	const bool force_sync )
{
	if ( m_stopping ) co_return db::SubscriptionRunRequest::unavailable;

	const auto result { co_await db::requestSubscriptionRun( m_db, id, force_sync ) };
	if ( result == db::SubscriptionRunRequest::accepted )
	{
		subscriptionChanged( id );
		m_subscription_wake.requestCancellation();
	}
	co_return result;
}

} // namespace idhan::downloader
