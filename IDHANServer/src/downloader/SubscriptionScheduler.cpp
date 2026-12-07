#include <folly/coro/Sleep.h>

#include <chrono>
#include <format>
#include <stdexcept>
#include <utility>
#include <vector>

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
			co_await db::failSubscriptionAdmission( transaction, due->id, std::move( error ) );
			co_await transaction.commit();
			continue;
		}

		auto work { co_await db::startSubscriptionRun( transaction, *due, std::move( *invocation ) ) };
		co_await transaction.commit();
		if ( work.empty() )
		{
			skipped_subscriptions.push_back( due->id );
			continue;
		}

		schedule( work, due->id, due->initial_sync_complete );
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
	if ( result == db::SubscriptionRunRequest::accepted ) m_subscription_wake.requestCancellation();
	co_return result;
}

} // namespace idhan::downloader
