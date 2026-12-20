#include "WorkerRunner.hpp"

#include <spdlog/spdlog.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <poll.h>
#include <unistd.h>
#include <utility>

#include "EmbeddingModule.hpp"
#include "GeneratorModule.hpp"
#include "GeneratorSink.hpp"
#include "MetadataModule.hpp"
#include "MimeModule.hpp"
#include "ThumbnailerModule.hpp"
#include "idhan/SHA256.hpp"
#include "ipc/BlobFile.hpp"
#include "ipc/MemfdSink.hpp"

namespace idhan::runner
{

struct CallScope
{
	std::uint64_t call_id { 0 };
	std::uint32_t depth { 0 };

	const ModuleFile* input { nullptr };
};

thread_local CallScope t_scope {};

// A disk-backed result is borrowed from the server for the lifetime of the parent call.
// A later callback refers to it by ID instead of returning an unsealed descriptor.
class GeneratedInput final : public ipc::BlobFile
{
	std::function< void() > m_release;

  public:

	const std::uint64_t ref;

	GeneratedInput( ipc::Blob blob, std::uint64_t id, std::function< void() > release ) :
	  BlobFile( std::move( blob ) ),
	  m_release( std::move( release ) ),
	  ref( id )
	{}

	~GeneratedInput() override { m_release(); }
};

[[nodiscard]] std::vector< std::byte > toVector( const std::span< const std::byte > bytes )
{
	return std::vector< std::byte > { bytes.begin(), bytes.end() };
}

constexpr std::size_t COPY_CHUNK { 256u * 1024u };

[[nodiscard]] std::expected< ipc::UniqueFd, std::string > copyToMemfd( const ModuleFile& file )
{
	auto sink { ipc::MemfdSink::create() };
	if ( !sink ) return std::unexpected( sink.error() );

	const std::size_t total { file.size() };
	if ( const auto reserved { ( *sink )->reserve( total ) }; !reserved ) return std::unexpected( reserved.error() );

	std::vector< std::byte > buffer( std::min( total, COPY_CHUNK ) );

	for ( std::size_t offset = 0; offset < total; )
	{
		const auto count {
			file.read( std::span { buffer }.first( std::min( buffer.size(), total - offset ) ), offset )
		};
		if ( !count ) return std::unexpected( count.error() );

		if ( *count == 0 ) return std::unexpected( std::format( "handle ended at {} of {} bytes", offset, total ) );

		if ( const auto written { ( *sink )->write( std::span { buffer }.first( *count ) ) }; !written )
			return std::unexpected( written.error() );

		offset += *count;
	}

	return ( *sink )->seal();
}

[[nodiscard]] std::size_t payloadSize( const int fd )
{
	if ( fd < 0 ) return 0;

	struct stat info {};
	if ( ::fstat( fd, &info ) < 0 ) return 0;

	return static_cast< std::size_t >( info.st_size );
}

[[nodiscard]] std::string describeResult( const ipc::CallOp op, const Json::Value& body, const int payload_fd )
{
	switch ( op )
	{
		case ipc::CallOp::METADATA:
			return std::format( "{} metadata fields", body[ ipc::field::METADATA ].size() );
		case ipc::CallOp::THUMB_RGBA:
			[[fallthrough]];
		case ipc::CallOp::THUMB_FILE:
			{
				const auto& thumbnail { body[ ipc::field::THUMBNAIL ] };

				return std::format(
					"{}x{} RGB, {} bytes{}",
					thumbnail[ ipc::field::WIDTH ].asUInt64(),
					thumbnail[ ipc::field::HEIGHT ].asUInt64(),
					payloadSize( payload_fd ),
					thumbnail[ ipc::field::CACHE_THUMBNAIL ].asBool() ? "" : ", not cacheable" );
			}
		case ipc::CallOp::GENERATE:
			return std::format( "{} bytes generated", payloadSize( payload_fd ) );
		case ipc::CallOp::EMBED:
			[[fallthrough]];
		case ipc::CallOp::EMBED_TEXT:
			return std::format( "{}-dimension vector", body[ ipc::field::EMBEDDING ].size() );
		case ipc::CallOp::MIME_PARSE:
			return std::format( "mime id {}", body[ ipc::field::MIME_ID ].asInt() );
	}

	return "done";
}

std::size_t residentSetKb()
{
	std::ifstream statm { "/proc/self/statm" };
	if ( !statm.is_open() ) return 0;

	std::size_t total_pages { 0 };
	std::size_t resident_pages { 0 };
	statm >> total_pages >> resident_pages;

	if ( !statm ) return 0;

	const auto page_size { static_cast< std::size_t >( ::sysconf( _SC_PAGESIZE ) ) };

	return ( resident_pages * page_size ) / 1024;
}

WorkerRunner::WorkerRunner( RunnerOptions options ) : m_options( std::move( options ) )
{
	m_socket = m_options.socket_fd;
}

std::expected< void, std::string > WorkerRunner::send( const Json::Value& body, const std::span< const int > fds )
{
	{
		const std::lock_guard< std::mutex > guard { m_write_mutex };
		if ( const auto queued { m_writer.enqueue( body, fds ) }; !queued ) return std::unexpected( queued.error() );
	}

	// Absent only on the --describe path, which has no IO loop and flushes by hand.
	if ( !m_wakeup ) return {};

	const std::uint64_t one { 1 };
	if ( ::write( m_wakeup.get(), &one, sizeof( one ) ) < 0 && errno != EAGAIN )
		return std::unexpected( std::format( "waking the worker IO loop failed: {}", std::strerror( errno ) ) );

	return {};
}

std::expected< void, std::string > WorkerRunner::flush()
{
	while ( true )
	{
		{
			const std::lock_guard< std::mutex > guard { m_write_mutex };

			const auto drained { m_writer.drain( m_socket ) };
			if ( !drained ) return std::unexpected( drained.error() );
			if ( *drained ) return {};
		}

		pollfd waiting { .fd = m_socket, .events = POLLOUT, .revents = 0 };
		if ( ::poll( &waiting, 1, -1 ) < 0 && errno != EINTR )
			return std::unexpected( std::format( "waiting for the host to read failed: {}", std::strerror( errno ) ) );
	}
}

std::expected< void, std::string > WorkerRunner::load()
{
	auto library { ModuleLibrary::load( m_options.library, makeCallbacks(), !m_options.describe_only ) };
	if ( !library ) return std::unexpected( library.error() );

	m_library = std::move( *library );

	m_module_locks.reserve( m_library.size() );
	for ( std::size_t i = 0; i < m_library.size(); ++i )
		m_module_locks.emplace_back( std::make_unique< std::recursive_mutex >() );

	return {};
}

Json::Value WorkerRunner::manifestJson() const
{
	Json::Value body {};
	body[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::MANIFEST );

	// arrayValue explicitly: a library exporting nothing must serialise as [] rather than null.
	Json::Value modules { Json::arrayValue };
	for ( const auto& entry : m_library.manifest() ) modules.append( ipc::toJson( entry ) );
	body[ ipc::field::MODULES ] = modules;

	return body;
}

std::expected< void, std::string > WorkerRunner::describe()
{
	if ( const auto queued { send( manifestJson() ) }; !queued ) return std::unexpected( queued.error() );

	return flush();
}

std::expected< WorkerRunner::CallbackInput, std::string > WorkerRunner::describeInput( const ModuleFile& file )
{
	CallbackInput input {};

	if ( &file == t_scope.input )
	{
		input.fields[ ipc::field::INPUT_REF ] = static_cast< Json::UInt64 >( t_scope.call_id );
		return input;
	}

	if ( const auto* generated { dynamic_cast< const GeneratedInput* >( &file ) } )
	{
		input.fields[ ipc::field::GENERATED_REF ] = Json::UInt64 { generated->ref };
		return input;
	}

	input.fields[ ipc::field::FILE_SIZE ] = Json::UInt64 { file.size() };

	if ( const auto* existing { dynamic_cast< const ipc::BlobFile* >( &file ) };
	     existing != nullptr && existing->fd() >= 0 )
	{
		input.fd = existing->fd();
		return input;
	}

	auto copied { copyToMemfd( file ) };
	if ( !copied ) return std::unexpected( copied.error() );

	input.owned = std::move( *copied );
	input.fd = input.owned.get();

	return input;
}

ModuleCallbacks WorkerRunner::makeCallbacks()
{
	ModuleCallbacks callbacks {};

	const auto attach =
		[ this ]( const ModuleFile& file, Json::Value& body ) -> std::expected< CallbackInput, ModuleError >
	{
		auto described { describeInput( file ) };
		if ( !described ) return std::unexpected( ModuleError { described.error() } );

		for ( const auto& key : described->fields.getMemberNames() ) body[ key ] = described->fields[ key ];

		return std::move( *described );
	};

	callbacks.thumbnail = [ this, attach ]( const ModuleFile& file, Json::Value extra, std::string file_name )
		-> std::expected< ThumbnailInfo, ModuleError >
	{
		Json::Value body {};
		body[ ipc::field::EXTRA ] = std::move( extra );
		body[ ipc::field::FILE_NAME ] = std::move( file_name );

		auto payload { attach( file, body ) };
		if ( !payload ) return std::unexpected( payload.error() );

		auto pending { dispatchCallback( ipc::CallbackKind::THUMBNAIL, body, payload->fds() ) };
		if ( !pending ) return std::unexpected( ModuleError { pending.error() } );

		auto& answer { **pending };
		if ( !answer.ok ) return std::unexpected( ModuleError { answer.error } );

		return ipc::thumbnailFromJson( answer.body[ ipc::field::THUMBNAIL ], toVector( answer.blob.bytes() ) )
		    .transform_error( []( std::string error ) { return ModuleError { std::move( error ) }; } );
	};

	callbacks.generate =
		[ this, attach ](
			const ModuleFile& file,
			const std::array< std::byte, 256 / 8 > hash,
			Json::Value extra,
			std::string file_name ) -> std::expected< std::unique_ptr< ModuleFile >, ModuleError >
	{
		Json::Value body {};
		body[ ipc::field::HASH ] = idhan::SHA256::fromBuffer( hash ).hex();
		body[ ipc::field::EXTRA ] = std::move( extra );
		body[ ipc::field::FILE_NAME ] = std::move( file_name );

		auto payload { attach( file, body ) };
		if ( !payload ) return std::unexpected( payload.error() );

		auto pending { dispatchCallback( ipc::CallbackKind::GENERATE, body, payload->fds() ) };
		if ( !pending ) return std::unexpected( ModuleError { pending.error() } );

		auto& answer { **pending };
		if ( !answer.ok ) return std::unexpected( ModuleError { answer.error } );

		if ( !answer.blob.valid() ) return std::unexpected( "Missing generated file" );
		if ( answer.body[ ipc::field::GENERATED_REF ].isNull() )
			return std::make_unique< ipc::BlobFile >( std::move( answer.blob ) );

		const auto ref { answer.body[ ipc::field::GENERATED_REF ].asUInt64() };
		Json::Value release {};
		release[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::RELEASE_GENERATED );
		release[ ipc::field::CALL_ID ] = Json::UInt64 { t_scope.call_id };
		release[ ipc::field::GENERATED_REF ] = Json::UInt64 { ref };
		return std::make_unique< GeneratedInput >(
			std::move( answer.blob ),
			ref,
			[ this, release = std::move( release ) ]()
			{
				// The host also clears all references on call completion or disconnect.
				if ( !m_stopping.load() ) (void)send( release );
			} );
	};

	callbacks.probe = [ this, attach ]( const ModuleFile& file, std::string file_name )
		-> std::expected< ModuleCapability, ModuleError >
	{
		Json::Value body {};
		body[ ipc::field::FILE_NAME ] = std::move( file_name );

		auto payload { attach( file, body ) };
		if ( !payload ) return std::unexpected( payload.error() );

		auto pending { dispatchCallback( ipc::CallbackKind::PROBE, body, payload->fds() ) };
		if ( !pending ) return std::unexpected( ModuleError { pending.error() } );

		auto& answer { **pending };
		if ( !answer.ok ) return std::unexpected( ModuleError { answer.error } );

		return ipc::capabilityFromJson( answer.body[ ipc::field::CAPABILITY ] )
		    .transform_error( []( std::string error ) { return ModuleError { std::move( error ) }; } );
	};

	return callbacks;
}

std::expected< std::shared_ptr< WorkerRunner::PendingCallback >, std::string > WorkerRunner::dispatchCallback(
	const ipc::CallbackKind kind,
	const Json::Value& body,
	const std::span< const int > fds )
{
	auto pending { std::make_shared< PendingCallback >() };
	pending->generated_file = kind == ipc::CallbackKind::GENERATE;

	std::uint64_t id { 0 };
	{
		const std::lock_guard< std::mutex > guard { m_callback_mutex };
		if ( m_stopping.load() ) return std::unexpected( std::string { "worker is shutting down; callback refused" } );

		id = m_next_callback_id++;
		m_callbacks.emplace( id, pending );
	}

	Json::Value frame { body };
	frame[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::CALLBACK );
	frame[ ipc::field::KIND ] = ipc::toWire( kind );
	frame[ ipc::field::CALLBACK_ID ] = static_cast< Json::UInt64 >( id );
	frame[ ipc::field::CALL_ID ] = static_cast< Json::UInt64 >( t_scope.call_id );
	frame[ ipc::field::DEPTH ] = static_cast< Json::UInt >( t_scope.depth );

	const auto sent { send( frame, fds ) };

	if ( !sent )
	{
		const std::lock_guard< std::mutex > guard { m_callback_mutex };
		m_callbacks.erase( id );
		return std::unexpected( sent.error() );
	}

	{
		std::unique_lock< std::mutex > guard { pending->mutex };
		pending->ready.wait( guard, [ &pending ] { return pending->answered; } );
	}

	{
		const std::lock_guard< std::mutex > guard { m_callback_mutex };
		m_callbacks.erase( id );
	}

	return pending;
}

void WorkerRunner::sendResult( const Json::Value& body, const std::span< const int > fds )
{
	const auto sent { send( body, fds ) };
	if ( sent ) return;

	Json::Value failure {};
	failure[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::RESULT );
	failure[ ipc::field::CALL_ID ] = body[ ipc::field::CALL_ID ];
	failure[ ipc::field::OK ] = false;
	failure[ ipc::field::ERROR ] = std::format( "Cannot transmit module result: {}", sent.error() );
	if ( const auto fallback { send( failure ) }; !fallback )
	{
		spdlog::error( "Cannot report result failure: {}", fallback.error() );
		::shutdown( m_socket, SHUT_RDWR );
	}
}

void WorkerRunner::handleCallbackResult( ipc::Frame&& frame )
{
	const std::uint64_t id { frame.body[ ipc::field::CALLBACK_ID ].asUInt64() };

	std::shared_ptr< PendingCallback > pending {};
	{
		const std::lock_guard< std::mutex > guard { m_callback_mutex };
		const auto found { m_callbacks.find( id ) };
		if ( found == m_callbacks.end() )
		{
			spdlog::warn( "Worker received a result for unknown callback {}", id );
			return;
		}
		pending = found->second;
	}

	ipc::Blob blob {};
	std::string blob_error {};
	if ( !frame.fds.empty() )
	{
		const auto& ref { std::as_const( frame.body )[ ipc::field::GENERATED_REF ] };
		// Only the server can supply a read-only generated file. Ordinary replies still require seals.
		const int flags { ::fcntl( frame.fds.front().get(), F_GETFL ) };
		const bool disk_file { pending->generated_file && ref.isUInt64() && ref.asUInt64() == id && flags >= 0
			                   && ( flags & O_ACCMODE ) == O_RDONLY };
		auto adopted { disk_file ? ipc::Blob::adopt( std::move( frame.fds.front() ) ) :
		                           ipc::Blob::adoptSealed( std::move( frame.fds.front() ) ) };
		if ( !ref.isNull() && !disk_file )
			blob_error = "Invalid generated file reference";
		else if ( adopted )
			blob = std::move( *adopted );
		else
			blob_error = adopted.error();
	}

	{
		const std::lock_guard< std::mutex > guard { pending->mutex };
		pending->ok = frame.body[ ipc::field::OK ].asBool();
		pending->error = frame.body[ ipc::field::ERROR ].asString();
		if ( !blob_error.empty() && pending->ok )
		{
			pending->ok = false;
			pending->error = std::move( blob_error );
		}
		pending->body = std::move( frame.body );
		pending->blob = std::move( blob );
		pending->answered = true;
	}

	pending->ready.notify_one();
}

void WorkerRunner::failAllCallbacks( const std::string& reason )
{
	std::vector< std::shared_ptr< PendingCallback > > parked {};
	{
		const std::lock_guard< std::mutex > guard { m_callback_mutex };
		for ( auto& [ id, pending ] : m_callbacks ) parked.emplace_back( pending );
	}

	for ( auto& pending : parked )
	{
		{
			const std::lock_guard< std::mutex > guard { pending->mutex };
			if ( pending->answered ) continue;
			pending->ok = false;
			pending->error = reason;
			pending->answered = true;
		}
		pending->ready.notify_one();
	}
}

std::expected< std::unique_ptr< ModuleFile >, std::string > WorkerRunner::adoptInput( ipc::Frame& frame )
{
	if ( frame.fds.empty() ) return std::unexpected( std::string { "call arrived without its input descriptor" } );

	auto blob { ipc::Blob::adopt( std::move( frame.fds.front() ) ) };
	if ( !blob ) return std::unexpected( blob.error() );

	blob->closeDescriptor();

	return std::make_unique< ipc::BlobFile >( std::move( *blob ) );
}

void WorkerRunner::handleCall( ipc::Frame&& frame )
{
	QueuedCall call {};
	call.call_id = frame.body[ ipc::field::CALL_ID ].asUInt64();
	call.mime_id = static_cast< MimeID >( frame.body[ ipc::field::MIME_ID ].asInt() );
	call.extra = frame.body[ ipc::field::EXTRA ];
	call.width = frame.body[ ipc::field::WIDTH ].asUInt64();
	call.height = frame.body[ ipc::field::HEIGHT ].asUInt64();
	call.phrase = frame.body[ ipc::field::PHRASE ].asString();
	call.depth = frame.body[ ipc::field::DEPTH ].asUInt();

	const auto op { ipc::fromWire< ipc::CallOp >( frame.body[ ipc::field::OP ] ) };

	const auto reject = [ this, &call ]( const std::string& reason )
	{
		Json::Value body {};
		body[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::RESULT );
		body[ ipc::field::CALL_ID ] = static_cast< Json::UInt64 >( call.call_id );
		body[ ipc::field::OK ] = false;
		body[ ipc::field::ERROR ] = reason;

		sendResult( body );
	};

	if ( !op )
	{
		reject( std::format( "unknown operation: {}", ipc::describeWireValue( frame.body[ ipc::field::OP ] ) ) );
		return;
	}
	call.op = *op;
	call.generation_limit = frame.body[ ipc::field::GENERATION_LIMIT ].asUInt64();

	if ( !frame.body[ ipc::field::MODULE_INDEX ].isUInt64() )
	{
		reject(
			std::format(
				"call carries no module index: {}",
				ipc::describeWireValue( frame.body[ ipc::field::MODULE_INDEX ] ) ) );
		return;
	}
	call.module_index = frame.body[ ipc::field::MODULE_INDEX ].asUInt64();

	if ( frame.body[ ipc::field::HASH ].isString() )
	{
		const auto hex { frame.body[ ipc::field::HASH ].asString() };
		if ( hex.size() == SHA256::size() * 2 )
		{
			const auto hash { SHA256::fromHex( hex ) };
			if ( !hash )
			{
				reject( hash.error() );
				return;
			}

			call.hash = hash->data();
		}
	}

	if ( call.op != ipc::CallOp::EMBED_TEXT )
	{
		auto file { adoptInput( frame ) };
		if ( !file )
		{
			reject( file.error() );
			return;
		}
		call.file = std::move( *file );
	}

	{
		const std::lock_guard< std::mutex > guard { m_queue_mutex };
		m_queue.emplace_back( std::move( call ) );
	}

	m_queue_ready.notify_one();
}

std::expected< std::pair< Json::Value, ipc::UniqueFd >, std::string > WorkerRunner::invoke(
	const QueuedCall& call,
	const std::shared_ptr< IDHANModule >& module )
{
	Json::Value body {};

	if ( call.op == ipc::CallOp::EMBED_TEXT )
	{
		const auto embedder { std::static_pointer_cast< EmbeddingModuleI >( module ) };

		if ( !embedder->supportsText() ) return std::unexpected( std::string { "this model has no text encoder" } );

		auto result { embedder->embedText( call.phrase ) };
		if ( !result ) return std::unexpected( result.error() );

		if ( result->m_vector.size() != embedder->dimensions() )
			return std::unexpected(
				std::format(
					"embedding module '{}' returned {} values but declares {} dimensions",
					embedder->modelName(),
					result->m_vector.size(),
					embedder->dimensions() ) );

		Json::Value values { Json::arrayValue };
		for ( const float value : result->m_vector ) values.append( static_cast< double >( value ) );

		body[ ipc::field::EMBEDDING ] = std::move( values );
		return std::pair { std::move( body ), ipc::UniqueFd {} };
	}

	ModuleCallData data { .file = *call.file, .mime_id = call.mime_id, .extra = call.extra };

	switch ( call.op )
	{
		case ipc::CallOp::METADATA:
			{
				auto result { std::static_pointer_cast< MetadataModuleI >( module )->parseFile( data ) };
				if ( !result ) return std::unexpected( result.error() );

				body[ ipc::field::METADATA ] = ipc::toJson( *result );
				return std::pair { std::move( body ), ipc::UniqueFd {} };
			}
		case ipc::CallOp::THUMB_RGBA:
			[[fallthrough]];
		case ipc::CallOp::THUMB_FILE:
			{
				const auto thumbnailer { std::static_pointer_cast< ThumbnailerModuleI >( module ) };

				auto result { call.op == ipc::CallOp::THUMB_RGBA ?
				                  thumbnailer->createThumbnailRaw( data, call.width, call.height ) :
				                  thumbnailer->createThumbnailFile( data, call.width, call.height ) };

				if ( !result ) return std::unexpected( result.error() );

				auto sink { ipc::MemfdSink::create() };
				if ( !sink ) return std::unexpected( sink.error() );

				if ( const auto reserved { ( *sink )->reserve( result->m_pixel_data.size() ) }; !reserved )
					return std::unexpected( reserved.error() );

				if ( const auto written { ( *sink )->write( result->m_pixel_data ) }; !written )
					return std::unexpected( written.error() );

				auto pixels { ( *sink )->seal() };
				if ( !pixels ) return std::unexpected( pixels.error() );

				body[ ipc::field::THUMBNAIL ] = ipc::thumbnailHeaderToJson( *result );
				return std::pair { std::move( body ), std::move( *pixels ) };
			}
		case ipc::CallOp::GENERATE:
			{
				auto sink { ipc::MemfdSink::create() };
				if ( !sink ) return std::unexpected( sink.error() );

				auto flush = [ this ]( std::size_t offset, int fd ) -> std::expected< void, ModuleError >
				{
					Json::Value chunk {};
					chunk[ ipc::field::CHUNK_OFFSET ] = Json::UInt64 { offset };
					auto reply { dispatchCallback( ipc::CallbackKind::APPEND_GENERATED, chunk, { &fd, 1 } ) };
					if ( !reply ) return std::unexpected( reply.error() );
					if ( !( *reply )->ok ) return std::unexpected( ( *reply )->error );
					return {};
				};

				// A legacy host has no chunk receiver. Keep its original sealed result path.
				auto generator { std::static_pointer_cast< GeneratorModuleI >( module ) };
				if ( !call.generation_limit )
				{
					if ( const auto result { generator->generate( data, call.hash, **sink ) }; !result )
						return std::unexpected( result.error() );
					auto fd { ( *sink )->seal() };
					if ( !fd ) return std::unexpected( fd.error() );
					return std::pair { std::move( body ), std::move( *fd ) };
				}
				GeneratorSink output { std::move( *sink ), call.generation_limit, flush };
				if ( const auto result { generator->generate( data, call.hash, output ) }; !result )
					return std::unexpected( result.error() );

				body[ ipc::field::FILE_SIZE ] = Json::UInt64 { output.written() };
				auto generated { output.finish() };
				if ( !generated ) return std::unexpected( generated.error() );

				return std::pair { std::move( body ), std::move( *generated ) };
			}
		case ipc::CallOp::EMBED:
			{
				const auto embedder { std::static_pointer_cast< EmbeddingModuleI >( module ) };

				auto result { embedder->embed( data ) };
				if ( !result ) return std::unexpected( result.error() );

				if ( result->m_vector.size() != embedder->dimensions() )
					return std::unexpected(
						ModuleError { std::format(
							"embedding module '{}' returned {} values but declares {} dimensions",
							embedder->modelName(),
							result->m_vector.size(),
							embedder->dimensions() ) } );

				Json::Value values { Json::arrayValue };
				for ( const float value : result->m_vector ) values.append( static_cast< double >( value ) );

				body[ ipc::field::EMBEDDING ] = std::move( values );
				return std::pair { std::move( body ), ipc::UniqueFd {} };
			}
		case ipc::CallOp::MIME_PARSE:
			{
				const auto result { std::static_pointer_cast< MimeModuleI >( module )->parseMime( data ) };
				if ( !result ) return std::unexpected( result.error() );

				body[ ipc::field::MIME_ID ] = static_cast< Json::Int >( *result );
				return std::pair { std::move( body ), ipc::UniqueFd {} };
			}
		case ipc::CallOp::EMBED_TEXT:
			// Returned above, before ModuleCallData was built. Listed only so -Wswitch-enum passes.
			break;
	}

	return std::unexpected( std::string { "unreachable operation" } );
}

void WorkerRunner::runCall( QueuedCall call )
{
	t_scope = CallScope { .call_id = call.call_id, .depth = call.depth, .input = call.file.get() };

	Json::Value body {};
	body[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::RESULT );
	body[ ipc::field::CALL_ID ] = static_cast< Json::UInt64 >( call.call_id );

	ipc::UniqueFd payload {};
	std::string failure {};

	const auto module { m_library.at( call.module_index ) };

	const auto started { std::chrono::steady_clock::now() };

	spdlog::trace(
		"Call {} started: {} on '{}' ({}, {} bytes), depth {}",
		call.call_id,
		toString( call.op ),
		module != nullptr ? module->name() : std::string_view { "<none>" },
		call.mime_id,
		call.file != nullptr ? call.file->size() : 0,
		call.depth );

	if ( module == nullptr )
	{
		failure = std::format( "no module at index {}", call.module_index );
	}
	else if ( ( module->type() & requiredFlag( call.op ) ) == 0 )
	{
		failure = std::format(
			"module {} at index {} does not implement the interface required by operation '{}'",
			module->name(),
			call.module_index,
			toString( call.op ) );
	}
	else
	{
		try
		{
			auto result { invoke( call, module ) };
			if ( result )
			{
				for ( const auto& key : result->first.getMemberNames() ) body[ key ] = result->first[ key ];
				payload = std::move( result->second );
			}
			else
			{
				failure = result.error().empty() ? "module returned an unspecified error" : result.error();
			}
		}
		catch ( const std::exception& e )
		{
			failure = std::format( "module threw: {}", e.what() );
		}
		catch ( ... )
		{
			failure = "module threw a non-standard exception";
		}
	}

	body[ ipc::field::OK ] = failure.empty();
	if ( !failure.empty() ) body[ ipc::field::ERROR ] = failure;

	std::vector< int > fds {};
	if ( failure.empty() && payload ) fds.emplace_back( payload.get() );

	const auto elapsed_ms {
		std::chrono::duration_cast< std::chrono::milliseconds >( std::chrono::steady_clock::now() - started ).count()
	};

	if ( failure.empty() )
		spdlog::trace(
			"Call {} finished: {} on '{}' ({}) in {}ms: {}",
			call.call_id,
			toString( call.op ),
			module != nullptr ? module->name() : std::string_view { "<none>" },
			call.mime_id,
			elapsed_ms,
			describeResult( call.op, body, payload.get() ) );
	else
		spdlog::debug(
			"Call {} failed: {} on '{}' ({}) after {}ms: {}",
			call.call_id,
			toString( call.op ),
			module != nullptr ? module->name() : std::string_view { "<none>" },
			call.mime_id,
			elapsed_ms,
			failure );

	sendResult( body, fds );

	t_scope = CallScope {};
}

void WorkerRunner::workerLoop( const std::stop_token& stop )
{
	while ( !stop.stop_requested() )
	{
		QueuedCall call {};

		{
			std::unique_lock< std::mutex > guard { m_queue_mutex };

			m_queue_ready.wait(
				guard, [ this, &stop ] { return stop.stop_requested() || ( m_ready.load() && !m_queue.empty() ); } );

			// A stop can wake this before startup() finished; running a call then would reach a module
			// that has not been brought up.
			if ( !m_ready.load() || m_queue.empty() ) continue;

			call = std::move( m_queue.front() );
			m_queue.pop_front();
		}

		m_active_calls.fetch_add( 1 );
		const auto module_index { call.module_index };
		const auto module { m_library.at( module_index ) };
		std::unique_lock< std::recursive_mutex > serialised {};
		if ( module != nullptr && !module->threadSafe() )
			serialised = std::unique_lock< std::recursive_mutex > { *m_module_locks[ module_index ] };

		runCall( std::move( call ) );

		m_active_calls.fetch_sub( 1 );
	}
}

void WorkerRunner::sendHeartbeat()
{
	Json::Value body {};
	body[ ipc::field::TYPE ] = ipc::toWire( ipc::MessageType::HEARTBEAT );
	body[ ipc::field::RSS_KB ] = Json::UInt64 { residentSetKb() };
	body[ ipc::field::READY ] = m_ready.load();
	body[ ipc::field::ACTIVE_CALLS ] = Json::UInt64 { m_active_calls.load() };

	if ( const auto sent { send( body ) }; !sent ) spdlog::debug( "Worker heartbeat failed: {}", sent.error() );
}

void WorkerRunner::handleFrame( ipc::Frame&& frame )
{
	const auto type { ipc::fromWire< ipc::MessageType >( frame.body[ ipc::field::TYPE ] ) };

	if ( !type )
	{
		spdlog::warn(
			"Worker received an unknown message: {}", ipc::describeWireValue( frame.body[ ipc::field::TYPE ] ) );
		return;
	}

	switch ( *type )
	{
		case ipc::MessageType::CALL:
			handleCall( std::move( frame ) );
			return;
		case ipc::MessageType::CALLBACK_RESULT:
			handleCallbackResult( std::move( frame ) );
			return;
		case ipc::MessageType::RECLAIM:
			m_library.reclaim();
			return;
		case ipc::MessageType::SHUTDOWN:
			m_stopping.store( true );
			return;
		case ipc::MessageType::MANIFEST:
			[[fallthrough]];
		case ipc::MessageType::HEARTBEAT:
			[[fallthrough]];
		case ipc::MessageType::RESULT:
			[[fallthrough]];
		case ipc::MessageType::RELEASE_GENERATED:
		case ipc::MessageType::CALLBACK:
			spdlog::warn( "Worker received a host-bound message '{}'", toString( *type ) );
			return;
	}
}

std::expected< void, std::string > WorkerRunner::run()
{
	if ( const auto configured { ipc::setNonBlocking( m_socket ) }; !configured )
		return std::unexpected( configured.error() );

	m_wakeup = ipc::UniqueFd { ::eventfd( 0, EFD_CLOEXEC | EFD_NONBLOCK ) };
	if ( !m_wakeup ) return std::unexpected( std::format( "eventfd failed: {}", std::strerror( errno ) ) );

	if ( const auto announced { describe() }; !announced ) return std::unexpected( announced.error() );

	std::jthread starting {
		[ this ]
		{
			m_library.startup();

			{
				const std::lock_guard< std::mutex > guard { m_queue_mutex };
				m_ready.store( true );
			}

			sendHeartbeat();
			m_queue_ready.notify_all();
		}
	};

	for ( std::size_t i = 0; i < m_options.pool_threads; ++i )
		m_pool.emplace_back( [ this ]( const std::stop_token& stop ) { workerLoop( stop ); } );

	auto next_heartbeat { std::chrono::steady_clock::now() + m_options.heartbeat_interval };
	std::string exit_reason {};

	while ( true )
	{
		bool want_write { false };
		{
			const std::lock_guard< std::mutex > guard { m_write_mutex };

			const auto drained { m_writer.drain( m_socket ) };
			if ( !drained )
			{
				exit_reason = drained.error();
				break;
			}
			want_write = !*drained;
		}

		auto frames { m_reader.read( m_socket ) };

		if ( !frames )
		{
			exit_reason = frames.error();
			break;
		}

		for ( auto& frame : *frames ) handleFrame( std::move( frame ) );

		if ( m_reader.atEof() )
		{
			exit_reason = "host closed the channel";
			break;
		}

		if ( m_stopping.load() ) break;

		const auto now { std::chrono::steady_clock::now() };
		if ( now >= next_heartbeat )
		{
			sendHeartbeat();
			next_heartbeat = now + m_options.heartbeat_interval;
		}

		const auto wait {
			std::chrono::duration_cast< std::chrono::milliseconds >( next_heartbeat - std::chrono::steady_clock::now() )
		};

		std::array< pollfd, 2 > waiting {
			{ { .fd = m_socket, .events = static_cast< short >( POLLIN | ( want_write ? POLLOUT : 0 ) ), .revents = 0 },
			  { .fd = m_wakeup.get(), .events = POLLIN, .revents = 0 } }
		};

		const int ready {
			::poll( waiting.data(), waiting.size(), static_cast< int >( std::max( wait.count(), std::int64_t { 0 } ) ) )
		};

		if ( ready < 0 && errno != EINTR )
		{
			exit_reason = std::format( "poll on the host channel failed: {}", std::strerror( errno ) );
			break;
		}

		if ( ( waiting[ 1 ].revents & POLLIN ) != 0 )
		{
			std::uint64_t pending { 0 };
			[[maybe_unused]] const auto ignored { ::read( m_wakeup.get(), &pending, sizeof( pending ) ) };
		}
	}

	m_stopping.store( true );

	failAllCallbacks( "worker is shutting down" );

	for ( auto& thread : m_pool ) thread.request_stop();
	m_queue_ready.notify_all();
	m_pool.clear();

	if ( starting.joinable() ) starting.join();

	m_library.shutdown();

	if ( !m_reader.atEof() )
	{
		if ( const auto flushed { flush() }; !flushed )
			spdlog::warn( "Worker could not flush its outbound queue: {}", flushed.error() );
	}

	if ( !exit_reason.empty() ) spdlog::warn( "Worker exiting: {}", exit_reason );

	return {};
}

} // namespace idhan::runner
