#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bindings/fetch/HostLanes.hpp"
#include "manifest/URLClass.hpp"

class ParserScript;

class ParserInfo
{
  public:

	std::shared_ptr< ParserScript > script;
	URLMatch match;
};

struct RegisteredParser
{
	std::string id;
	std::shared_ptr< ParserScript > script;
	bool supports_discovery {};
};

class ParserRegistry
{
	std::vector< RegisteredParser > m_parsers {};
	std::vector< URLClass > m_url_classes {};
	std::set< std::pair< std::string, std::string > > m_learned_hosts;

	[[nodiscard]] std::optional< RegisteredParser > findParser( std::string_view id ) const;
	void addParser( RegisteredParser parser );
	void addUrlClass( URLClass url_class );

  public:

	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::optional< idhan::network::HostLanes > learnHost(
		std::string_view parser,
		const ada::url_aggregator& origin,
		std::string_view url_class );
	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > discoveryScripts() const;
	[[nodiscard]] std::vector< URLClass > urlClassesFor( const ParserScript& script ) const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& url );
	std::optional< ParserInfo > tryParseUrl( const ada::url_aggregator& url );
};
