#include <stdexcept>
#include <utility>

#include "ServerDownloadSessions.hpp"
#include "idhan/http/response/ReflectedResponses.hpp"

namespace idhan::downloader
{

static void requireName( const std::string& name )
{
	if ( isBlank( name ) ) throw std::invalid_argument { "A subscription group needs a name" };
}

void ServerDownloadSessions::requireSubscriptionOrigin(
	const std::string_view generator,
	const std::string_view origin ) const
{
	const auto site { origin.empty() ? std::nullopt : std::optional< std::string > { origin } };
	(void)m_downloader.resolveSite( generator, site );
}

std::string ServerDownloadSessions::subscriptionParametersJson(
	const db::SubscriptionTarget& target,
	const GeneratorParameters& parameters ) const
{
	const auto origin { target.origin.empty() ? std::nullopt : std::optional { target.origin } };
	(void)m_downloader.resolveGenerator( target.generator, parameters, origin );

	auto values { http::serializeJson( parameters ) };
	if ( !values ) throw std::invalid_argument { values.error().message };

	return std::move( *values );
}

runtime::Task< SubscriptionGroupID > ServerDownloadSessions::createSubscriptionGroup( db::NewSubscriptionGroup group )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, createSubscriptionGroupOnExecutor( std::move( group ) ) );
}

runtime::Task< SubscriptionGroupID > ServerDownloadSessions::createSubscriptionGroupOnExecutor(
	db::NewSubscriptionGroup group )
{
	requireName( group.name );
	requireSubscriptionOrigin( group.generator, group.origin );

	const auto id { co_await db::createSubscriptionGroup( m_db, std::move( group ) ) };
	subscriptionGroupsChanged();
	co_return id;
}

runtime::Task< bool > ServerDownloadSessions::updateSubscriptionGroup(
	const SubscriptionGroupID id,
	db::SubscriptionGroupChanges changes )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, updateSubscriptionGroupOnExecutor( id, std::move( changes ) ) );
}

runtime::Task< bool > ServerDownloadSessions::updateSubscriptionGroupOnExecutor(
	const SubscriptionGroupID id,
	db::SubscriptionGroupChanges changes )
{
	if ( changes.name ) requireName( *changes.name );

	if ( changes.origin )
	{
		const auto target { co_await db::subscriptionGroupTarget( m_db, id ) };
		if ( !target ) co_return false;

		requireSubscriptionOrigin( target->generator, *changes.origin );
	}

	const bool enabling { changes.enabled.value_or( false ) };
	const bool updated { co_await db::updateSubscriptionGroup( m_db, id, std::move( changes ) ) };
	if ( updated )
	{
		subscriptionGroupsChanged();
		if ( enabling ) m_subscription_wake.requestCancellation();
	}

	co_return updated;
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSubscriptionGroup( const SubscriptionGroupID id )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, deleteSubscriptionGroupOnExecutor( id ) );
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSubscriptionGroupOnExecutor(
	const SubscriptionGroupID id )
{
	const auto removed { co_await db::deleteSubscriptionGroup( m_db, id, runningSubscriptionsOnExecutor() ) };
	if ( removed == db::DownloadRemoval::removed ) subscriptionGroupsChanged( true );
	co_return removed;
}

runtime::Task< std::optional< SubscriptionID > > ServerDownloadSessions::addSubscription(
	const SubscriptionGroupID group,
	GeneratorParameters parameters,
	const bool enabled )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, addSubscriptionOnExecutor( group, std::move( parameters ), enabled ) );
}

runtime::Task< std::optional< SubscriptionID > > ServerDownloadSessions::addSubscriptionOnExecutor(
	const SubscriptionGroupID group,
	GeneratorParameters parameters,
	const bool enabled )
{
	const auto target { co_await db::subscriptionGroupTarget( m_db, group ) };
	if ( !target ) co_return std::nullopt;

	auto values { subscriptionParametersJson( *target, parameters ) };
	const auto id { co_await db::createSubscription( m_db, group, std::move( values ), enabled ) };
	if ( id )
	{
		subscriptionChanged( *id );
		if ( enabled ) m_subscription_wake.requestCancellation();
	}

	co_return id;
}

runtime::Task< db::SubscriptionChange > ServerDownloadSessions::updateSubscription(
	const SubscriptionID id,
	std::optional< GeneratorParameters > parameters,
	const std::optional< bool > enabled )
{
	co_return co_await folly::coro::co_withExecutor(
		m_executor, updateSubscriptionOnExecutor( id, std::move( parameters ), enabled ) );
}

runtime::Task< db::SubscriptionChange > ServerDownloadSessions::updateSubscriptionOnExecutor(
	const SubscriptionID id,
	std::optional< GeneratorParameters > parameters,
	const std::optional< bool > enabled )
{
	db::SubscriptionChanges changes { .parameters = std::nullopt, .enabled = enabled };
	if ( parameters )
	{
		const auto target { co_await db::subscriptionTarget( m_db, id ) };
		if ( !target ) co_return db::SubscriptionChange::missing;

		changes.parameters = subscriptionParametersJson( *target, *parameters );
	}

	const auto result {
		co_await db::updateSubscription( m_db, id, std::move( changes ), runningSubscriptionsOnExecutor() )
	};
	const bool may_run_sooner { parameters || enabled.value_or( false ) };
	if ( result == db::SubscriptionChange::applied )
	{
		subscriptionChanged( id );
		if ( may_run_sooner ) m_subscription_wake.requestCancellation();
	}

	co_return result;
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSubscription( const SubscriptionID id )
{
	co_return co_await folly::coro::co_withExecutor( m_executor, deleteSubscriptionOnExecutor( id ) );
}

runtime::Task< db::DownloadRemoval > ServerDownloadSessions::deleteSubscriptionOnExecutor( const SubscriptionID id )
{
	const auto removed { co_await db::deleteSubscription( m_db, id, runningSubscriptionsOnExecutor() ) };
	if ( removed == db::DownloadRemoval::removed ) subscriptionGroupsChanged( true );
	co_return removed;
}

} // namespace idhan::downloader
