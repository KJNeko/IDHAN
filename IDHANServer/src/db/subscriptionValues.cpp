#include "subscriptionValues.hpp"

#include <cstdint>
#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task< std::optional< std::string > > subscriptionValue(
	DBContext& db,
	const SubscriptionID subscription,
	std::string key )
{
	DBBindings bindings;
	bindings.bind( subscription );
	bindings.bind( std::move( key ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		WITH expired AS (
		    DELETE FROM subscription_values
		    WHERE subscription_id = $1 AND key = $2 AND expires_at <= now() AT TIME ZONE 'UTC'
		), renewed AS (
		    UPDATE subscription_values
		    SET expires_at = now() AT TIME ZONE 'UTC' + lifetime_seconds * interval '1 second'
		    WHERE subscription_id = $1 AND key = $2 AND expires_at > now() AT TIME ZONE 'UTC'
		)
		SELECT value::text
		FROM subscription_values
		WHERE subscription_id = $1 AND key = $2
		  AND (expires_at IS NULL OR expires_at > now() AT TIME ZONE 'UTC')
	)SQL",
				std::move( bindings ) )
			.rows< std::string >()
	};
	if ( rows.empty() ) co_return std::nullopt;

	auto [ value ] { rows.row( 0 ) };
	co_return std::move( value );
}

runtime::Task<> storeSubscriptionValue(
	DBContext& db,
	const SubscriptionID subscription,
	std::string key,
	std::string json,
	const std::optional< std::chrono::seconds > lifetime )
{
	const auto lifetime_seconds {
		lifetime.transform( []( const auto seconds ) { return static_cast< std::int64_t >( seconds.count() ); } )
	};

	DBBindings bindings;
	bindings.bind( subscription );
	bindings.bind( std::move( key ) );
	bindings.bind( std::move( json ) );
	bindings.bind( lifetime_seconds );
	co_await db
		.query(
			R"SQL(
		INSERT INTO subscription_values (subscription_id, key, value, lifetime_seconds, expires_at)
		VALUES ($1, $2, $3::jsonb, $4::bigint, now() AT TIME ZONE 'UTC' + $4::bigint * interval '1 second')
		ON CONFLICT (subscription_id, key) DO UPDATE
		SET value = EXCLUDED.value, lifetime_seconds = EXCLUDED.lifetime_seconds, expires_at = EXCLUDED.expires_at
	)SQL",
			std::move( bindings ) )
		.result();
}

runtime::Task< bool > eraseSubscriptionValue( DBContext& db, const SubscriptionID subscription, std::string key )
{
	DBBindings bindings;
	bindings.bind( subscription );
	bindings.bind( std::move( key ) );
	const auto rows {
		co_await db
			.query(
				R"SQL(
		DELETE FROM subscription_values
		WHERE subscription_id = $1 AND key = $2
		RETURNING expires_at IS NULL OR expires_at > now() AT TIME ZONE 'UTC'
	)SQL",
				std::move( bindings ) )
			.rows< bool >()
	};
	co_return !rows.empty() && std::get< 0 >( rows.row( 0 ) );
}

} // namespace idhan::db
