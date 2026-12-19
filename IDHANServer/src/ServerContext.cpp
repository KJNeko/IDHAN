#include "ServerContext.hpp"
#include "jobs/JobContext.hpp"
#include "maintenance/HashMaintenance.hpp"
#include "maintenance/TagMaintenance.hpp"
#include "maintenance/ModuleMaintenance.hpp"
#include "config/consumeFlag.hpp"

#include <folly/executors/GlobalExecutor.h>
#include <folly/coro/Task.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <folly/executors/thread_factory/NamedThreadFactory.h>
#include <spdlog/async_logger.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <paths.hpp>

#include "ConnectionArguments.hpp"
#include "NET_CONSTANTS.hpp"
#include "auth/authKeys.hpp"
#include "idhan/SHA256.hpp"
#include "db/ManagementConnection.hpp"
#include "db/fileInfo.hpp"
#include "downloader/ServerDownloadSessions.hpp"
#include "events/ServerEvents.hpp"
#include "embeddings/embeddings.hpp"
#include "filesystem/ThumbnailCache.hpp"
#include "idhan/io/IOUring.hpp"
#include "httpapi/EventLogSink.hpp"
#include "httpapi/EventSessions.hpp"
#include "httpapi/apiAuth.hpp"
#include "httpapi/clusters.hpp"
#include "httpapi/downloadSession.hpp"
#include "httpapi/downloaderUserAgents.hpp"
#include "httpapi/events.hpp"
#include "httpapi/embeddings.hpp"
#include "httpapi/fileMetadata.hpp"
#include "httpapi/generateApiKey.hpp"
#include "httpapi/health.hpp"
#include "httpapi/heartbeat.hpp"
#include "httpapi/hydrus.hpp"
#include "httpapi/importFile.hpp"
#include "httpapi/info.hpp"
#include "httpapi/jobs.hpp"
#include "httpapi/maintenance.hpp"
#include "httpapi/recordFile.hpp"
#include "httpapi/records.hpp"
#include "httpapi/relationships.hpp"
#include "httpapi/search.hpp"
#include "httpapi/tags.hpp"
#include "httpapi/thumbnail.hpp"
#include "httpapi/version.hpp"
#include "idhan/db/DBConfig.hpp"
#include "idhan/db/DBContext.hpp"
#include "idhan/downloader/RedactingLogger.hpp"
#include "idhan/downloader/url/Url.hpp"
#include "idhan/http/server/HTTPConfig.hpp"
#include "idhan/http/server/HTTPServer.hpp"
#include "idhan/http/routing/RouteRegistry.hpp"
#include "httpapi/nativeRoutes.hpp"
#include "logging/log.hpp"
#include "spdlog/async.h"
#include "urls/UrlNormalization.hpp"

namespace idhan
{

void printCoreLocation()
{
	if ( std::ifstream ifs( "/proc/sys/kernel/core_pattern" ); ifs )
	{
		std::string loc {};
		ifs >> loc;
		log::info( "Core dumps located at: {}", loc );
	}
}

std::shared_ptr< spdlog::logger > ServerContext::createLogger( const ConnectionArguments& arguments )
{
	if ( !arguments.use_stdout ) log::warn( "use_stdout is false, This will be the last IDHAN output via stdout!" );

	constexpr std::size_t KiB { 1024 };
	constexpr std::size_t MiB { KiB * 1024 };

	const std::filesystem::path log_path { config::getLogPath() };

	const std::size_t ring_buffer_size { config::getSilentDefault< std::size_t >( "logging", "buffer_size", 1000000 ) };

	std::vector< spdlog::sink_ptr > sinks {};

	std::shared_ptr< spdlog::sinks::ringbuffer_sink_mt > ring_buffer {};
	if ( ring_buffer_size > 0 )
	{
		ring_buffer = std::make_shared< spdlog::sinks::ringbuffer_sink_mt >( ring_buffer_size );
		sinks.emplace_back( ring_buffer );
		ring_buffer->set_level( spdlog::level::trace );
	}
	else
	{
		log::info( "In-memory log ring buffer disabled (logging.buffer_size=0); /log endpoint unavailable" );
	}

	auto& trace_file_logger { sinks.emplace_back(
		std::make_shared< spdlog::sinks::rotating_file_sink_mt >( log_path / "trace.log", MiB * 2, 4, true ) ) };

	trace_file_logger->set_level( spdlog::level::trace );

	auto& info_file_logger { sinks.emplace_back(
		std::make_shared< spdlog::sinks::rotating_file_sink_mt >( log_path / "info.log", MiB * 2, 4, true ) ) };

	info_file_logger->set_level( spdlog::level::info );

	auto& error_file_logger { sinks.emplace_back(
		std::make_shared< spdlog::sinks::rotating_file_sink_mt >( log_path / "error.log", MiB * 16, 4, true ) ) };

	error_file_logger->set_level( spdlog::level::warn );

	auto& event_logger {
		sinks.emplace_back( std::make_shared< httpapi::EventLogSink >( httpapi::EventSessions::global() ) )
	};

	event_logger->set_level( spdlog::level::trace );

	if ( arguments.use_stdout )
	{
		auto& stdout_logger { sinks.emplace_back( std::make_shared< spdlog::sinks::stdout_color_sink_mt >() ) };
		stdout_logger->set_level( arguments.log_level );
	}

	auto logger { std::make_shared< downloader::RedactingLogger >( "default", sinks.begin(), sinks.end() ) };

	logger->set_formatter( log::makeServerFormatter() );
	logger->set_level( spdlog::level::trace );

	spdlog::set_default_logger( logger );
	log::setServerLogger( logger, ring_buffer );

	logger->flush_on( spdlog::level::warn );
	spdlog::flush_every( std::chrono::seconds( 5 ) );

	const auto console_level { spdlog::level::to_string_view( arguments.log_level ) };
	log::info(
		"Logging initialized: console {}, directory {}",
		arguments.use_stdout ? std::string_view { console_level.data(), console_level.size() } : "disabled",
		log_path );

	return logger;
}

void setupTempPath()
{
	const std::filesystem::path tmp_path {
		config::getSilentDefault< std::string >( "server", "temp_path", "/tmp/idhan" )
	};

	constexpr std::string_view marker_file { "idhan.active" };
	const auto marker_path { tmp_path / marker_file };

	if ( std::filesystem::exists( tmp_path ) )
	{
		if ( std::ifstream ifs( marker_path ); ifs )
		{
			__pid_t pid;
			ifs >> pid;

			if ( 0 == kill( pid, 0 ) )
			{
				log::critical(
					"Marker remains from previous IDHAN instance at {}, Delete it only if you are sure the old instance is dead (PID {} is still alive)",
					marker_path.string(),
					pid );
				std::abort();
			}
			else
			{
				log::warn(
					"The marker file found at {} indicates that IDHAN should be running as PID {}, But there was no process with that PID! May indicate a bad shutdown",
					marker_path.string(),
					pid );
			}
		}
	}

	std::filesystem::create_directories( tmp_path );

	if ( std::ofstream ofs( marker_path ); ofs )
	{
		ofs << getpid();
	}
	else
	{
		log::critical( "IDHAN could not create it's running marker at {}", marker_path.string() );
		std::abort();
	}
}

void ServerContext::startReplacementStack()
{
	log::trace( "Starting replacement HTTP/DB stack (prep only, no routes yet)" );

	db::DBConfig db_config { db::DBConfig::defaults() };
	db_config.host = args.hostname;
	db_config.port = args.port;
	db_config.database = args.dbname;
	db_config.user = args.user;
	db_config.password = args.password;
	db_config.schema = args.schema;
	db_config.extension_schema = args.extension_schema;
	db_config.validate();

	m_db_executor = std::make_shared< folly::CPUThreadPoolExecutor >(
		1, std::make_shared< folly::NamedThreadFactory >( "idhan-db" ) );

	m_db_context = std::make_unique< db::DBContext >( db_config, folly::getKeepAliveToken( m_db_executor.get() ) );

	const auto db_executor { folly::getKeepAliveToken( m_db_executor.get() ) };

	// Run on IDHANDb's executor; blockingWait would drive it inline on this thread.
	folly::coro::co_withExecutor( db_executor, m_db_context->start() ).start().get();

	log::info( "Replacement DB stack connected to {}:{}", db_config.host, db_config.port );

	const auto marker_recovery { config::consumeFlag( "cluster", "recreate_missing_markers" ) };
	if ( !marker_recovery ) throw std::runtime_error( marker_recovery.error() );

	folly::coro::co_withExecutor(
		db_executor,
		[ this, recreate_markers = *marker_recovery ]() -> runtime::Task<>
		{
			co_await db::preloadMimes( *m_db_context );
			co_await m_clusters->reloadClusters( *m_db_context, recreate_markers );
			co_await embeddings::registerEmbeddingModels( *m_db_context );

			const auto key_count { co_await auth::keyCount( *m_db_context ) };
			if ( key_count == 0 )
				log::warn( "No API keys found, One will be generated at first navigation to /generate_api_key" );
		}() )
		.start()
		.get();

	m_module_maintenance = std::make_unique< maintenance::ModuleMaintenance >( *m_module_loader );
	m_hash_maintenance = std::make_unique< maintenance::HashMaintenance >( *m_db_context, db_executor );
	m_tag_maintenance = maintenance::startTagMaintenance( *m_db_context, db_executor );

	const bool downloader_enabled { config::getSilentDefault< bool >( "downloader", "enabled", true ) };
	const auto parser_dir {
		config::getSilentDefault< std::string >( "downloader", "parser_path", IDHAN_DOWNLOADER_PARSER_DIR )
	};
	auto url_registry {
		downloader_enabled || std::filesystem::is_directory( parser_dir ) ?
			std::make_shared< ParserRegistry >( parser_dir ) :
			std::make_shared< ParserRegistry >()
	};
	helpers::setUrlClassRegistry( url_registry );
	if ( downloader_enabled )
	{
		m_postgresql_management->acquireDownloaderLock( args.schema );
		m_download_executor = std::make_unique< folly::CPUThreadPoolExecutor >( 4 );
		const auto work { folly::getKeepAliveToken( *m_download_executor ) };
		const auto js_executor { folly::SerialExecutor::create( work ) };
		m_downloads = std::make_unique< downloader::ServerDownloadSessions >(
			*m_db_context, std::move( url_registry ), js::JSExecutors { js_executor, work } );
		m_downloads->restoreSync();
		m_downloads->startSubscriptions();
	}
	else
	{
		const auto learned {
			folly::coro::co_withExecutor( db_executor, db::learnedDownloadHosts( *m_db_context ) ).start().get()
		};
		for ( const auto& [ parser, origin, url_class ] : learned )
		{
			if ( const auto parsed { downloader::parseUrl( origin ) } )
				(void)url_registry->learnHost( parser, *parsed, url_class );
		}
	}

	http::HTTPConfig http_config { http::HTTPConfig::defaults() };
	http_config.ipv4_listen = config::get< std::string >( "host", "ipv4_listen", "127.0.0.1" );
	http_config.ipv6_listen = config::get< std::string >( "host", "ipv6_listen", "::1" );
	http_config.port = config::get< std::uint16_t >( "server", "port", IDHAN_DEFAULT_PORT );
	http_config.tls = config::get< bool >( "host", "use_tls", false );
	http_config.self_sign_tls = config::get< bool >( "host", "self_sign_tls", false );
	http_config.certificate =
		config::get< std::string, config::no_warn_on_default >( "host", "server_cert_path", "./server.crt" );
	http_config.private_key =
		config::get< std::string, config::no_warn_on_default >( "host", "server_key_path", "./server.key" );

	http::RouteRegistry routes {};
	m_heartbeat = std::make_unique< httpapi::HeartbeatService >();
	httpapi::registerNativeRoutes( routes, *m_db_context );
	for ( auto& route : httpapi::hydrusRoutes( *m_db_context ) ) routes.add( std::move( route ) );

	routes.seal();

	m_http_server = std::make_unique< http::HTTPServer >( http_config, std::move( routes ) );
	m_http_server->start();
	httpapi::setDownloadSessionService( m_downloads.get() );
	httpapi::setDownloaderUserAgentService( m_downloads.get() );

	log::info( "IDHAN initialization finished" );
	log::info( "Server available at http://localhost:{}", m_http_server->port() );
	log::info( "==== IDHAN READY: accepting requests ==== on port {}", m_http_server->port() );
}

ServerContext::ServerContext( const ConnectionArguments& arguments ) :
  m_logger( createLogger( arguments ) ),
  m_postgresql_management( std::make_unique< ManagementConnection >( arguments ) ),
  args( arguments )
{
	log::info( "IDHAN initialization starting" );

	log::trace( "ServerContext constructor entered" );

	log::trace( "Calling printCoreLocation" );
	printCoreLocation();
	log::trace( "printCoreLocation completed" );

	log::trace( "Setting up temp path" );
	setupTempPath();
	log::trace( "Temp path setup completed" );

	IOUring::init();
	log::trace( "IOUring engine initialised" );

	m_module_loader = std::make_unique< modules::ModuleLoader >();

	m_clusters = std::make_unique< filesystem::ClusterManager >();
	log::info( "Thumbnails location: {}", getThumbnailsPath().string() );

	if ( getPurgeThumbnailsOnBoot() )
	{
		const auto deleted {
			folly::coro::co_withExecutor(
				folly::getGlobalCPUExecutor(), filesystem::clearThumbnailCache( getThumbnailsPath() ) )
				.start()
				.get()
		};
		if ( deleted )
			log::info( "Purged {} cached thumbnails on boot", *deleted );
		else
			log::warn( "Could not purge the thumbnail cache on boot: {}", deleted.error() );
	}

	startReplacementStack();
}

void ServerContext::run( const sigset_t& shutdown_signals )
{
	log::info( "Starting runtime" );

	int received_signal {};
	const int error { sigwait( &shutdown_signals, &received_signal ) };
	if ( error != 0 )
	{
		log::error( "Could not wait for shutdown signals (error {})", error );
		return;
	}

	log::info( "Received signal {}, shutting down", received_signal );

	log::info( "Exiting runtime" );
}

ServerContext::~ServerContext()
{
	if ( m_heartbeat != nullptr ) m_heartbeat->shutdown();
	if ( m_http_server != nullptr ) m_http_server->stopAdmission();
	if ( m_downloads )
	{
		try
		{
			m_downloads->stopAdmissionSync();
		}
		catch ( const std::exception& error )
		{
			log::error( "Could not stop downloader admission: {}", error.what() );
		}
	}

	server::events().shutdown();
	if ( m_http_server != nullptr ) m_http_server->stop();
	httpapi::setDownloadSessionService( nullptr );
	httpapi::setDownloaderUserAgentService( nullptr );
	helpers::setUrlClassRegistry( nullptr );
	m_downloads.reset();
	m_download_executor.reset();

	m_tag_maintenance = {};
	m_hash_maintenance.reset();
	m_module_maintenance.reset();
	// Must match the key setupTempPath() created the directory under.
	const auto upload_path { config::getSilentDefault< std::string >( "server", "temp_path", "/tmp/idhan" ) };
	std::filesystem::remove_all( upload_path );
}

} // namespace idhan
