#include "bandwidth.hpp"

#include <utility>

#include "idhan/db/DBContext.hpp"

namespace idhan::db
{

runtime::Task<> storeBandwidth( DBContext& db, const BandwidthLogs& logs )
{
	std::vector< std::string > hosts;
	std::vector< std::int64_t > timestamps;
	std::vector< std::int64_t > bytes_received;
	std::vector< std::int64_t > requests;
	std::vector< std::int64_t > redirects;
	std::vector< std::int64_t > client_errors;
	std::vector< std::int64_t > server_errors;
	std::vector< std::int64_t > rate_limited;
	std::vector< std::int64_t > transport_errors;
	std::vector< std::int64_t > canceled;
	std::vector< std::int64_t > duration_ms;

	for ( const auto& [ timestamp, totals ] : logs )
	{
		for ( const auto& [ host, counts ] : totals )
		{
			hosts.push_back( host );
			timestamps.push_back( timestamp );
			bytes_received.push_back( counts.bytes_received );
			requests.push_back( counts.requests );
			redirects.push_back( counts.redirects );
			client_errors.push_back( counts.client_errors );
			server_errors.push_back( counts.server_errors );
			rate_limited.push_back( counts.rate_limited );
			transport_errors.push_back( counts.transport_errors );
			canceled.push_back( counts.canceled );
			duration_ms.push_back( counts.duration_ms );
		}
	}

	auto transaction { co_await db.transaction() };
	DBBindings host_bindings;
	host_bindings.bind( hosts );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				INSERT INTO bandwidth_hosts (host)
				SELECT DISTINCT input.host
				FROM unnest($1::text[]) AS input (host)
				WHERE NOT EXISTS (SELECT 1
				                  FROM bandwidth_hosts AS hosts
				                  WHERE hosts.host = input.host)
				ORDER BY input.host
				ON CONFLICT (host)
					DO NOTHING
			)SQL",
			std::move( host_bindings ) )
		.result();

	DBBindings bindings;
	bindings.bind( hosts );
	bindings.bind( timestamps );
	bindings.bind( bytes_received );
	bindings.bind( requests );
	bindings.bind( redirects );
	bindings.bind( client_errors );
	bindings.bind( server_errors );
	bindings.bind( rate_limited );
	bindings.bind( transport_errors );
	bindings.bind( canceled );
	bindings.bind( duration_ms );
	co_await transaction
		.query(
			//language=postgresql
			R"SQL(
				INSERT INTO bandwidth_logs (host_id, timestamp, bytes_received, requests, redirects,
				                            client_errors, server_errors, rate_limited, transport_errors, canceled, duration_ms)
				SELECT hosts.host_id, input.timestamp, input.bytes_received, input.requests, input.redirects,
				       input.client_errors, input.server_errors, input.rate_limited, input.transport_errors,
				       input.canceled, input.duration_ms
				FROM unnest($1::text[], $2::bigint[], $3::bigint[], $4::bigint[], $5::bigint[], $6::bigint[],
				            $7::bigint[], $8::bigint[], $9::bigint[], $10::bigint[], $11::bigint[])
				     AS input (host, timestamp, bytes_received, requests, redirects, client_errors, server_errors,
				               rate_limited, transport_errors, canceled, duration_ms)
				JOIN bandwidth_hosts AS hosts ON hosts.host = input.host
				ORDER BY hosts.host_id, input.timestamp
				ON CONFLICT (host_id, timestamp) DO UPDATE SET
					bytes_received = bandwidth_logs.bytes_received + EXCLUDED.bytes_received,
					requests = bandwidth_logs.requests + EXCLUDED.requests,
					redirects = bandwidth_logs.redirects + EXCLUDED.redirects,
					client_errors = bandwidth_logs.client_errors + EXCLUDED.client_errors,
					server_errors = bandwidth_logs.server_errors + EXCLUDED.server_errors,
					rate_limited = bandwidth_logs.rate_limited + EXCLUDED.rate_limited,
					transport_errors = bandwidth_logs.transport_errors + EXCLUDED.transport_errors,
					canceled = bandwidth_logs.canceled + EXCLUDED.canceled,
					duration_ms = bandwidth_logs.duration_ms + EXCLUDED.duration_ms
			)SQL",
			std::move( bindings ) )
		.result();
	co_await transaction.commit();
}

runtime::Task< std::vector< HostBandwidth > > bandwidthTotals(
	DBContext& db,
	const std::int64_t start,
	const std::int64_t end )
{
	DBBindings bindings;
	bindings.bind( start );
	bindings.bind( end );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT hosts.host,
					       sum(logs.bytes_received)::bigint,
					       sum(logs.requests)::bigint,
					       sum(logs.redirects)::bigint,
					       sum(logs.client_errors)::bigint,
					       sum(logs.server_errors)::bigint,
					       sum(logs.rate_limited)::bigint,
					       sum(logs.transport_errors)::bigint,
					       sum(logs.canceled)::bigint,
					       sum(logs.duration_ms)::bigint
					FROM bandwidth_logs AS logs
						     JOIN bandwidth_hosts AS hosts USING (host_id)
					WHERE logs.timestamp >= $1
					  AND logs.timestamp < $2
					GROUP BY hosts.host
					ORDER BY hosts.host
				)SQL",
				std::move( bindings ) )
			.rows<
				std::string,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t,
				std::int64_t >()
	};
	std::vector< HostBandwidth > totals;
	totals.reserve( rows.size() );
	for (
		const auto& [ host, bytes, requests, redirects, client_errors, server_errors, rate_limited, transport_errors, canceled, duration ] :
		rows )
		totals.push_back(
			{ host,
			  { bytes,
			    requests,
			    redirects,
			    client_errors,
			    server_errors,
			    rate_limited,
			    transport_errors,
			    canceled,
			    duration } } );

	co_return totals;
}
} // namespace idhan::db
