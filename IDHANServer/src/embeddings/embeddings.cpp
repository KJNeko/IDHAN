#include "embeddings.hpp"

#include <folly/coro/Collect.h>

#include <filesystem>
#include <format>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "idhan/SHA256.hpp"
#include "filesystem/clusters/clusterIdentity.hpp"
#include "idhan/db/DBContext.hpp"
#include "jobs/JobContext.hpp"
#include "logging/log.hpp"
#include "modules/CallInput.hpp"
#include "modules/ModuleLoader.hpp"
#include "modules/RemoteModule.hpp"
#include "queryVector.hpp"

namespace idhan::embeddings
{

std::mutex g_running_mutex {};
std::unordered_set< std::int32_t > g_running {};

struct RunningGuard
{
	std::int32_t m_model_id;

	RunningGuard( const std::int32_t model_id ) : m_model_id( model_id ) {}

	RunningGuard( const RunningGuard& ) = delete;
	RunningGuard& operator=( const RunningGuard& ) = delete;
	RunningGuard( RunningGuard&& ) = delete;
	RunningGuard& operator=( RunningGuard&& ) = delete;

	~RunningGuard()
	{
		const std::lock_guard< std::mutex > lock { g_running_mutex };
		g_running.erase( m_model_id );
	}
};

constexpr std::size_t SWEEP_PAGE { 512 };

constexpr std::size_t INSERT_CHUNK { 128 };

constexpr std::size_t IN_FLIGHT { 32 };

struct Candidate
{
	RecordID m_record_id { 0 };
	MimeID m_mime_id { 0 };
};

static runtime::Task< std::optional< modules::CallInput > > openRecordInput(
	const RecordID record_id,
	db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( record_id );
	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    records.sha256,
					    file_info.cluster_id,
					    COALESCE(file_info.extension, mime.best_extension, '')
					FROM records
					    JOIN file_info USING (record_id)
					    LEFT JOIN mime ON mime.mime_id = file_info.mime_id
					WHERE records.record_id = $1
					    AND file_info.cluster_id IS NOT NULL
				)SQL",
				std::move( bindings ) )
			.rows< std::span< const std::byte >, ClusterID, std::string >()
	};

	if ( rows.empty() ) co_return std::nullopt;

	const auto& [ sha256_bytes, cluster_id, extension ] { rows.row( 0 ) };
	auto cluster { co_await filesystem::openCluster( db, cluster_id ) };
	if ( !cluster )
	{
		log::warn( "Embedding: cluster verification failed for record {}: {}", record_id, cluster.error() );
		co_return std::nullopt;
	}

	const SHA256 sha256 { SHA256::fromBuffer( sha256_bytes ) };
	const auto hex { sha256.hex() };
	const auto file_name { extension.empty() ? hex : std::format( "{}.{}", hex, extension ) };
	const auto record_path { cluster->root() / std::format( "f{}", hex.substr( 0, 2 ) ) / file_name };

	auto input_e { modules::CallInput::forPath( record_path ) };
	if ( !input_e )
	{
		log::warn( "Embedding: could not open record {} for reading: {}", record_id, input_e.error() );
		co_return std::nullopt;
	}

	co_return std::move( *input_e );
}

runtime::Task< std::optional< std::pair< RecordID, std::string > > > embedOne(
	std::shared_ptr< modules::RemoteModule > module,
	RecordID record_id,
	MimeID mime_id,
	db::DBContext& db )
{
	auto input { co_await openRecordInput( record_id, db ) };

	if ( !input )
	{
		log::warn( "Embedding: could not open record {} for reading", record_id );
		co_return std::nullopt;
	}

	modules::RemoteCallData call {
		.input = std::make_shared< const modules::CallInput >( std::move( *input ) ), .mime_id = mime_id, .extra = {}
	};

	const auto result { co_await module->embed( std::move( call ) ) };

	if ( !result )
	{
		log::warn( "Embedding: record {} failed: {}", record_id, result.error() );
		co_return std::nullopt;
	}

	co_return std::pair { record_id, toHalfvecLiteral( result->m_vector ) };
}

runtime::Task< std::optional< EmbeddingModelInfo > > findEmbeddingModel(
	const std::string_view model_name,
	db::DBContext& db )
{
	db::DBBindings bindings {};
	bindings.bind( std::string { model_name } );

	const auto rows {
		co_await db
			.query(
				//language=postgresql
				R"SQL(
					SELECT
					    model_id,
					    model_dimensions
					FROM embedding_models
					WHERE model_name = $1
				)SQL",
				std::move( bindings ) )
			.rows< std::int32_t, std::int32_t >()
	};

	if ( rows.empty() ) co_return std::nullopt;

	const auto [ id, dimensions ] { rows.row( 0 ) };
	co_return EmbeddingModelInfo { .id = id, .dimensions = dimensions };
}

runtime::Task< void > registerEmbeddingModels( db::DBContext& db )
{
	const auto models { modules::ModuleLoader::instance().embeddingModels() };

	if ( models.empty() )
	{
		log::info( "No embedding models are available" );
		co_return;
	}

	for ( const auto& [ model_name, dimensions ] : models )
	{
		try
		{
			db::DBBindings bindings {};
			bindings.bind( model_name );
			bindings.bind( static_cast< std::int32_t >( dimensions ) );

			const auto rows {
				co_await db
					.query(
						//language=postgresql
						R"SQL(
							WITH existing AS (
							    SELECT model_id, model_dimensions FROM embedding_models WHERE model_name = $1
							), saved AS (
							    INSERT INTO embedding_models (model_name, model_dimensions)
							    SELECT $1, $2 WHERE NOT EXISTS (SELECT 1 FROM existing)
							    ON CONFLICT (model_name) DO UPDATE SET model_id = embedding_models.model_id
							    RETURNING model_id, model_dimensions
							)
							SELECT model_id, model_dimensions FROM existing
							UNION ALL
							SELECT model_id, model_dimensions FROM saved
						)SQL",
						std::move( bindings ) )
					.rows< std::int32_t, std::int32_t >()
			};

			const auto [ model_id, stored ] { rows.row( 0 ) };

			if ( stored != static_cast< std::int32_t >( dimensions ) )
			{
				log::error(
					"Embedding model '{}' is registered with {} dimensions but the loaded module produces {}. "
					"Refusing to use it. Re-export the model at {} dimensions, or register it under a new name.",
					model_name,
					stored,
					dimensions,
					stored );

				continue;
			}

			log::info( "Embedding model '{}' ({} dims) is ready as model_id {}", model_name, dimensions, model_id );
		}
		catch ( const std::exception& e )
		{
			log::error( "Failed to register embedding model '{}': {}", model_name, e.what() );
		}
	}
}

bool tryBeginBackfill( const std::int32_t model_id )
{
	const std::lock_guard< std::mutex > lock { g_running_mutex };
	return g_running.insert( model_id ).second;
}

void endBackfill( const std::int32_t model_id )
{
	const std::lock_guard< std::mutex > lock { g_running_mutex };
	g_running.erase( model_id );
}

JobTask backfillJob( const std::int32_t model_id, std::string model_name, db::DBContext& db )
{
	const RunningGuard guard { model_id };

	const auto module { modules::ModuleLoader::instance().getEmbedderFor( model_name ) };

	if ( module == nullptr )
	{
		Json::Value failure {};
		failure[ "error" ] = std::format( "no module provides model '{}'", model_name );
		co_await setJobResponse( failure );
		co_return;
	}

	const auto table { std::format( "embeddings_{}", model_id ) };

	std::size_t embedded { 0 };
	std::size_t failed { 0 };
	std::size_t skipped { 0 };
	RecordID cursor { 0 };

	const auto sweep { std::format(
		//language=postgresql
		R"SQL(
			SELECT
			    fi.record_id as record_id,
			    fi.mime_id as mime_id
			FROM file_info fi
			    JOIN mime m USING (mime_id)
			WHERE fi.cluster_id IS NOT NULL
			    AND m.name LIKE 'image/%'
			    AND fi.record_id > $1
			    AND NOT EXISTS (
			        SELECT
			            1
			        FROM {} e
			        WHERE e.record_id = fi.record_id
			    )
			ORDER BY
			    fi.record_id
			LIMIT {}
		)SQL",
		table,
		SWEEP_PAGE ) };

	const auto insert { std::format(
		//language=postgresql
		R"SQL(
			INSERT INTO {} (record_id, embedding)
			SELECT record_id, embedding
			FROM UNNEST($1::integer[], $2::text[]::halfvec[]) AS input (record_id, embedding)
			ON CONFLICT (record_id) DO UPDATE
			    SET embedding = EXCLUDED.embedding
		)SQL",
		table ) };

	const auto executor { getJobRuntime().executor() };

	std::vector< RecordID > record_ids {};
	std::vector< std::string > vectors {};

	while ( true )
	{
		db::DBBindings sweep_bindings {};
		sweep_bindings.bind( cursor );
		const auto page { co_await folly::coro::co_withExecutor(
			executor, db.query( sweep, std::move( sweep_bindings ) ).rows< RecordID, MimeID >() ) };
		if ( page.empty() ) break;

		std::vector< Candidate > candidates {};
		candidates.reserve( page.size() );

		for ( const auto& [ record_id, mime_id ] : page )
		{
			cursor = std::max( cursor, record_id );

			if ( modules::ModuleLoader::instance().getThumbnailerFor( mime_id ).empty() )
			{
				++skipped;
				continue;
			}

			candidates.emplace_back( Candidate { .m_record_id = record_id, .m_mime_id = mime_id } );
		}

		for ( std::size_t start = 0; start < candidates.size(); start += IN_FLIGHT )
		{
			const auto stop { std::min( start + IN_FLIGHT, candidates.size() ) };

			std::vector< runtime::Task< std::optional< std::pair< RecordID, std::string > > > > tasks {};
			tasks.reserve( stop - start );

			for ( std::size_t index = start; index < stop; ++index )
				tasks.emplace_back(
					embedOne( module, candidates[ index ].m_record_id, candidates[ index ].m_mime_id, db ) );

			auto results {
				co_await folly::coro::co_withExecutor( executor, folly::coro::collectAllRange( std::move( tasks ) ) )
			};

			for ( auto& result : results )
			{
				if ( !result )
				{
					++failed;
					continue;
				}

				record_ids.emplace_back( result->first );
				vectors.emplace_back( std::move( result->second ) );
			}

			if ( record_ids.size() >= INSERT_CHUNK )
			{
				const auto written { record_ids.size() };
				db::DBBindings insert_bindings {};
				insert_bindings.bind( record_ids );
				insert_bindings.bind( vectors );
				co_await folly::coro::co_withExecutor(
					executor, db.query( insert, std::move( insert_bindings ) ).result() );
				embedded += written;
				record_ids.clear();
				vectors.clear();

				Json::Value progress {};
				progress[ "model_name" ] = model_name;
				progress[ "embedded" ] = static_cast< Json::UInt64 >( embedded );
				progress[ "failed" ] = static_cast< Json::UInt64 >( failed );
				progress[ "skipped" ] = static_cast< Json::UInt64 >( skipped );
				co_await setJobResponse( progress );
			}
		}
	}

	if ( !record_ids.empty() )
	{
		const auto written { record_ids.size() };
		db::DBBindings insert_bindings {};
		insert_bindings.bind( record_ids );
		insert_bindings.bind( vectors );
		co_await folly::coro::co_withExecutor( executor, db.query( insert, std::move( insert_bindings ) ).result() );
		embedded += written;
		record_ids.clear();
		vectors.clear();
	}

	Json::Value result {};
	result[ "model_name" ] = model_name;
	result[ "embedded" ] = static_cast< Json::UInt64 >( embedded );
	result[ "failed" ] = static_cast< Json::UInt64 >( failed );
	result[ "skipped" ] = static_cast< Json::UInt64 >( skipped );
	co_await setJobResponse( result );

	log::info(
		"Embedding backfill for '{}' finished: {} embedded, {} failed, {} skipped",
		model_name,
		embedded,
		failed,
		skipped );
}

} // namespace idhan::embeddings
