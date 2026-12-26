#pragma once

#include <folly/coro/Task.h>
#include <json/json.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/downloader/BrowserCookies.hpp"
#include "idhan/downloader/ProgressObserver.hpp"
#include "idhan/downloader/bindings/IDHANApi.hpp"

namespace idhan::js
{
class Blob;
}

namespace idhan::downloader
{

struct ParserImport
{
	std::shared_ptr< const js::Blob > blob;
	std::string filename;
	Json::Value metadata;
	std::string source_url {};
	std::optional< std::chrono::system_clock::time_point > posted_at {};
	std::optional< std::chrono::system_clock::time_point > remote_mtime {};

	[[nodiscard]] std::optional< std::chrono::system_clock::time_point > sourceTime() const
	{
		const bool post_is_older { posted_at && ( !remote_mtime || *posted_at < *remote_mtime ) };
		return post_is_older ? posted_at : remote_mtime;
	}
};

struct ImportOutcome
{
	bool existing {};
	std::optional< RecordID > record_id {};
	std::string metadata_error {};
};

struct UrlImport;
class QueuedImport;

class ParserHost : public BrowserCookieStore
{
  public:

	ParserHost() = default;
	ParserHost( const ParserHost& ) = delete;
	ParserHost& operator=( const ParserHost& ) = delete;
	virtual ~ParserHost() = default;

	[[nodiscard]] virtual folly::coro::Task< Json::Value > secrets( std::string hostname ) = 0;
	[[nodiscard]] virtual std::optional< std::string > loadValue(
		const std::string& parser,
		const std::string& key ) = 0;
	virtual void storeValue(
		const std::string& parser,
		const std::string& key,
		std::string json,
		std::chrono::seconds lifetime ) = 0;
	virtual bool eraseValue( const std::string& parser, const std::string& key ) = 0;
	[[nodiscard]] virtual folly::coro::Task<> follow( std::string url, Json::Value tags ) = 0;
	[[nodiscard]] virtual folly::coro::Task<> learnHost(
		std::string parser,
		std::string origin,
		std::string url_class ) = 0;
	[[nodiscard]] virtual Json::Value options( std::string_view parser ) = 0;
	[[nodiscard]] virtual folly::coro::Task< js::UrlLookupState > lookupUrl( std::string url ) = 0;

	[[nodiscard]] virtual bool isSubscription() const { return false; }

	//! Start of the previous successful subscription run in Unix seconds.
	[[nodiscard]] virtual folly::coro::Task< std::optional< std::int64_t > > subscriptionLastRun()
	{
		co_return std::nullopt;
	}

	[[nodiscard]] virtual ProgressObserver progressObserver() const { return {}; }

	[[nodiscard]] virtual folly::coro::Task< std::vector< BrowserCookie > > browserCookies( std::string )
	{
		co_return std::vector< BrowserCookie > {};
	}

	[[nodiscard]] folly::coro::Task<> storeBrowserCookies( std::vector< BrowserCookieUpdate > ) override { co_return; }

	[[nodiscard]] virtual folly::coro::Task< bool > seenUrl( std::string ) { co_return false; }

	//! The subscription value methods are only called when this is true.
	[[nodiscard]] virtual bool hasSubscriptionValues() const { return false; }

	[[nodiscard]] virtual folly::coro::Task< std::optional< std::string > > loadSubscriptionValue( std::string )
	{
		co_return std::nullopt;
	}

	[[nodiscard]] virtual folly::coro::Task<> storeSubscriptionValue(
		std::string,
		std::string,
		std::optional< std::chrono::seconds > )
	{
		co_return;
	}

	[[nodiscard]] virtual folly::coro::Task< bool > eraseSubscriptionValue( std::string ) { co_return false; }

	//! Null when the host does not queue imports and the session must download the file itself.
	[[nodiscard]] virtual folly::coro::Task< std::shared_ptr< QueuedImport > > queueUrlImport( const UrlImport& )
	{
		co_return nullptr;
	}

	[[nodiscard]] virtual folly::coro::Task< bool > reuseUrlImport(
		const std::string&,
		const Json::Value&,
		std::optional< std::chrono::system_clock::time_point > )
	{
		co_return false;
	}

	[[nodiscard]] virtual folly::coro::Task< ImportOutcome > importFile( ParserImport file ) = 0;
};

} // namespace idhan::downloader
