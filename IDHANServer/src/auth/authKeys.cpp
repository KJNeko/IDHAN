#include "authKeys.hpp"

#include <chrono>

#include "db/LookupCaches.hpp"
#include "idhan/db/DBContext.hpp"

namespace idhan::auth
{

runtime::Task< bool > keyExists( const SHA256& key_hash, db::DBContext& db )
{
	using Clock = std::chrono::steady_clock;
	auto& cache { db::cache::authKeys() };

	// The stored key itself is a bearer credential. Keep only a digest in the cache.
	const auto digest { SHA256::hash( key_hash.data() ) };
	if ( cache.lookupIf( digest, []( const auto expiry ) { return Clock::now() < expiry; } ) ) co_return true;

	// Bound the revocation delay even for slow queries and continuously used keys.
	const auto expires_at { Clock::now() + std::chrono::seconds { 5 } };
	const auto& raw { key_hash.data() };
	db::DBBindings bindings {};
	bindings.bind( std::vector< std::byte > { raw.begin(), raw.end() } );

	const auto rows{
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    1
					FROM auth_keys
					WHERE key_hash = $1
					LIMIT 1
				)SQL",
					 std::move( bindings ) )
				 .rows< std::int32_t >()
	};

	if ( rows.empty() ) co_return false;

	if ( Clock::now() < expires_at ) cache.insert( digest, expires_at );
	co_return true;
}

runtime::Task< std::size_t > keyCount( db::DBContext& db )
{
	const auto rows{
		co_await db
				 .query(
					 //language=postgresql
					 R"SQL(
					SELECT
					    count(*)
					FROM auth_keys
				)SQL" )
				 .rows< std::int64_t >()
	};

	if ( rows.empty() ) co_return 0;

	co_return static_cast< std::size_t >( std::get< 0 >( rows.row( 0 ) ) );
}

} // namespace idhan::auth
