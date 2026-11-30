#pragma once

#include <folly/coro/Task.h>
#include <json/json.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "IDHANTypes.hpp"
#include "idhan/downloader/bindings/IDHANApi.hpp"

namespace idhan::js::fetch
{
class ReadableStream;
}

namespace idhan::downloader
{

struct ParserImport
{
	std::shared_ptr< js::fetch::ReadableStream > stream;
	std::string filename;
	Json::Value metadata;
};

struct ImportOutcome
{
	bool existing {};
	std::optional< RecordID > record_id {};
};

class ParserHost
{
  public:

	ParserHost() = default;
	ParserHost( const ParserHost& ) = delete;
	ParserHost& operator=( const ParserHost& ) = delete;
	virtual ~ParserHost() = default;

	[[nodiscard]] virtual std::string userAgent() const = 0;
	[[nodiscard]] virtual Json::Value secrets( std::string_view hostname ) = 0;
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
	[[nodiscard]] virtual folly::coro::Task< ImportOutcome > importFile( ParserImport file ) = 0;
};

} // namespace idhan::downloader
