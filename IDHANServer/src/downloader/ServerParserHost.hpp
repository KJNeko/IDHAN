#pragma once

#include <json/json.h>

#include <functional>
#include <memory>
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

using ServerParserFollow = std::function< runtime::Task<>( std::string, Json::Value ) >;
using ServerParserImport =
	std::function< runtime::Task< std::shared_ptr< QueuedImport > >( std::string, Json::Value, Json::Value ) >;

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
	ProgressObserver progress );

} // namespace idhan::downloader
