#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "idhan/downloader/bindings/IDHANApi.hpp"

class ParserInstance;

class ParserScript
{
	std::string m_filename;
	std::vector< std::uint8_t > m_bytecode;

	[[nodiscard]] const std::string& filename() const noexcept { return m_filename; }

	[[nodiscard]] std::span< const std::uint8_t > bytecode() const noexcept { return m_bytecode; }

	friend class ParserInstance;

  public:

	ParserScript( std::string file_name, std::string script );

	[[nodiscard]] std::shared_ptr< ParserInstance > createInstance() const;
	[[nodiscard]] std::shared_ptr< ParserInstance > createInstance(
		std::shared_ptr< idhan::js::IDHANJSRuntime > runtime,
		idhan::js::UrlStateLookup lookup ) const;
};

std::shared_ptr< ParserScript > readScript( const std::filesystem::path& path );
