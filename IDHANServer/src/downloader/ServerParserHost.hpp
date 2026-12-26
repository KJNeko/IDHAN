#pragma once

#include <json/json.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "IDHANTypes.hpp"
#include "idhan/downloader/ProgressObserver.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::downloader
{

class ParserHost;
class QueuedImport;
struct ServerParserValues;

struct PreviouslyDeletedFile final : std::runtime_error
{
	PreviouslyDeletedFile() : std::runtime_error( "Downloaded file was previously deleted" ) {}
};

using ServerParserRecordLinked = std::function< runtime::Task<>( SubscriptionID ) >;
using ServerParserFollow = std::function< runtime::Task<>( std::string, Json::Value ) >;
using ServerParserImport =
	std::function< runtime::Task< std::shared_ptr< QueuedImport > >( std::string, Json::Value, Json::Value ) >;

struct ParserSubscriptionRun
{
	bool incremental;
	std::optional< std::int64_t > last_run;
};

struct ParserAuthorization
{
	std::string parser;
	std::string hostname;
	std::string access_token;
	bool enabled;
};

[[nodiscard]] runtime::Task<> resumeImportMetadata( db::DBContext& db, SessionUrlID item );
[[nodiscard]] std::shared_ptr< ServerParserValues > createServerParserValues();
[[nodiscard]] std::shared_ptr< ParserHost > createServerParserHost(
	db::DBContext& db,
	std::shared_ptr< ServerParserValues > values,
	DownloadSessionID session,
	SessionUrlID item,
	ServerParserFollow follow,
	ServerParserImport queue_import,
	Json::Value inherited_tags,
	std::optional< ParserSubscriptionRun > run,
	//! The subscription that owns the session, including during initial and forced syncs.
	std::optional< SubscriptionID > subscription,
	ServerParserRecordLinked record_linked,
	ProgressObserver progress,
	std::shared_ptr< const ParserAuthorization > authorization );

} // namespace idhan::downloader
