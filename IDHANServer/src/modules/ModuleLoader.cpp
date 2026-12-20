#include "ModuleLoader.hpp"

#include <folly/executors/GlobalExecutor.h>
#include <sys/prctl.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <paths.hpp>
#include <string>
#include <thread>

#include "Config.hpp"
#include "MimeIDs.hpp"
#include "fgl/defines.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/runtime/Task.hpp"
#include "logging/log.hpp"
#include "mime/prescan.hpp"

namespace idhan::modules
{

//! Size the host asks for when a module re-dispatches a thumbnail through the callbacks and does not
//! ask for a specific one.
constexpr std::size_t CALLBACK_THUMBNAIL_SIZE { 128 };

constexpr std::size_t MAX_CALLBACK_THUMBNAIL_SIZE { 8192 };

//! Reads a caller-requested thumbnail edge out of a callback's `extra`, clamped and defaulted.
[[nodiscard]] std::size_t requestedThumbnailEdge( const Json::Value& extra, const char* const key )
{
	if ( !extra.isObject() || !extra[ key ].isIntegral() ) return CALLBACK_THUMBNAIL_SIZE;

	const auto requested { extra[ key ].asInt64() };
	if ( requested < 1 ) return CALLBACK_THUMBNAIL_SIZE;

	return std::min( static_cast< std::size_t >( requested ), MAX_CALLBACK_THUMBNAIL_SIZE );
}

constexpr std::size_t DEFAULT_POOL_THREADS { 4 };

//! Share of the machine's threads the module workers may use. The server itself is unrestricted;
//! libvips and the codec pools would otherwise spin up one pool per core per call.
constexpr std::size_t MODULE_THREAD_PERCENT { 25 };

//! Never zero, so it is safe to divide by.
[[nodiscard]] std::size_t hardwareThreads()
{
	return std::max( std::size_t { 1 }, static_cast< std::size_t >( std::thread::hardware_concurrency() ) );
}

//! Reads a worker setting, letting `[modules.<library>]` override the `[modules]` default.
//! \p library is the library's file stem, e.g. IDHANVips.
template < typename T >
[[nodiscard]] std::optional< T > moduleSetting( const std::string& library, const std::string_view name )
{
	if ( auto specific { config::get< T >( std::format( "modules.{}", library ), name ) } ) return specific;

	return config::get< T >( "modules", name );
}

template < typename T >
[[nodiscard]] T moduleSetting( const std::string& library, const std::string_view name, const T fallback )
{
	return moduleSetting< T >( library, name ).value_or( fallback );
}

//! A configured thread count, in which zero asks for every thread the machine has.
//! \return nullopt when the operator did not set it, leaving the caller to derive a default.
[[nodiscard]] std::optional< std::size_t > threadSetting( const std::string& library, const std::string_view name )
{
	const auto configured { moduleSetting< std::size_t >( library, name ) };
	if ( !configured ) return std::nullopt;

	return *configured == 0 ? hardwareThreads() : *configured;
}

[[nodiscard]] WorkerSettings settingsFor( const std::filesystem::path& library )
{
	WorkerSettings settings {};

	const auto name { library.stem().string() };

	settings.library = library;
	settings.runner = getModuleRunnerPath();
	settings.generation_directory = moduleSetting< std::string >( name, "generation_directory", "/var/tmp" );
	constexpr std::int64_t mib { 1024 * 1024 };
	const auto limit { moduleSetting< std::int64_t >( name, "generation_limit_mb", 8192 ) };
	if ( limit > 0 && limit <= std::numeric_limits< std::int64_t >::max() / mib )
		settings.generation_limit = static_cast< std::size_t >( limit ) * mib;
	settings.pool_threads = threadSetting( name, "pool_threads" ).value_or( DEFAULT_POOL_THREADS );

	// Unset, the render budget is whatever is left of the library's share once the pool has been
	// divided out, so pool_threads * render_threads lands on that share rather than on the machine.
	const auto budget { std::max( std::size_t { 1 }, ( hardwareThreads() * MODULE_THREAD_PERCENT ) / 100 ) };

	settings.render_threads = threadSetting( name, "render_threads" )
	                              .value_or( std::max( std::size_t { 1 }, budget / settings.pool_threads ) );

	settings.heartbeat_interval = std::chrono::milliseconds {
		moduleSetting< std::size_t >( name, "heartbeat_interval_ms", 1000 )
	};
	settings.liveness_grace = std::chrono::milliseconds {
		moduleSetting< std::size_t >( name, "liveness_grace_ms", 5000 )
	};

	settings.startup_timeout = std::chrono::seconds {
		moduleSetting< std::size_t >( name, "startup_timeout_sec", 120 )
	};
	settings.call_timeout = std::chrono::seconds { moduleSetting< std::size_t >( name, "call_timeout_sec", 300 ) };

	// The server logger accepts trace for its file sinks; workers write directly to the console.
	settings.log_level = config::getSilentDefault< std::string >( "logging", "level", "info" );

	return settings;
}

//! Cached: a callback resolves this, and config::get parses the config file on every read.
[[nodiscard]] std::uint32_t maxCallDepth()
{
	static std::uint32_t depth { 0 };
	static std::once_flag depth_once {};

	std::call_once(
		depth_once,
		[]()
		{ depth = static_cast< std::uint32_t >( config::get< std::size_t >( "modules", "max_call_depth", 4 ) ); } );

	return depth;
}

void publishEmbeddingModelPath()
{
	const auto path { config::get< std::string >( "embeddings", "model_path", std::string {} ) };

	if ( path.empty() ) return;

	if ( ::setenv( "IDHAN_EMBEDDING_MODELS", path.c_str(), 1 ) != 0 )
	{
		log::error( "Could not set IDHAN_EMBEDDING_MODELS to {}: {}", path, std::strerror( errno ) );
		return;
	}

	log::info( "Embedding models will be searched for in {}", path );
}

ModuleLoader::ModuleLoader()
{
	FGL_ASSERT( m_instance == nullptr, "ModuleLoader is a singleton" );
	m_instance = this;

	applyHardening();
	publishEmbeddingModelPath();
	loadModules();
}

void ModuleLoader::applyHardening()
{
#ifdef IDHAN_HARDEN
	if ( ::prctl( PR_SET_DUMPABLE, 0, 0, 0, 0 ) < 0 )
	{
		log::warn(
			"Could not disable ptrace of the server: {}. Module workers can attach to it.", std::strerror( errno ) );
		return;
	}

	log::info( "Hardening active (IDHAN_HARDEN): server is not ptrace-able, worker core dumps disabled" );
#endif
}

ModuleLoader::~ModuleLoader()
{
	unloadModules();
	m_instance = nullptr;
}

bool ModuleLoader::registerLibrary( const std::filesystem::path& path )
{
	std::vector< ipc::ManifestEntry > entries {};

	{
		auto settings { settingsFor( path ) };
		settings.describe_only = true;

		const auto interrogator { std::make_shared< WorkerProcess >( settings, nullptr ) };

		if ( const auto started { interrogator->start() }; !started )
		{
			log::warn( "Skipping module library {}: {}", path.string(), started.error() );
			return false;
		}

		auto manifest { interrogator->awaitManifestSync(
			std::chrono::seconds { config::get< std::size_t >( "modules", "describe_timeout_sec", 10 ) } ) };

		if ( !manifest )
		{
			log::warn( "Skipping module library {}: {}", path.string(), manifest.error() );
			interrogator->terminate( "interrogation failed" );
			return false;
		}

		entries = std::move( *manifest );
		interrogator->terminate( "interrogation finished", Termination::EXPECTED );
	}

	if ( entries.empty() )
	{
		log::warn( "Skipping module library {}: it exports no modules", path.string() );
		return false;
	}

	const bool persistent { std::ranges::any_of(
		entries, []( const auto& entry ) { return entry.residency == ModuleResidency::PERSISTENT; } ) };

	std::size_t declared_ceiling_mb { 0 };
	for ( const auto& entry : entries ) declared_ceiling_mb = std::max( declared_ceiling_mb, entry.rss_ceiling_mb );

	const auto library_name { path.stem().string() };

	const auto configured_ceiling_mb { moduleSetting< std::size_t >( library_name, "rss_limit_mb", 2048 ) };
	const auto ceiling_mb { std::max( configured_ceiling_mb, declared_ceiling_mb ) };

	if ( declared_ceiling_mb > configured_ceiling_mb )
		log::info(
			"Module library {} declares a resident set of {} MiB, above the configured {} MiB ceiling; its worker "
			"is bounded at {} MiB",
			path.string(),
			declared_ceiling_mb,
			configured_ceiling_mb,
			ceiling_mb );

	auto settings { settingsFor( path ) };
	settings.expected_signature = ipc::manifestSignature( entries );

	// When no module can use render threads inside a call, spend that budget on concurrency instead.
	// all_of, not any_of: the modules share one process.
	const bool folds_render_threads {
		std::ranges::all_of( entries, []( const auto& entry ) { return entry.single_threaded; } )
	};

	if ( folds_render_threads && settings.render_threads > 1 )
	{
		settings.pool_threads *= settings.render_threads;
		settings.render_threads = 1;
	}

	log::info(
		"Module library {}: {} concurrent call(s), {} thread(s) per call",
		path.filename().string(),
		settings.pool_threads,
		settings.render_threads );

	const auto library_index { m_pools.size() };

	auto pool { std::make_shared< WorkerPool >(
		settings,
		persistent ? ModuleResidency::PERSISTENT : ModuleResidency::SINGLE_RUN,
		ceiling_mb * 1024,
		std::chrono::seconds { moduleSetting< std::size_t >( library_name, "idle_timeout_sec", 300 ) },
		[ this ]( std::shared_ptr< WorkerProcess > worker, ipc::Frame frame )
		{ serviceCallback( std::move( worker ), std::move( frame ) ); } ) };

	m_pools.emplace_back( pool );

	for ( const auto& entry : entries )
	{
		m_descriptors.emplace_back(
			ModuleDescriptor {
				.library_index = library_index,
				.module_index = entry.index,
				.name = entry.name,
				.type = entry.type,
				.version = entry.version,
				.thread_safe = entry.thread_safe,
				.single_threaded = entry.single_threaded,
				.residency = entry.residency,
				.mimes = entry.mimes,
				.model_name = entry.model_name,
				.dimensions = entry.dimensions } );

		const auto slot { m_modules.size() };

		m_modules.emplace_back(
			std::make_shared< RemoteModule >(
				pool,
				entry.index,
				entry.name,
				entry.type,
				entry.version,
				entry.mimes,
				entry.model_name,
				entry.dimensions,
				entry.supports_text ) );

		if ( ( entry.type & ModuleTypeFlags::EMBEDDING ) != 0 )
		{
			if ( const auto [ it, inserted ] { m_by_model_embedding.try_emplace( entry.model_name, slot ) }; !inserted )
			{
				log::warn(
					"Module '{}' from {} claims model '{}', which is already provided by module '{}'. Ignoring the "
					"duplicate.",
					entry.name,
					path.filename().string(),
					entry.model_name,
					m_descriptors[ it->second ].name );
			}
		}

		for ( const auto mime_id : entry.phash_mimes ) m_by_mime_phash[ mime_id ].emplace_back( slot );

		for ( const auto mime_id : entry.mimes )
		{
			if ( ( entry.type & ModuleTypeFlags::METADATA ) != 0 ) m_by_mime_metadata[ mime_id ].emplace_back( slot );
			if ( ( entry.type & ModuleTypeFlags::THUMBNAILER ) != 0 )
				m_by_mime_thumbnailer[ mime_id ].emplace_back( slot );
			if ( ( entry.type & ModuleTypeFlags::GENERATOR ) != 0 ) m_by_mime_generator[ mime_id ].emplace_back( slot );
			if ( ( entry.type & ModuleTypeFlags::MIME_PARSE ) != 0 ) m_by_mime_parser[ mime_id ].emplace_back( slot );
		}

		log::info(
			"Registered module '{}' from {} [index {}, {} mimes, {}]",
			entry.name,
			path.filename().string(),
			entry.index,
			entry.mimes.size(),
			ipc::toString( entry.residency ) );
	}

	pool->prewarm();

	return true;
}

void ModuleLoader::loadModules()
{
	for ( const auto& path : getModulePaths() )
	{
		if ( !std::filesystem::is_regular_file( path ) ) continue;
		[[maybe_unused]] const auto registered { registerLibrary( path ) };
	}

	log::info( "Module system ready: {} modules across {} libraries", m_modules.size(), m_pools.size() );
}

void ModuleLoader::unloadModules()
{
	for ( const auto& pool : m_pools ) pool->shutdown();

	m_by_mime_metadata.clear();
	m_by_mime_phash.clear();
	m_by_mime_thumbnailer.clear();
	m_by_mime_generator.clear();
	m_by_mime_parser.clear();
	m_modules.clear();
	m_descriptors.clear();
	m_pools.clear();
}

void ModuleLoader::maintainWorkers()
{
	for ( const auto& pool : m_pools ) pool->maintain();
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::lookup(
	const std::unordered_map< MimeID, std::vector< std::size_t > >& index,
	const MimeID mime_id ) const
{
	std::vector< std::shared_ptr< RemoteModule > > modules {};

	const auto found { index.find( mime_id ) };
	if ( found == index.end() ) return modules;

	modules.reserve( found->second.size() );
	for ( const auto slot : found->second ) modules.emplace_back( m_modules[ slot ] );

	return modules;
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::getThumbnailerFor( const MimeID mime_id ) const
{
	return lookup( m_by_mime_thumbnailer, mime_id );
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::getParserFor( const MimeID mime_id ) const
{
	return lookup( m_by_mime_metadata, mime_id );
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::getPhashParserFor( const MimeID mime_id ) const
{
	return lookup( m_by_mime_phash, mime_id );
}

std::vector< MimeID > ModuleLoader::phashMimes() const
{
	std::vector< MimeID > mimes;
	mimes.reserve( m_by_mime_phash.size() );
	for ( const auto& [ mime_id, slots ] : m_by_mime_phash ) mimes.push_back( mime_id );
	return mimes;
}

std::shared_ptr< RemoteModule > ModuleLoader::getEmbedderFor( const std::string_view model_name ) const
{
	const auto found { m_by_model_embedding.find( std::string { model_name } ) };
	if ( found == m_by_model_embedding.end() ) return nullptr;

	return m_modules[ found->second ];
}

std::vector< std::pair< std::string, std::uint32_t > > ModuleLoader::embeddingModels() const
{
	std::vector< std::pair< std::string, std::uint32_t > > models {};
	models.reserve( m_by_model_embedding.size() );

	for ( const auto& [ model_name, slot ] : m_by_model_embedding )
		models.emplace_back( model_name, m_descriptors[ slot ].dimensions );

	return models;
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::getGeneratorsFor( const MimeID mime_id ) const
{
	return lookup( m_by_mime_generator, mime_id );
}

std::vector< std::shared_ptr< RemoteModule > > ModuleLoader::getMimeParserFor( const MimeID mime_id ) const
{
	return lookup( m_by_mime_parser, mime_id );
}

using ExpectedInput = std::expected< std::shared_ptr< const CallInput >, std::string >;

[[nodiscard]] ExpectedInput makeCallbackInput( ipc::UniqueFd fd )
{
	auto blob { ipc::Blob::adoptSealed( std::move( fd ) ) };
	if ( !blob ) return std::unexpected( blob.error() );

	auto input { CallInput::forBlob( std::move( *blob ) ) };
	if ( !input ) return std::unexpected( input.error() );

	return std::make_shared< const CallInput >( std::move( *input ) );
}

runtime::Task< void > runCallback( std::shared_ptr< WorkerProcess > worker, ipc::Frame frame )
{
	const std::uint64_t callback_id { frame.body[ ipc::field::CALLBACK_ID ].asUInt64() };
	const auto call_id { frame.body[ ipc::field::CALL_ID ].asUInt64() };
	const auto kind { ipc::fromWire< ipc::CallbackKind >( frame.body[ ipc::field::KIND ] ) };
	const std::uint32_t depth { frame.body[ ipc::field::DEPTH ].asUInt() };

	Json::Value reply {};
	reply[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::CALLBACK_RESULT );
	reply[ ipc::field::CALLBACK_ID ] = Json::UInt64 { callback_id };
	reply[ ipc::field::OK ] = false;
	reply[ ipc::field::ERROR ] = "";

	std::vector< int > reply_fds {};
	//! Kept alive until the reply has been queued: FrameWriter dups the descriptor when it takes the
	//! frame, but not before.
	ipc::Blob produced {};
	std::shared_ptr< const CallInput > generated_reply {};

	const InFlightInput referenced {
		frame.body[ ipc::field::INPUT_REF ].isIntegral() ?
			worker->inputForCall( frame.body[ ipc::field::INPUT_REF ].asUInt64() ) :
			InFlightInput {}
	};

	const bool by_reference { referenced.input != nullptr };
	const auto& ref { frame.body[ ipc::field::GENERATED_REF ] };
	const auto generated_input { ref.isUInt64() ? worker->generatedInput( call_id, ref.asUInt64() ) : nullptr };

	if ( !kind )
	{
		reply[ ipc::field::ERROR ] = "unknown callback kind";
	}
	else if ( *kind == ipc::CallbackKind::APPEND_GENERATED )
	{
		// Transport for an existing generator, independent of nested module calls.
		const auto appended { worker->appendGenerated(
			call_id, frame.body[ ipc::field::CHUNK_OFFSET ].asUInt64(), std::move( frame.fds.front() ) ) };
		if ( appended )
			reply[ ipc::field::OK ] = true;
		else
			reply[ ipc::field::ERROR ] = appended.error();
	}
	else if ( *kind == ipc::CallbackKind::GENERATE && !frame.body[ ipc::field::HASH ].isString() )
	{
		reply[ ipc::field::ERROR ] = "generate callback did not carry a sha256 hash string";
	}
	else if ( !by_reference && !generated_input && frame.fds.empty() )
	{
		reply[ ipc::field::ERROR ] = "callback arrived without its payload";
	}
	else if ( depth + 1 > maxCallDepth() )
	{
		reply[ ipc::field::ERROR ] = std::format( "module call nesting exceeded the limit of {}", maxCallDepth() );
	}
	else if (
		auto input { by_reference    ? ExpectedInput { referenced.input } :
		             generated_input ? ExpectedInput { generated_input } :
		                               makeCallbackInput( std::move( frame.fds.front() ) ) };
		!input )
	{
		reply[ ipc::field::ERROR ] = input.error();
	}
	else if (
		const auto detected {
			by_reference ? referenced.mime_id :
						   co_await mime::prescanMime( mime::MimeReader { ( *input )->blob().view() } ) };
		detected == mime_ids::UNKNOWN )
	{
		reply[ ipc::field::ERROR ] = "could not determine the mime type of the callback payload";
	}
	else
	{
		auto& loader { ModuleLoader::instance() };

		RemoteCallData data {
			.input = *input, .mime_id = detected, .extra = frame.body[ ipc::field::EXTRA ], .depth = depth + 1
		};

		switch ( *kind )
		{
			case ipc::CallbackKind::APPEND_GENERATED:
				break; // Handled before MIME detection.
			case ipc::CallbackKind::PROBE:
				{
					ModuleCapability capability {};
					capability.mime_id = detected;
					capability.has_metadata = !loader.getParserFor( detected ).empty();
					capability.has_thumbnailer = !loader.getThumbnailerFor( detected ).empty();
					capability.has_generator = !loader.getGeneratorsFor( detected ).empty();

					reply[ ipc::field::CAPABILITY ] = ipc::toJson( capability );
					reply[ ipc::field::OK ] = true;
					break;
				}
			case ipc::CallbackKind::THUMBNAIL:
				{
					const auto thumbnailers { loader.getThumbnailerFor( detected ) };
					if ( thumbnailers.empty() )
					{
						reply[ ipc::field::ERROR ] = std::format( "no thumbnailer for mime type {}", detected );
						break;
					}

					// Read before the move: `data` owns the extra the caller sent.
					const auto width { requestedThumbnailEdge( data.extra, ipc::field::WIDTH ) };
					const auto height { requestedThumbnailEdge( data.extra, ipc::field::HEIGHT ) };

					auto thumbnail {
						co_await thumbnailers.front()->createThumbnailRaw( std::move( data ), width, height )
					};

					if ( !thumbnail )
					{
						reply[ ipc::field::ERROR ] = thumbnail.error();
						break;
					}

					auto blob { ipc::Blob::fromBytes( thumbnail->m_pixel_data ) };
					if ( !blob )
					{
						reply[ ipc::field::ERROR ] = blob.error();
						break;
					}

					produced = std::move( *blob );
					reply_fds.emplace_back( produced.fd() );
					reply[ ipc::field::THUMBNAIL ] = ipc::thumbnailHeaderToJson( *thumbnail );
					reply[ ipc::field::OK ] = true;
					break;
				}
			case ipc::CallbackKind::GENERATE:
				{
					const auto generators { loader.getGeneratorsFor( detected ) };
					if ( generators.empty() )
					{
						reply[ ipc::field::ERROR ] = std::format( "no generator for mime type {}", detected );
						break;
					}

					const auto hex { frame.body[ ipc::field::HASH ].asString() };
					if ( hex.size() != ( 256 / 8 ) * 2 )
					{
						reply[ ipc::field::ERROR ] = "generate callback did not carry a sha256 hash";
						break;
					}

					const auto hash { SHA256::fromHex( hex ) };
					if ( !hash )
					{
						reply[ ipc::field::ERROR ] = hash.error();
						break;
					}

					auto generated { co_await generators.front()->generate( std::move( data ), hash->data() ) };

					if ( !generated )
					{
						reply[ ipc::field::ERROR ] = generated.error();
						break;
					}

					if ( generated->size() > ipc::GENERATION_CHUNK_BYTES )
					{
						auto file { CallInput::forBlob( std::move( *generated ) ) };
						if ( !file )
						{
							reply[ ipc::field::ERROR ] = file.error();
							break;
						}
						auto shared { std::make_shared< const CallInput >( std::move( *file ) ) };
						if ( !worker->rememberGenerated( call_id, callback_id, shared ) )
						{
							reply[ ipc::field::ERROR ] = "Cannot register generated file for this call";
							break;
						}
						reply[ ipc::field::GENERATED_REF ] = Json::UInt64 { callback_id };
						generated_reply = std::move( shared );
						reply_fds.emplace_back( generated_reply->fd() );
					}
					else
					{
						produced = std::move( *generated );
						reply_fds.emplace_back( produced.fd() );
					}
					reply[ ipc::field::OK ] = true;
					break;
				}
		}
	}

	if ( const auto posted { worker->post( reply, reply_fds ) }; !posted )
	{
		Json::Value failure {};
		failure[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::CALLBACK_RESULT );
		failure[ ipc::field::CALLBACK_ID ] = Json::UInt64 { callback_id };
		failure[ ipc::field::OK ] = false;
		failure[ ipc::field::ERROR ] = std::format( "Cannot transmit callback response: {}", posted.error() );
		if ( const auto fallback { worker->post( failure ) }; !fallback )
			worker->terminate( std::format( "Cannot answer module callback {}: {}", callback_id, fallback.error() ) );
	}

	co_return;
}

void ModuleLoader::serviceCallback( std::shared_ptr< WorkerProcess > worker, ipc::Frame frame )
{
	folly::coro::co_withExecutor(
		folly::getGlobalCPUExecutor(), runCallback( std::move( worker ), std::move( frame ) ) )
		.start();
}

} // namespace idhan::modules
