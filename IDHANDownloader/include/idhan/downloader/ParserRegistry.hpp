#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bindings/fetch/HostLanes.hpp"
#include "manifest/ParserManifest.hpp"
#include "manifest/URLClass.hpp"

class ParserScript;
struct RegisteredParser;

class ParserInfo
{
  public:

	std::shared_ptr< const RegisteredParser > registered;
	URLMatch match;
};

struct RegisteredParser
{
	std::string id;
	std::shared_ptr< ParserScript > script;
	bool supports_discovery {};
	ParserManifest manifest;
};

struct GeneratorInfo
{
	std::string parser;
	std::string generator;
	std::vector< Parameter > parameters;
	std::vector< std::string > sites;
};

[[nodiscard]] std::string generatorKey( std::string_view parser, std::string_view generator );

class ParserRegistry
{
	struct GeneratorIndex
	{
		std::size_t parser;
		std::size_t handler;
	};

	std::vector< std::shared_ptr< const RegisteredParser > > m_parsers {};
	std::map< std::string, GeneratorIndex, std::less<> > m_generators {};
	std::vector< URLClass > m_url_classes {};
	std::map< std::string, std::set< std::string > > m_learned_hosts;
	mutable std::mutex m_url_mutex;

	void addParser( RegisteredParser parser );
	void addUrlClass( URLClass url_class );
	[[nodiscard]] std::vector< URLClass >::iterator findUrlClass( std::string_view id );

  public:

	ParserRegistry() = default;
	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::shared_ptr< const RegisteredParser > findParser( std::string_view id ) const;
	[[nodiscard]] std::shared_ptr< const RegisteredParser > requireParser( std::string_view id ) const;

	[[nodiscard]] std::vector< GeneratorInfo > generators() const;
	[[nodiscard]] std::pair< const RegisteredParser&, const ParserHandler& > requireGenerator( std::string_view key )
		const;
	[[nodiscard]] std::vector< std::string > sitesFor( std::string_view parser, std::string_view generator ) const;

	[[nodiscard]] std::optional< idhan::network::HostLanes > learnHost(
		std::string_view parser,
		const ada::url_aggregator& origin,
		std::string_view url_class );
	[[nodiscard]] std::vector< std::shared_ptr< const RegisteredParser > > discoveryParsers() const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& url );
	std::optional< ParserInfo > tryParseUrl( const ada::url_aggregator& url );
	std::optional< URLMatch > matchClass( const ada::url_aggregator& url, std::string_view class_id );
	[[nodiscard]] idhan::downloader::URLIdentity identify( const ada::url_aggregator& url );
};
