#include "subscriptions.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/SensitiveQuery.hpp"

namespace idhan::db
{

static constexpr auto readySubscription { R"SQL(
	s.enabled AND g.enabled
	AND NOT EXISTS (
	    SELECT 1 FROM session_urls_status AS work
	    WHERE work.session_id = s.session_id AND work.status IN ('pending', 'active')
	)
	AND (s.run_requested
	     OR (NOT s.dead AND (s.next_run_at <= now() OR (NOT s.initial_sync_complete AND s.last_error IS NULL))
	         AND (g.last_run_finished_at IS NULL
	              OR g.last_run_finished_at + g.idle_seconds * interval '1 second' <= now() AT TIME ZONE 'UTC')))
)SQL" };

runtime::Task< std::optional< DueSubscription > > nextSubscription(
	DBTransaction& transaction,
	std::vector< SubscriptionID > running,
	std::vector< SubscriptionID > skipped )
{
	DBBindings bindings;
	bindings.bind( std::move( running ) );
	bindings.bind( std::move( skipped ) );
	auto rows {
		co_await transaction
			.query(
				std::format(
					R"SQL(
		WITH busy AS (
		    SELECT subscription_group_id, count(*) AS running
		    FROM subscriptions
		    WHERE subscription_id = ANY ($1::integer[])
		    GROUP BY subscription_group_id
		)
		SELECT s.subscription_id, g.generator, g.origin, s.values::text, s.session_id,
		       s.initial_sync_complete AND NOT s.force_sync_requested,
		       (SELECT count(DISTINCT record_id) FROM subscriptions_log WHERE subscription_id = s.subscription_id)
		FROM subscriptions AS s
		JOIN subscription_groups AS g USING (subscription_group_id)
		LEFT JOIN busy USING (subscription_group_id)
		WHERE NOT s.subscription_id = ANY ($1::integer[]) AND NOT s.subscription_id = ANY ($2::integer[])
		  AND COALESCE(busy.running, 0) < g.max_running
		  AND (s.run_requested OR g.idle_seconds = 0 OR busy.running IS NULL)
		  AND ({})
		ORDER BY s.run_requested DESC, s.next_run_at, s.subscription_id
		LIMIT 1
		FOR UPDATE OF s SKIP LOCKED
	)SQL",
					readySubscription ),
				std::move( bindings ) )
			.rows<
				SubscriptionID,
				std::string,
				std::string,
				std::string,
				std::optional< DownloadSessionID >,
				bool,
				std::int64_t >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ id, generator, origin, parameters, session, initial_sync_complete, previous_downloads ] { rows.row( 0 ) };
	co_return DueSubscription {
		.id = id,
		.generator = std::move( generator ),
		.origin = std::move( origin ),
		.parameters = std::move( parameters ),
		.session_id = session,
		.initial_sync_complete = initial_sync_complete,
		.previous_download_count = previous_downloads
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

runtime::Task< std::optional< SubscriptionAdmissionError > > failSubscriptionAdmission(
	DBTransaction& transaction,
	const SubscriptionID id,
	std::string error )
{
	if ( auto redacted { downloader::redactUrls( error ) } ) error = std::move( *redacted );

	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( error );
	auto rows {
		co_await transaction
			.query(
				R"SQL(
		UPDATE subscriptions AS s
		SET last_error = $2, last_finished_at = now(), last_imported_count = 0, run_requested = false,
		    next_run_at = now() + LEAST(g.max_interval_seconds, GREATEST(g.min_interval_seconds, g.interval_seconds))
		                          * interval '1 second'
		FROM subscription_groups AS g
		WHERE s.subscription_id = $1 AND g.subscription_group_id = s.subscription_group_id
		RETURNING floor(extract(epoch FROM s.next_run_at))::bigint, s.last_error
	)SQL",
				std::move( bindings ) )
			.rows< std::int64_t, std::string >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ next_run_at, message ] { rows.row( 0 ) };
	co_return SubscriptionAdmissionError { next_run_at, std::move( message ) };
}

runtime::Task< std::vector< SubscriptionProgress > > liveSubscriptionProgress(
	DBContext& db,
	std::vector< DownloadSessionID > sessions )
{
	if ( sessions.empty() ) co_return std::vector< SubscriptionProgress > {};

	// The same root boundary is used by finishSubscriptionRun. Include the generator itself.
	DBBindings bindings;
	bindings.bind( std::move( sessions ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
				SELECT s.session_id, s.subscription_id, root.run_id,
				       count(*) FILTER (WHERE work.status NOT IN ('pending', 'active')),
				       count(*), count(*) FILTER (WHERE work.status = 'failed_error')
				FROM subscriptions AS s
				CROSS JOIN LATERAL (
				    SELECT session_url_id AS run_id FROM session_urls_status
				    WHERE session_id = s.session_id AND parent_id IS NULL
				    ORDER BY session_url_id DESC LIMIT 1
				) AS root
				JOIN session_urls_status AS work ON work.session_id = s.session_id
				    AND work.session_url_id >= root.run_id
				WHERE s.session_id = ANY ($1::integer[])
				GROUP BY s.session_id, s.subscription_id, root.run_id
			)SQL",
				std::move( bindings ) )
			.rows< DownloadSessionID, SubscriptionID, SessionUrlID, std::int64_t, std::int64_t, std::int64_t >()
	};
	std::vector< SubscriptionProgress > result;
	result.reserve( rows.size() );
	for ( const auto& [ session, subscription, root, done, total, failed ] : rows )
		result.push_back( { session, subscription, root, done, total, failed } );

	co_return result;
}

runtime::Task< std::vector< SubscriptionRunCounts > > subscriptionRunCounts(
	DBContext& db,
	std::vector< SessionUrlID > roots,
	const bool include_previous_downloads )
{
	if ( roots.empty() ) co_return std::vector< SubscriptionRunCounts > {};

	DBBindings bindings;
	bindings.bind( std::move( roots ) );
	bindings.bind( include_previous_downloads );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		SELECT root.session_id, root.session_url_id, discovered.count, imported.count,
		       CASE WHEN $2::boolean THEN (
		           SELECT count(DISTINCT log.record_id)
		           FROM subscriptions_log AS log
		           WHERE log.subscription_id = s.subscription_id
		       ) END,
		       CASE WHEN $2::boolean THEN g.generator ELSE '' END,
		       CASE WHEN $2::boolean THEN s.values::text ELSE '' END
		FROM session_urls_status AS root
		JOIN subscriptions AS s ON s.session_id = root.session_id
		JOIN subscription_groups AS g ON g.subscription_group_id = s.subscription_group_id
		LEFT JOIN LATERAL (
		    SELECT next_root.session_url_id AS id
		    FROM session_urls_status AS next_root
		    WHERE next_root.session_id = root.session_id AND next_root.parent_id IS NULL
		      AND next_root.session_url_id > root.session_url_id
		    ORDER BY next_root.session_url_id
		    LIMIT 1
		) AS next_run ON true
		CROSS JOIN LATERAL (
		    SELECT count(*) AS count
		    FROM session_urls_status AS work
		    WHERE work.session_id = root.session_id AND work.session_url_id > root.session_url_id
		      AND work.parent_id IS NOT NULL
		      AND (next_run.id IS NULL OR work.session_url_id < next_run.id)
		) AS discovered
		CROSS JOIN LATERAL (
		    SELECT count(*) AS count
		    FROM session_urls_status AS work
		    JOIN session_url_records AS result USING (session_url_id)
		    WHERE work.session_id = root.session_id AND work.session_url_id >= root.session_url_id
		      AND result.existing IS FALSE
		      AND (next_run.id IS NULL OR work.session_url_id < next_run.id)
		) AS imported
		WHERE root.session_url_id = ANY ($1::integer[])
	)SQL",
				std::move( bindings ) )
			.rows<
				DownloadSessionID,
				SessionUrlID,
				std::int64_t,
				std::int64_t,
				std::optional< std::int64_t >,
				std::string,
				std::string >()
	};
	std::vector< SubscriptionRunCounts > result;
	result.reserve( rows.size() );
	for ( auto [ session, root, discovered, imported, previous, generator, parameters ] : rows )
		result.push_back(
			{ session, root, discovered, imported, previous, std::move( generator ), std::move( parameters ) } );

	co_return result;
}

runtime::Task< std::optional< FinishedSubscriptionRun > > finishSubscriptionRun(
	DBContext& db,
	const SubscriptionID id )
{
	auto transaction { co_await db.transaction() };
	DBBindings bindings;
	bindings.bind( id );
	// Schedule edits also lock the group before updating its subscriptions.
	co_await transaction
		.query(
			"SELECT g.subscription_group_id FROM subscription_groups AS g "
			"JOIN subscriptions AS s USING (subscription_group_id) WHERE s.subscription_id = $1 "
			"FOR NO KEY UPDATE OF g",
			bindings )
		.result();

	auto rows {
		co_await transaction
			.query(
				R"SQL(
		WITH finished AS (
		    SELECT s.subscription_id, s.subscription_group_id, s.session_id, check_root.root_id, check_root.created_at AS started_at,
		           summary.error,
		           summary.discovered_count,
		           (SELECT count(*) FROM session_urls_status AS work
		            JOIN session_url_records AS result USING (session_url_id)
		            WHERE work.session_id = s.session_id AND work.session_url_id >= check_root.root_id
		              AND result.existing IS FALSE) AS imported_count,
		           (SELECT count(DISTINCT record_id) FROM subscriptions_log WHERE subscription_id = s.subscription_id)
		               AS previous_download_count,
		           GREATEST(s.latest_post_at, posts.latest_post_at) AS latest_post_at,
		           posts.recent_count AS rate_post_count,
		           floor(extract(epoch FROM posts.rate_window))::bigint AS rate_window_seconds,
		           extract(epoch FROM posts.rate_window) / NULLIF(posts.recent_count, 0) AS seconds_per_post
		    FROM subscriptions AS s
		    JOIN subscription_groups AS g USING (subscription_group_id)
		    CROSS JOIN LATERAL (
		        SELECT root.session_url_id AS root_id, root.created_at, generator.payload
		        FROM session_urls_status AS root
		        LEFT JOIN session_generator_invocation AS generator USING (session_url_id)
		        WHERE root.session_id = s.session_id AND root.parent_id IS NULL
		        ORDER BY root.session_url_id DESC
		        LIMIT 1
		    ) AS check_root
		    CROSS JOIN LATERAL (
		        SELECT max(observed.posted_at) AS latest_post_at,
		               count(*) FILTER (WHERE recent) AS recent_count,
		               CASE WHEN count(*) > 0 THEN
		                   LEAST(g.death_period_seconds * interval '1 second',
		                         GREATEST(interval '30 seconds', (now() AT TIME ZONE 'UTC') - min(observed.posted_at)))
		               END AS rate_window
		        FROM (
		            SELECT DISTINCT times.url_id, times.posted_at,
		                   times.posted_at >= (now() AT TIME ZONE 'UTC') - g.death_period_seconds * interval '1 second'
		                       AS recent
		            FROM session_urls_status AS work
		            JOIN session_url_records AS result USING (session_url_id)
		            CROSS JOIN LATERAL (
		                SELECT generator.payload
		                FROM session_urls_status AS root
		                LEFT JOIN session_generator_invocation AS generator USING (session_url_id)
		                WHERE root.session_id = work.session_id AND root.parent_id IS NULL
		                  AND root.session_url_id <= work.session_url_id
		                ORDER BY root.session_url_id DESC
		                LIMIT 1
		            ) AS run
		            CROSS JOIN LATERAL (
		                SELECT url_id
		                FROM (
		                    SELECT u.url_id, (u.url_id = work.url_id OR u.url = work.url) AS matches_work,
		                           count(*) OVER () AS post_count
		                    FROM url_mappings AS mapping
		                    JOIN urls AS u USING (url_id)
		                    WHERE mapping.record_id = result.record_id AND u.url_type = 'post'
		                ) AS candidates
		                WHERE matches_work OR post_count = 1
		            ) AS post
		            JOIN url_post_times AS times ON times.url_id = post.url_id
		            WHERE work.session_id = s.session_id
		              AND run.payload = check_root.payload
		              AND times.posted_at <= now() AT TIME ZONE 'UTC'
		        ) AS observed
		    ) AS posts
		    CROSS JOIN LATERAL (
		        SELECT count(*) FILTER (WHERE status IN ('pending', 'active')) AS remaining,
			               count(*) FILTER (WHERE parent_id IS NOT NULL) AS discovered_count,
		               min(COALESCE(error_message, 'Subscription download work failed'))
		                   FILTER (WHERE status NOT IN ('completed', 'skipped')) AS error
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
		), group_finished AS (
		    UPDATE subscription_groups AS g
		    SET last_run_finished_at = now() AT TIME ZONE 'UTC'
		    FROM finished
		    WHERE g.subscription_group_id = finished.subscription_group_id
		)
		UPDATE subscriptions AS s
		SET last_finished_at = now(), last_error = finished.error, last_imported_count = finished.imported_count,
		    last_successful_run_started_at = CASE WHEN finished.error IS NULL THEN finished.started_at
		                                         ELSE s.last_successful_run_started_at END,
		    initial_sync_complete = s.initial_sync_complete OR finished.error IS NULL,
		    latest_post_at = finished.latest_post_at,
		    seconds_per_post = CASE WHEN finished.error IS NULL THEN finished.seconds_per_post END,
		    rate_post_count = CASE WHEN finished.error IS NULL THEN finished.rate_post_count END,
		    rate_window_seconds = CASE WHEN finished.error IS NULL THEN finished.rate_window_seconds END,
		    dead = CASE WHEN s.run_requested OR finished.error IS NOT NULL THEN s.dead
		                ELSE COALESCE(
		                    GREATEST(finished.rate_post_count,
		                             CASE WHEN finished.latest_post_at >= (now() AT TIME ZONE 'UTC')
		                                       - g.death_period_seconds * interval '1 second' THEN 1 ELSE 0 END)
		                        * g.death_period_seconds
		                        < g.death_post_count * finished.rate_window_seconds,
		                    false) END,
		    next_run_at = CASE WHEN s.run_requested THEN now()
		                       ELSE now() + interval '1 second' * LEAST(g.max_interval_seconds,
		                            GREATEST(g.min_interval_seconds, CASE
		                                WHEN finished.error IS NOT NULL OR finished.seconds_per_post IS NULL
		                                     THEN g.interval_seconds
		                                ELSE GREATEST(ceil(finished.seconds_per_post * g.target_files_per_check),
		                                              ceil(0.25 * extract(epoch FROM
		                                                  (now() AT TIME ZONE 'UTC') - finished.latest_post_at)))
		                                END))
		                  END
		FROM finished, subscription_groups AS g
		WHERE s.subscription_id = finished.subscription_id AND g.subscription_group_id = s.subscription_group_id
		RETURNING s.session_id, finished.root_id, floor(extract(epoch FROM s.next_run_at))::bigint,
		          s.initial_sync_complete, s.dead, s.last_error, finished.discovered_count, finished.imported_count,
		          finished.previous_download_count, g.generator, s.values::text
	)SQL",
				std::move( bindings ) )
			.rows<
				DownloadSessionID,
				SessionUrlID,
				std::int64_t,
				bool,
				bool,
				std::optional< std::string >,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::string,
				std::string >()
	};
	co_await transaction.commit();
	if ( rows.empty() ) co_return std::nullopt;

	auto [ session, root, next_run_at, synced, dead, error, discovered, imported, previous, generator, parameters ] {
		rows.row( 0 )
	};
	co_return FinishedSubscriptionRun {
		session,
		root,
		next_run_at,
		synced,
		dead,
		std::move( error ),
		discovered,
		imported,
		previous,
		std::move( generator ),
		std::move( parameters )
	};
}

runtime::Task< std::optional< std::int64_t > > subscriptionLastRun( DBContext& db, const SubscriptionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				"SELECT floor(extract(epoch FROM last_successful_run_started_at))::bigint "
				"FROM subscriptions WHERE subscription_id = $1",
				std::move( bindings ) )
			.rows< std::optional< std::int64_t > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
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

runtime::Task< std::optional< std::vector< RecordID > > > subscriptionRecords(
	DBContext& db,
	const SubscriptionID id,
	const std::int32_t limit )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( limit );
	const auto rows {
		co_await db
			.query(
				R"SQL(
			SELECT ARRAY(
			    SELECT linked.record_id FROM (
			        SELECT log.record_id FROM subscriptions_log AS log
			        WHERE log.subscription_id = s.subscription_id AND log.record_id IS NOT NULL
			        UNION
			        SELECT result.record_id FROM session_urls_status AS work
			        JOIN session_url_records AS result USING (session_url_id)
			        WHERE work.session_id = s.session_id
			    ) AS linked
			    -- Newest post first. Record IDs follow import order, which a first sync runs newest post
			    -- first, and a record that was already in IDHAN keeps its older ID; they only break ties
			    -- and order records without a known post time, which go last.
			    LEFT JOIN LATERAL (
			        SELECT max(times.posted_at) AS posted_at
			        FROM url_mappings AS mapping
			        JOIN url_post_times AS times USING (url_id)
			        WHERE mapping.record_id = linked.record_id
			    ) AS post ON true
			    ORDER BY post.posted_at DESC NULLS LAST, linked.record_id DESC
			    LIMIT NULLIF($2::integer, 0)
			)
			FROM subscriptions AS s WHERE s.subscription_id = $1
		)SQL",
				std::move( bindings ) )
			.rows< std::vector< RecordID > >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< std::vector< SubscriptionGroupStatus > > subscriptionStatus(
	DBContext& db,
	const bool include_records,
	std::optional< std::vector< SubscriptionID > > affected )
{
	DBBindings bindings;
	bindings.bind( include_records );
	bindings.bind( std::move( affected ) );
	const auto rows {
		co_await db
			.query(
				std::format(
					R"SQL(
		SELECT g.subscription_group_id, g.name, g.generator, g.origin, g.interval_seconds, g.min_interval_seconds,
		       g.max_interval_seconds, g.target_files_per_check, g.max_running,
		       g.idle_seconds, g.death_post_count, g.death_period_seconds,
		       CASE WHEN g.last_run_finished_at + g.idle_seconds * interval '1 second' > now() AT TIME ZONE 'UTC'
		            THEN floor(extract(epoch FROM g.last_run_finished_at + g.idle_seconds * interval '1 second'))::bigint
		       END,
		       g.enabled, s.subscription_id, s.values::text, s.enabled AND g.enabled,
		       s.dead, s.run_requested, s.initial_sync_complete, floor(extract(epoch FROM s.next_run_at))::bigint,
		       s.session_id, floor(extract(epoch FROM s.last_finished_at))::bigint, s.last_error, s.seconds_per_post,
		       s.rate_post_count, s.rate_window_seconds, s.last_imported_count,
		       floor(extract(epoch FROM s.latest_post_at))::bigint, ({}) IS TRUE,
		       records.record_count, records.record_ids
		FROM subscription_groups AS g LEFT JOIN subscriptions AS s USING (subscription_group_id)
		LEFT JOIN LATERAL (
		    SELECT count(*)::bigint AS record_count,
		           CASE WHEN $1::boolean THEN array_agg(record_id ORDER BY record_id) END AS record_ids
		    FROM (
		        SELECT logged.record_id
		        FROM subscriptions_log AS logged
		        WHERE logged.subscription_id = s.subscription_id AND logged.record_id IS NOT NULL
		        UNION
		        SELECT linked.record_id
		        FROM session_urls_status AS work
		        JOIN session_url_records AS linked USING (session_url_id)
		        WHERE work.session_id = s.session_id
		    ) AS linked_records
		) AS records ON true
		WHERE $2::integer[] IS NULL OR s.subscription_id = ANY ($2)
		ORDER BY g.subscription_group_id, s.subscription_id
	)SQL",
					readySubscription ),
				std::move( bindings ) )
			.rows<
				SubscriptionGroupID,
				std::string,
				std::string,
				std::string,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int32_t,
				std::int32_t,
				std::int64_t,
				std::int32_t,
				std::int64_t,
				std::optional< std::int64_t >,
				bool,
				std::optional< SubscriptionID >,
				std::optional< std::string >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< bool >,
				std::optional< std::int64_t >,
				std::optional< DownloadSessionID >,
				std::optional< std::int64_t >,
				std::optional< std::string >,
				std::optional< double >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				std::optional< std::int64_t >,
				bool,
				std::int64_t,
				std::optional< std::vector< RecordID > > >()
	};
	std::vector< SubscriptionGroupStatus > groups;
	for (
		auto
		[ group_id,
		  name,
		  generator,
		  origin,
		  interval_seconds,
		  min_interval_seconds,
		  max_interval_seconds,
		  target_files_per_check,
		  max_running,
		  idle_seconds,
		  death_post_count,
		  death_period_seconds,
		  idle_until,
		  group_enabled,
		  id,
		  parameters,
		  enabled,
		  dead,
		  requested,
		  synced,
		  next,
		  session,
		  finished,
		  error,
		  seconds_per_post,
		  rate_post_count,
		  rate_window_seconds,
		  last_imported_count,
		  latest_post_at,
		  ready,
		  record_count,
		  record_ids ] : rows )
	{
		if ( groups.empty() || groups.back().id != group_id )
			groups.push_back(
				{ .id = group_id,
				  .name = std::move( name ),
				  .generator = std::move( generator ),
				  .origin = std::move( origin ),
				  .interval_seconds = interval_seconds,
				  .min_interval_seconds = min_interval_seconds,
				  .max_interval_seconds = max_interval_seconds,
				  .target_files_per_check = target_files_per_check,
				  .max_running = max_running,
				  .idle_seconds = idle_seconds,
				  .death_post_count = death_post_count,
				  .death_period_seconds = death_period_seconds,
				  .idle_until = idle_until,
				  .enabled = group_enabled,
				  .items = {} } );

		if ( !id ) continue;

		groups.back().items.push_back(
			{ .id = *id,
			  .parameters = std::move( *parameters ),
			  .enabled = *enabled,
			  .dead = *dead,
			  .run_requested = *requested,
			  .initial_sync_complete = *synced,
			  .next_run_at = *next,
			  .session_id = session,
			  .last_finished_at = finished,
			  .last_error = std::move( error ),
			  .seconds_per_post = seconds_per_post,
			  .rate_post_count = rate_post_count,
			  .rate_window_seconds = rate_window_seconds,
			  .last_imported_count = last_imported_count,
			  .latest_post_at = latest_post_at,
			  .ready = ready,
			  .record_count = record_count,
			  .record_ids = std::move( record_ids ).value_or( std::vector< RecordID > {} ) } );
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

static runtime::Task<> deleteDownloadSessions( DBTransaction& transaction, std::vector< DownloadSessionID > sessions )
{
	if ( sessions.empty() ) co_return;

	DBBindings bindings;
	bindings.bind( std::move( sessions ) );
	co_await transaction
		.query( "DELETE FROM download_sessions WHERE session_id = ANY ($1::integer[])", std::move( bindings ) )
		.result();
}

runtime::Task< SubscriptionGroupID > createSubscriptionGroup( DBContext& db, NewSubscriptionGroup group )
{
	DBBindings bindings;
	bindings.bind( std::move( group.name ) );
	bindings.bind( std::move( group.generator ) );
	bindings.bind( std::move( group.origin ) );
	bindings.bind( group.interval_seconds );
	bindings.bind( group.enabled );
	bindings.bind( group.max_running );
	bindings.bind( group.idle_seconds );
	bindings.bind( group.target_files_per_check );
	bindings.bind( group.death_post_count );
	bindings.bind( group.death_period_seconds );
	bindings.bind( group.min_interval_seconds );
	bindings.bind( group.max_interval_seconds );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		INSERT INTO subscription_groups (name, generator, origin, interval_seconds, enabled, max_running, idle_seconds,
		                                 target_files_per_check, death_post_count, death_period_seconds,
		                                 min_interval_seconds, max_interval_seconds)
		VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12)
		RETURNING subscription_group_id
	)SQL",
				std::move( bindings ) )
			.rows< SubscriptionGroupID >()
	};
	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< bool > updateSubscriptionGroup(
	DBContext& db,
	const SubscriptionGroupID id,
	SubscriptionGroupChanges changes )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( std::move( changes.name ) );
	bindings.bind( std::move( changes.origin ) );
	bindings.bind( changes.interval_seconds );
	bindings.bind( changes.enabled );
	bindings.bind( changes.max_running );
	bindings.bind( changes.idle_seconds );
	bindings.bind( changes.target_files_per_check );
	bindings.bind( changes.death_post_count );
	bindings.bind( changes.death_period_seconds );
	bindings.bind( changes.min_interval_seconds );
	bindings.bind( changes.max_interval_seconds );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		WITH changed AS (
		    UPDATE subscription_groups
		    SET name = COALESCE($2::text, name), origin = COALESCE($3::text, origin),
		        interval_seconds = COALESCE($4::bigint, interval_seconds), enabled = COALESCE($5::boolean, enabled),
		        max_running = COALESCE($6::integer, max_running),
		        idle_seconds = COALESCE($7::bigint, idle_seconds),
		        target_files_per_check = COALESCE($8::integer, target_files_per_check),
		        death_post_count = COALESCE($9::integer, death_post_count),
		        death_period_seconds = COALESCE($10::bigint, death_period_seconds),
		        min_interval_seconds = COALESCE($11::bigint, min_interval_seconds),
		        max_interval_seconds = COALESCE($12::bigint, max_interval_seconds)
		    WHERE subscription_group_id = $1
		    RETURNING subscription_group_id, interval_seconds, min_interval_seconds, max_interval_seconds,
		              target_files_per_check
		), rescheduled AS (
		    UPDATE subscriptions AS s
		    SET next_run_at = s.last_finished_at + interval '1 second' * LEAST(changed.max_interval_seconds,
		        GREATEST(changed.min_interval_seconds, CASE
		            WHEN s.last_error IS NOT NULL OR s.seconds_per_post IS NULL THEN changed.interval_seconds
		            ELSE GREATEST(ceil(s.seconds_per_post * changed.target_files_per_check),
		                          ceil(0.25 * extract(epoch FROM
		                              (s.last_finished_at AT TIME ZONE 'UTC') - s.latest_post_at))) END))
		    FROM changed
		    WHERE ($4::bigint IS NOT NULL OR $8::integer IS NOT NULL OR $11::bigint IS NOT NULL
		           OR $12::bigint IS NOT NULL)
		      AND s.subscription_group_id = changed.subscription_group_id
		      AND s.last_finished_at IS NOT NULL AND NOT s.run_requested
		      AND (s.initial_sync_complete OR s.last_error IS NOT NULL)
		)
		SELECT subscription_group_id FROM changed
	)SQL",
				std::move( bindings ) )
			.rows< SubscriptionGroupID >()
	};
	co_return !rows.empty();
}

runtime::Task< DownloadRemoval > deleteSubscriptionGroup(
	DBContext& db,
	const SubscriptionGroupID id,
	std::vector< SubscriptionID > running )
{
	auto transaction { co_await db.transaction() };

	DBBindings bindings;
	bindings.bind( id );

	// Holding the group row blocks new subscriptions from joining it until the delete commits.
	const auto groups {
		co_await transaction
			.query(
				"SELECT subscription_group_id FROM subscription_groups WHERE subscription_group_id = $1 FOR UPDATE",
				bindings )
			.rows< SubscriptionGroupID >()
	};
	if ( groups.empty() ) co_return DownloadRemoval::missing;

	const auto rows {
		co_await transaction
			.query(
				"SELECT subscription_id, session_id FROM subscriptions WHERE subscription_group_id = $1 FOR UPDATE",
				bindings )
			.rows< SubscriptionID, std::optional< DownloadSessionID > >()
	};
	std::vector< DownloadSessionID > sessions;
	for ( const auto& [ subscription, session ] : rows )
	{
		if ( std::ranges::contains( running, subscription ) ) co_return DownloadRemoval::busy;

		if ( session ) sessions.push_back( *session );
	}

	if ( !co_await lockRemovableDownloadSessions( transaction, sessions ) ) co_return DownloadRemoval::busy;

	co_await transaction
		.query( "DELETE FROM subscription_groups WHERE subscription_group_id = $1", std::move( bindings ) )
		.result();
	co_await deleteDownloadSessions( transaction, std::move( sessions ) );
	co_await transaction.commit();
	co_return DownloadRemoval::removed;
}

runtime::Task< std::optional< SubscriptionTarget > > subscriptionGroupTarget(
	DBContext& db,
	const SubscriptionGroupID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				"SELECT generator, origin FROM subscription_groups WHERE subscription_group_id = $1",
				std::move( bindings ) )
			.rows< std::string, std::string >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ generator, origin ] { rows.row( 0 ) };
	co_return SubscriptionTarget { std::move( generator ), std::move( origin ) };
}

runtime::Task< std::optional< SubscriptionTarget > > subscriptionTarget( DBContext& db, const SubscriptionID id )
{
	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		SELECT g.generator, g.origin
		FROM subscriptions AS s
		JOIN subscription_groups AS g USING (subscription_group_id)
		WHERE s.subscription_id = $1
	)SQL",
				std::move( bindings ) )
			.rows< std::string, std::string >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ generator, origin ] { rows.row( 0 ) };
	co_return SubscriptionTarget { std::move( generator ), std::move( origin ) };
}

runtime::Task< std::optional< SubscriptionID > > createSubscription(
	DBContext& db,
	const SubscriptionGroupID group,
	std::string parameters,
	const bool enabled )
{
	DBBindings bindings;
	bindings.bind( group );
	bindings.bind( std::move( parameters ) );
	bindings.bind( enabled );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		INSERT INTO subscriptions (subscription_group_id, values, enabled)
		SELECT subscription_group_id, $2::json, $3
		FROM subscription_groups
		WHERE subscription_group_id = $1
		RETURNING subscription_id
	)SQL",
				std::move( bindings ) )
			.rows< SubscriptionID >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	co_return std::get< 0 >( rows.row( 0 ) );
}

runtime::Task< SubscriptionChange > updateSubscription(
	DBContext& db,
	const SubscriptionID id,
	SubscriptionChanges changes,
	std::vector< SubscriptionID > running )
{
	auto transaction { co_await db.transaction() };

	DBBindings lookup;
	lookup.bind( id );
	lookup.bind( changes.parameters );
	const auto rows {
		co_await transaction
			.query(
				R"SQL(
		SELECT session_id, COALESCE($2::jsonb <> values::jsonb, false)
		FROM subscriptions
		WHERE subscription_id = $1
		FOR UPDATE
	)SQL",
				std::move( lookup ) )
			.rows< std::optional< DownloadSessionID >, bool >()
	};
	if ( rows.empty() ) co_return SubscriptionChange::missing;

	const auto [ session, query_changed ] { rows.row( 0 ) };
	if ( query_changed )
	{
		if ( std::ranges::contains( running, id ) ) co_return SubscriptionChange::busy;

		std::vector< DownloadSessionID > sessions;
		if ( session ) sessions.push_back( *session );
		if ( !co_await lockRemovableDownloadSessions( transaction, std::move( sessions ) ) )
			co_return SubscriptionChange::busy;
	}

	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( std::move( changes.parameters ) );
	bindings.bind( changes.enabled );
	bindings.bind( query_changed );
	co_await transaction
		.query(
			R"SQL(
		UPDATE subscriptions
		SET enabled = COALESCE($3::boolean, enabled),
		    values = CASE WHEN $4::boolean THEN $2::json ELSE values END,
		    initial_sync_complete = initial_sync_complete AND NOT $4::boolean,
		    latest_post_at = CASE WHEN $4::boolean THEN NULL ELSE latest_post_at END,
		    seconds_per_post = CASE WHEN $4::boolean THEN NULL ELSE seconds_per_post END,
		    rate_post_count = CASE WHEN $4::boolean THEN NULL ELSE rate_post_count END,
		    rate_window_seconds = CASE WHEN $4::boolean THEN NULL ELSE rate_window_seconds END,
		    last_successful_run_started_at = CASE WHEN $4::boolean THEN NULL ELSE last_successful_run_started_at END,
		    last_error = CASE WHEN $4::boolean THEN NULL ELSE last_error END,
		    dead = dead AND NOT $4::boolean,
		    next_run_at = CASE WHEN $4::boolean THEN now() ELSE next_run_at END
		WHERE subscription_id = $1
	)SQL",
			std::move( bindings ) )
		.result();

	if ( query_changed )
	{
		DBBindings cleared;
		cleared.bind( id );
		co_await transaction.query( "DELETE FROM subscription_values WHERE subscription_id = $1", std::move( cleared ) )
			.result();
	}

	co_await transaction.commit();
	co_return SubscriptionChange::applied;
}

runtime::Task< DownloadRemoval > deleteSubscription(
	DBContext& db,
	const SubscriptionID id,
	std::vector< SubscriptionID > running )
{
	auto transaction { co_await db.transaction() };

	DBBindings bindings;
	bindings.bind( id );
	const auto rows {
		co_await transaction
			.query( "SELECT session_id FROM subscriptions WHERE subscription_id = $1 FOR UPDATE", bindings )
			.rows< std::optional< DownloadSessionID > >()
	};
	if ( rows.empty() ) co_return DownloadRemoval::missing;

	if ( std::ranges::contains( running, id ) ) co_return DownloadRemoval::busy;

	const auto [ session ] { rows.row( 0 ) };
	std::vector< DownloadSessionID > sessions;
	if ( session ) sessions.push_back( *session );
	if ( !co_await lockRemovableDownloadSessions( transaction, sessions ) ) co_return DownloadRemoval::busy;

	co_await transaction.query( "DELETE FROM subscriptions WHERE subscription_id = $1", std::move( bindings ) )
		.result();
	co_await deleteDownloadSessions( transaction, std::move( sessions ) );
	co_await transaction.commit();
	co_return DownloadRemoval::removed;
}

} // namespace idhan::db
