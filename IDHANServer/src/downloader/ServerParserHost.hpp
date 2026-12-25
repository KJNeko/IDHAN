#pragma once

#include <json/json.h>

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
	bool is_subscription,
	//! False in a subscription's own session, whose creators are usually subscribed already.
	bool recommends_subscriptions,
	//! The subscription that owns the session, whose stored values the parser may use.
	std::optional< SubscriptionID > subscription,
	ServerParserRecordLinked record_linked,
	ProgressObserver progress,
	std::shared_ptr< const ParserAuthorization > authorization );

} // namespace idhan::downloader
