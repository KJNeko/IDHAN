#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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

class ParserRegistry
{
	struct Parser
	{
		std::string id;
		std::shared_ptr< ParserScript > script;
		bool supports_discovery {};
	};

	std::vector< Parser > m_parsers {};
	std::vector< URLClass > m_url_classes {};

	[[nodiscard]] std::optional< Parser > findParser( std::string_view id ) const;
	void addParser( Parser parser );
	void addUrlClass( URLClass url_class );

  public:

	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > discoveryScripts() const;
	[[nodiscard]] std::vector< URLClass > urlClassesFor( const ParserScript& script ) const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& url );
	std::optional< ParserInfo > tryParseUrl( const ada::url_aggregator& url );
};
