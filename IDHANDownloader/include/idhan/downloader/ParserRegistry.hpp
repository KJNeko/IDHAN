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
	struct Entry
	{
		std::shared_ptr< ParserScript > script;
		bool supports_discovery {};
		std::vector< URLClass > url_classes {};
	};

	std::vector< Entry > m_parsers {};

  public:

	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > scripts() const;
	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > discoveryScripts() const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& url );
	std::optional< ParserInfo > tryParseUrl(
		const ada::url_aggregator& url,
		std::string_view selected_parser = {},
		std::string_view selected_class = {},
		bool discovered = false );
};
