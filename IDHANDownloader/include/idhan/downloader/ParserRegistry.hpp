#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bindings/fetch/HostLanes.hpp"
#include "manifest/ParserManifest.hpp"

class ParserScript;

class ParserInfo
{
  public:

	std::shared_ptr< ParserScript > script;
	URLMatch match;
};

/** @brief Manages parser compilation and keeps track of file changes
 **/
class ParserRegistry
{
	struct Entry
	{
		std::shared_ptr< ParserScript > script;
		std::optional< ParserManifest > manifest {};
		std::vector< URLClass > url_classes {};
	};

	std::filesystem::path m_dir;
	std::vector< Entry > m_parsers {};

  public:

	explicit ParserRegistry( std::filesystem::path search_dir );

	[[nodiscard]] std::vector< std::shared_ptr< ParserScript > > discoveryScripts() const;
	[[nodiscard]] idhan::network::HostLanes hostLanes() const;
	std::optional< ParserInfo > tryParseUrl( const std::string& test_url );
};
