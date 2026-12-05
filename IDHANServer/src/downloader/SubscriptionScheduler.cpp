#include <algorithm>
#include <chrono>
#include <format>
#include <ranges>
#include <stdexcept>
#include <utility>

#include "ServerDownloadSessions.hpp"
#include "idhan/db/DBContext.hpp"
#include "logging/log.hpp"

namespace idhan::downloader
{

static Json::Value readSubscriptionObject( const std::string& text )
{
	const std::unique_ptr< Json::CharReader > reader { Json::CharReaderBuilder {}.newCharReader() };
	Json::Value value;
	if ( !reader->parse( text.data(), text.data() + text.size(), &value, nullptr ) || !value.isObject() )
		throw std::invalid_argument { "Subscription generator data must be a JSON object" };

	return value;
}

static GeneratorParameters subscriptionParameters( const std::string& text )
{
	const auto values { readSubscriptionObject( text ) };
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

runtime::Task<> ServerDownloadSessions::checkSubscriptions( const std::size_t limit )
{
	const auto active { std::ranges::count_if(
		m_active | std::views::values,
		[]( const ActiveSession& session ) { return session.subscription.has_value(); } ) };
	for ( auto count = static_cast< std::size_t >( active ); !m_stopping && count < limit; ++count )
	{
		if ( !m_restored_subscriptions.empty() )
		{
			auto& restored { m_restored_subscriptions.front() };
			schedule( restored, restored.front().subscription );
			m_restored_subscriptions.pop_front();
			continue;
		}

		auto transaction { co_await m_db.transaction() };
		const auto due { co_await db::nextSubscription( transaction, runningSubscriptionsOnExecutor() ) };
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
		schedule( work, due->id );
	}
}

void ServerDownloadSessions::startSubscriptions( const std::size_t limit )
{
	m_subscription_thread = std::jthread(
		[ this, limit ]( const std::stop_token stop )
		{
			while ( !stop.stop_requested() )
			{
				try
				{
					folly::coro::co_withExecutor( m_executor, checkSubscriptions( limit ) ).start().get();
				}
				catch ( const std::exception& error )
				{
					log::warn( "Subscription scheduler pass failed: {}", error.what() );
				}

				std::unique_lock lock { m_subscription_mutex };
				m_subscription_wake.wait_for(
					lock, stop, std::chrono::seconds { 5 }, [ this ] { return m_subscription_requested; } );
				m_subscription_requested = false;
			}
		} );
}

runtime::Task< db::SubscriptionRunRequest > ServerDownloadSessions::requestSubscription( const SubscriptionID id )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, requestSubscriptionOnExecutor( id ) );
}

runtime::Task< db::SubscriptionRunRequest > ServerDownloadSessions::requestSubscriptionOnExecutor(
	const SubscriptionID id )
{
	if ( m_stopping ) co_return db::SubscriptionRunRequest::unavailable;

	const auto result { co_await db::requestSubscriptionRun( m_db, id ) };
	if ( result == db::SubscriptionRunRequest::accepted )
	{
		const std::lock_guard lock { m_subscription_mutex };
		m_subscription_requested = true;
		m_subscription_wake.notify_one();
	}
	co_return result;
}

} // namespace idhan::downloader
