#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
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
	struct Entry
	{
		std::shared_ptr< ParserScript > script;
		bool supports_discovery {};
		std::vector< URLClass > url_classes {};
	};

	std::vector< Entry > m_parsers {};

  public:

	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > discoveryScripts() const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& url );
	std::optional< ParserInfo > tryParseUrl( const ada::url_aggregator& url );
};
