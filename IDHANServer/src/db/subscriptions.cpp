#include "subscriptions.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< std::optional< DueSubscription > > nextSubscription(
	DBTransaction& transaction,
	std::vector< SubscriptionID > running )
{
	DBBindings bindings;
	bindings.bind( std::move( running ) );
	auto rows {
		co_await transaction
			.query(
				R"SQL(
		SELECT s.subscription_id, g.generator, g.origin, s.values::text, s.session_id,
		       s.initial_sync_complete AND NOT s.force_sync_requested
		FROM subscriptions AS s
		JOIN subscription_groups AS g USING (subscription_group_id)
		WHERE NOT s.subscription_id = ANY ($1::integer[]) AND s.enabled AND g.enabled
		  AND NOT EXISTS (
		      SELECT 1 FROM session_urls_status AS work
		      WHERE work.session_id = s.session_id AND work.status IN ('pending', 'active')
		  )
		  AND (s.run_requested
		       OR (NOT s.dead AND (s.next_run_at <= now() OR (NOT s.initial_sync_complete AND s.last_error IS NULL))))
		ORDER BY s.run_requested DESC, s.next_run_at, s.subscription_id
		LIMIT 1
		FOR UPDATE OF s SKIP LOCKED
	)SQL",
				std::move( bindings ) )
			.rows< SubscriptionID, std::string, std::string, std::string, std::optional< DownloadSessionID >, bool >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ id, generator, origin, parameters, session, initial_sync_complete ] { rows.row( 0 ) };
	co_return DueSubscription {
		.id = id,
		.generator = std::move( generator ),
		.origin = std::move( origin ),
		.parameters = std::move( parameters ),
		.session_id = session,
		.initial_sync_complete = initial_sync_complete
	};
}

runtime::Task< std::vector< PendingDownloadWork > > startSubscriptionRun(
	DBTransaction& transaction,
	const DueSubscription& subscription,
	downloader::GeneratorInvocation invocation )
{
	DBBindings bindings;
	bindings.bind( subscription.id );
	auto session { subscription.session_id };
	if ( !session )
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
	else if ( !co_await lockIdleDownloadSession( transaction, *session ) )
	{
		co_return std::vector< PendingDownloadWork > {};
	}

	DownloadSessionWork work {};
	work.generators.push_back( std::move( invocation ) );
	auto pending { co_await insertDownloadSessionWork( transaction, *session, std::move( work ) ) };
	bindings.bind( *session );
	co_await transaction
		.query(
			R"SQL(
		UPDATE subscriptions
			SET session_id = $2, run_requested = false,
			    initial_sync_complete = initial_sync_complete AND NOT force_sync_requested,
			    force_sync_requested = false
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

runtime::Task<> finishSubscriptionRun( DBContext& db, const SubscriptionID id, const std::chrono::days dead_after )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( static_cast< std::int64_t >( dead_after.count() ) );
	co_await db
		.query(
			R"SQL(
		WITH finished AS (
		    SELECT s.subscription_id, s.session_id, check_root.root_id, summary.error,
		           GREATEST(s.latest_post_at, posts.latest_post_at) AS latest_post_at
		    FROM subscriptions AS s
		    CROSS JOIN LATERAL (
		        SELECT session_url_id AS root_id, created_at
		        FROM session_urls_status
		        WHERE session_id = s.session_id AND parent_id IS NULL
		        ORDER BY session_url_id DESC
		        LIMIT 1
		    ) AS check_root
		    CROSS JOIN LATERAL (
		        SELECT max(records.posted_at) AS latest_post_at
		        FROM session_urls_status AS work
		        JOIN session_url_records AS records USING (session_url_id)
		        WHERE work.session_id = s.session_id AND work.session_url_id >= check_root.root_id
		    ) AS posts
		    CROSS JOIN LATERAL (
		        SELECT count(*) FILTER (WHERE status IN ('pending', 'active')) AS remaining,
		               min(COALESCE(error_message, 'Subscription download work failed'))
		                   FILTER (WHERE status <> 'completed') AS error
		        FROM session_urls_status
		        WHERE session_id = s.session_id AND session_url_id >= check_root.root_id
		    ) AS summary
		    WHERE s.subscription_id = $1 AND summary.remaining = 0
		      AND (s.last_finished_at IS NULL OR s.last_finished_at < check_root.created_at)
		    FOR UPDATE OF s
		), record_links AS (
		    INSERT INTO subscriptions_log (subscription_id, record_id)
		    SELECT DISTINCT finished.subscription_id, records.record_id
		    FROM finished
		    JOIN session_urls_status AS work
		        ON work.session_id = finished.session_id AND work.session_url_id >= finished.root_id
		    JOIN session_url_records AS records USING (session_url_id)
		    WHERE NOT EXISTS (
		        SELECT 1 FROM subscriptions_log AS logged
		        WHERE logged.subscription_id = finished.subscription_id AND logged.record_id = records.record_id
		    )
		)
		UPDATE subscriptions AS s
		SET last_finished_at = now(), last_error = finished.error,
		    initial_sync_complete = s.initial_sync_complete OR finished.error IS NULL,
		    latest_post_at = finished.latest_post_at,
		    dead = CASE WHEN s.run_requested OR finished.error IS NOT NULL THEN s.dead
		                ELSE COALESCE(
		                    finished.latest_post_at <= (now() AT TIME ZONE 'UTC') - $2::bigint * interval '1 day',
		                    false) END,
		    next_run_at = CASE WHEN s.run_requested THEN now()
		                       ELSE now() + g.interval_seconds * interval '1 second' END
		FROM finished, subscription_groups AS g
		WHERE s.subscription_id = finished.subscription_id AND g.subscription_group_id = s.subscription_group_id
	)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< SubscriptionRunRequest > requestSubscriptionRun(
	DBContext& db,
	const SubscriptionID id,
	const bool force_sync )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( force_sync );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		WITH requested AS (
		    UPDATE subscriptions AS s
		    SET run_requested = true, dead = false, force_sync_requested = s.force_sync_requested OR $2::boolean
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

runtime::Task< std::vector< SubscriptionGroupStatus > > subscriptionStatus( DBContext& db )
{
	const auto rows {
		co_await db
			.query( R"SQL(
		SELECT g.subscription_group_id, g.name, g.generator, g.enabled,
		       s.subscription_id, s.values::text, s.enabled AND g.enabled,
		       s.dead, s.run_requested, floor(extract(epoch FROM s.next_run_at))::bigint,
		       s.session_id, floor(extract(epoch FROM s.last_finished_at))::bigint, s.last_error,
		       ARRAY(
		           SELECT logged.record_id
		           FROM subscriptions_log AS logged
		           WHERE logged.subscription_id = s.subscription_id AND logged.record_id IS NOT NULL
		           UNION
		           SELECT linked.record_id
		           FROM session_urls_status AS work
		           JOIN session_url_records AS linked USING (session_url_id)
		           WHERE work.session_id = s.session_id
		           ORDER BY record_id
		       )
		FROM subscription_groups AS g LEFT JOIN subscriptions AS s USING (subscription_group_id)
		ORDER BY g.subscription_group_id, s.subscription_id
	)SQL" )
			.rows<
				SubscriptionGroupID,
				std::string,
				std::string,
				bool,
				std::optional< SubscriptionID >,
				std::optional< std::string >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< std::int64_t >,
				std::optional< DownloadSessionID >,
				std::optional< std::int64_t >,
				std::optional< std::string >,
				std::vector< RecordID > >()
	};
	std::vector< SubscriptionGroupStatus > groups;
	for ( auto
	      [ group_id,
	        name,
	        generator,
	        group_enabled,
	        id,
	        parameters,
	        enabled,
	        dead,
	        requested,
	        next,
	        session,
	        finished,
	        error,
	        record_ids ] : rows )
	{
		if ( groups.empty() || groups.back().id != group_id )
			groups.push_back( { group_id, std::move( name ), std::move( generator ), group_enabled, {} } );

		if ( !id ) continue;

		groups.back().items.push_back(
			{ .id = *id,
			  .parameters = std::move( *parameters ),
			  .enabled = *enabled,
			  .dead = *dead,
			  .run_requested = *requested,
			  .next_run_at = *next,
			  .session_id = session,
			  .last_finished_at = finished,
			  .last_error = std::move( error ),
			  .record_ids = std::move( record_ids ) } );
	}

	co_return groups;
}

runtime::Task< std::optional< std::vector< DownloadSessionError > > > subscriptionErrors(
	DBContext& db,
	const SubscriptionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db.query( "SELECT session_id FROM subscriptions WHERE subscription_id = $1", std::move( bindings ) )
			.rows< std::optional< DownloadSessionID > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	const auto [ session_id ] { rows.row( 0 ) };
	if ( !session_id ) co_return std::vector< DownloadSessionError > {};

	auto errors { co_await downloadSessionErrors( db, *session_id ) };
	co_return std::move( errors ).value_or( std::vector< DownloadSessionError > {} );
}

} // namespace idhan::db
