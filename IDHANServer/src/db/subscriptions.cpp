#include "subscriptions.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< std::optional< DueSubscription > > nextSubscription( DBTransaction& transaction )
{
	auto rows {
		co_await transaction
			.query( R"SQL(
		SELECT s.subscription_id, g.generator, g.origin, s.values::text, s.session_id::integer
		FROM subscriptions AS s
		JOIN subscription_groups AS g USING (subscription_group_id)
		WHERE s.active_root_id IS NULL AND s.enabled AND g.enabled
		  AND (s.run_requested OR (s.next_run_at <= now() AND NOT s.dead))
		ORDER BY s.run_requested DESC, s.next_run_at, s.subscription_id
		LIMIT 1
		FOR UPDATE OF s SKIP LOCKED
	)SQL" )
			.rows< SubscriptionID, std::string, std::string, std::string, std::optional< DownloadSessionID > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ id, generator, origin, parameters, session ] { rows.row( 0 ) };
	co_return DueSubscription { id, std::move( generator ), std::move( origin ), std::move( parameters ), session };
}

runtime::Task< std::vector< PendingDownloadWork > > startSubscriptionRun(
	DBTransaction& transaction,
	const DueSubscription& subscription,
	downloader::GeneratorInvocation invocation )
{
	DBBindings bindings;
	bindings.bind( subscription.id );
	auto session { subscription.session_id };
	if ( session )
	{
		// Reconciliation has already saved the previous run's records to subscriptions_log.
		DBBindings session_bindings;
		session_bindings.bind( *session );
		co_await transaction
			.query( "DELETE FROM session_urls_status WHERE session_id = $1", std::move( session_bindings ) )
			.result();
	}
	else
	{
		const auto sessions {
			co_await transaction
				.query(
					R"SQL(
			INSERT INTO download_sessions (name, subscription)
			VALUES (format('Subscription #%s / %s', $1::integer, gen_random_uuid()), true)
			RETURNING session_id
		)SQL",
					bindings )
				.rows< DownloadSessionID >()
		};
		session = std::get< 0 >( sessions.row( 0 ) );
	}

	DownloadSessionWork work {};
	work.generators.push_back( std::move( invocation ) );
	auto pending { co_await insertDownloadSessionWork( transaction, *session, std::move( work ) ) };
	bindings.bind( *session );
	bindings.bind( pending.front().id );
	co_await transaction
		.query(
			R"SQL(
		UPDATE subscriptions
		SET session_id = $2, active_root_id = $3, run_requested = false
		WHERE subscription_id = $1
	)SQL",
			std::move( bindings ) )
		.result();
	co_return pending;
}

runtime::Task<> failSubscriptionAdmission( DBTransaction& transaction, const SubscriptionID id, std::string error )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( error );
	co_await transaction
		.query(
			R"SQL(
		UPDATE subscriptions AS s
		SET last_error = $2, last_finished_at = now(), run_requested = false,
		    next_run_at = now() + g.interval_seconds * interval '1 second'
		FROM subscription_groups AS g
		WHERE s.subscription_id = $1 AND g.subscription_group_id = s.subscription_group_id
	)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task<> reconcileSubscriptionRuns( DBContext& db )
{
	auto transaction { co_await db.transaction() };
	co_await transaction
		.query( R"SQL(
		WITH finished AS (
		    SELECT s.subscription_id, s.session_id,
		           CASE WHEN root.session_url_id IS NULL THEN 'Subscription generator work is missing'
		                ELSE summary.error END AS error
		    FROM subscriptions AS s
		    LEFT JOIN session_urls_status AS root
		      ON root.session_id = s.session_id AND root.session_url_id = s.active_root_id
		    CROSS JOIN LATERAL (
		        SELECT count(*) FILTER (WHERE status IN ('pending', 'active')) AS remaining,
		               min(COALESCE(error_message, 'Subscription download work failed'))
		                   FILTER (WHERE status <> 'completed') AS error
		        FROM session_urls_status
		        WHERE session_id = s.session_id
		    ) AS summary
		    WHERE s.active_root_id IS NOT NULL AND summary.remaining = 0
		    FOR UPDATE OF s
		), record_links AS (
		    INSERT INTO subscriptions_log (subscription_id, record_id)
		    SELECT DISTINCT finished.subscription_id, records.record_id
		    FROM finished
		    JOIN session_urls_status AS work ON work.session_id = finished.session_id
		    JOIN session_url_records AS records USING (session_url_id)
		    WHERE NOT EXISTS (
		        SELECT 1 FROM subscriptions_log AS logged
		        WHERE logged.subscription_id = finished.subscription_id AND logged.record_id = records.record_id
		    )
		)
		UPDATE subscriptions AS s
		SET active_root_id = NULL,
		    last_finished_at = now(), last_error = finished.error,
		    initial_sync_complete = s.initial_sync_complete OR finished.error IS NULL,
		    next_run_at = CASE WHEN s.run_requested THEN now()
		                       ELSE now() + g.interval_seconds * interval '1 second' END
		FROM finished, subscription_groups AS g
		WHERE s.subscription_id = finished.subscription_id AND g.subscription_group_id = s.subscription_group_id
	)SQL" )
		.result();
	co_await transaction.commit();
}

runtime::Task< SubscriptionRunRequest > requestSubscriptionRun( DBContext& db, const SubscriptionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		WITH requested AS (
		    UPDATE subscriptions AS s SET run_requested = true
		    FROM subscription_groups AS g
		    WHERE s.subscription_id = $1 AND s.subscription_group_id = g.subscription_group_id
		      AND s.enabled AND g.enabled
		    RETURNING s.subscription_id
		)
		SELECT EXISTS (SELECT 1 FROM requested), EXISTS (SELECT 1 FROM subscriptions WHERE subscription_id = $1)
	)SQL",
				std::move( bindings ) )
			.rows< bool, bool >()
	};
	const auto [ requested, exists ] { rows.row( 0 ) };
	if ( requested ) co_return SubscriptionRunRequest::accepted;
	co_return exists ? SubscriptionRunRequest::disabled : SubscriptionRunRequest::missing;
}

runtime::Task< std::vector< SubscriptionStatus > > subscriptionStatus( DBContext& db )
{
	const auto rows {
		co_await db
			.query( R"SQL(
		SELECT s.subscription_id, g.name, g.generator, s.values::text, s.enabled AND g.enabled,
		       s.dead, s.run_requested, floor(extract(epoch FROM s.next_run_at))::bigint,
		       s.session_id::integer, s.active_root_id IS NOT NULL,
		       floor(extract(epoch FROM s.last_finished_at))::bigint, s.last_error
		FROM subscriptions AS s JOIN subscription_groups AS g USING (subscription_group_id)
		ORDER BY s.subscription_id
	)SQL" )
			.rows<
				SubscriptionID,
				std::string,
				std::string,
				std::string,
				bool,
				bool,
				bool,
				std::int64_t,
				std::optional< DownloadSessionID >,
				bool,
				std::optional< std::int64_t >,
				std::optional< std::string > >()
	};
	std::vector< SubscriptionStatus > status;
	status.reserve( rows.size() );
	for ( auto [ id, group, generator, parameters, enabled, dead, requested, next, session, active, finished, error ] :
	      rows )
		status.push_back(
			{ id,
			  std::move( group ),
			  std::move( generator ),
			  std::move( parameters ),
			  enabled,
			  dead,
			  requested,
			  next,
			  session,
			  active,
			  finished,
			  std::move( error ) } );
	co_return status;
}

} // namespace idhan::db
