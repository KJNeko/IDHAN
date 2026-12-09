#include "subscriptionRecommendations.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task<> addSubscriptionRecommendations(
	DBContext& db,
	const RecordID record,
	const Json::Value& recommendations )
{
	if ( !recommendations.isArray() || recommendations.empty() ) co_return;

	DBBindings bindings;
	bindings.bind( record );
	bindings.bind( Json::writeString( Json::StreamWriterBuilder {}, recommendations ) );
	co_await db
		.query(
			//language=postgresql
			R"SQL(
				WITH given AS (
				    SELECT DISTINCT ON (entry ->> 'generator', entry ->> 'origin', entry -> 'params')
				           entry ->> 'generator' AS generator,
				           entry ->> 'origin' AS origin,
				           entry -> 'params' AS parameters,
				           entry ->> 'label' AS label
				    FROM jsonb_array_elements($2::jsonb) AS entry
				),
				saved AS (
				    INSERT INTO recommended_subscriptions (generator, origin, parameters, label)
				    SELECT generator, origin, parameters, label FROM given
				    ON CONFLICT (generator, origin, parameters)
				        DO UPDATE SET label = COALESCE(EXCLUDED.label, recommended_subscriptions.label)
				    RETURNING recommendation_id
				)
				INSERT INTO recommended_subscription_records (recommendation_id, record_id)
				SELECT recommendation_id, $1 FROM saved
				ON CONFLICT DO NOTHING
			)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< std::vector< SubscriptionRecommendation > > subscriptionRecommendations(
	DBContext& db,
	const bool include_disabled,
	const std::int32_t limit )
{
	DBBindings bindings;
	bindings.bind( include_disabled );
	bindings.bind( limit );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT r.recommendation_id, r.generator, r.origin, r.parameters::text, r.label, r.disabled,
					       array_agg(linked.record_id ORDER BY linked.record_id DESC)
					FROM recommended_subscriptions AS r
					JOIN recommended_subscription_records AS linked USING (recommendation_id)
					WHERE ($1::boolean OR NOT r.disabled)
					  AND NOT EXISTS (
					      SELECT 1
					      FROM subscriptions AS s
					      JOIN subscription_groups AS g USING (subscription_group_id)
					      WHERE g.generator = r.generator
					        AND (g.origin = '' OR g.origin = r.origin)
					        AND s.values::jsonb @> r.parameters
					  )
					GROUP BY r.recommendation_id
					ORDER BY count(*) DESC, r.recommendation_id
					LIMIT $2
				)SQL",
				std::move( bindings ) )
			.rows<
				SubscriptionRecommendationID,
				std::string,
				std::string,
				std::string,
				std::optional< std::string >,
				bool,
				std::vector< RecordID > >()
	};

	std::vector< SubscriptionRecommendation > recommendations;
	for ( auto [ id, generator, origin, parameters, label, disabled, record_ids ] : rows )
	{
		recommendations.push_back(
			{ .id = id,
			  .generator = std::move( generator ),
			  .origin = std::move( origin ),
			  .parameters = std::move( parameters ),
			  .label = std::move( label ),
			  .disabled = disabled,
			  .record_ids = std::move( record_ids ) } );
	}

	co_return recommendations;
}

runtime::Task< bool > setSubscriptionRecommendationDisabled(
	DBContext& db,
	const SubscriptionRecommendationID id,
	const bool disabled )
{
	DBBindings bindings;
	bindings.bind( id );
	bindings.bind( disabled );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					UPDATE recommended_subscriptions SET disabled = $2
					WHERE recommendation_id = $1
					RETURNING recommendation_id
				)SQL",
				std::move( bindings ) )
			.rows< SubscriptionRecommendationID >()
	};

	co_return !rows.empty();
}

} // namespace idhan::db
