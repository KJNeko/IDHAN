#include "ServerParserHost.hpp"

#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "idhan/downloader/session/ParserHost.hpp"

namespace idhan::downloader
{

class ServerParserHost final : public ParserHost
{
	using Clock = std::chrono::steady_clock;

	struct Entry
	{
		std::string value;
		Clock::time_point expires;
		std::chrono::seconds lifetime;
	};

	std::mutex m_mutex;
	std::map< std::pair< std::string, std::string >, Entry > m_values;

  public:

	std::string userAgent() const override { return "IDHANDownloader"; }

	Json::Value secrets( std::string_view ) override { return Json::Value { Json::objectValue }; }

	Json::Value options( std::string_view ) override { return Json::Value { Json::objectValue }; }

	std::optional< std::string > loadValue( const std::string& parser, const std::string& key ) override
	{
		const auto now { Clock::now() };
		const std::lock_guard lock { m_mutex };
		const auto found { m_values.find( { parser, key } ) };
		if ( found == m_values.end() ) return std::nullopt;

		auto& entry { found->second };
		if ( entry.expires <= now )
		{
			m_values.erase( found );
			return std::nullopt;
		}

		entry.expires = now + entry.lifetime;
		return entry.value;
	}

	void storeValue(
		const std::string& parser,
		const std::string& key,
		std::string value,
		const std::chrono::seconds lifetime ) override
	{
		const std::lock_guard lock { m_mutex };
		m_values.insert_or_assign( { parser, key }, Entry { std::move( value ), Clock::now() + lifetime, lifetime } );
	}

	bool eraseValue( const std::string& parser, const std::string& key ) override
	{
		const std::lock_guard lock { m_mutex };
		return m_values.erase( { parser, key } ) != 0;
	}

	folly::coro::Task<> follow( std::string, Json::Value ) override
	{
		throw std::logic_error { "A download session is required to follow a URL" };
		co_return;
	}

	folly::coro::Task<> learnHost( std::string, std::string, std::string ) override { co_return; }

	folly::coro::Task< js::UrlLookupState > lookupUrl( std::string ) override { co_return js::UrlLookupState {}; }

	folly::coro::Task< ImportOutcome > importFile( ParserImport ) override
	{
		throw std::runtime_error { "Downloader database imports are unavailable" };
		co_return ImportOutcome {};
	}
};

std::shared_ptr< ParserHost > createServerParserHost()
{
	return std::make_shared< ServerParserHost >();
}

} // namespace idhan::downloader
