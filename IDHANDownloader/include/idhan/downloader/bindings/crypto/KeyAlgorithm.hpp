#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/reflect/GetSet.hpp"

namespace idhan::js::crypto
{

class KeyAlgorithm
{
  public:

	[[= Getter( "name" )]] std::string m_name {};
	[[= Getter( "length" )]] std::optional< std::uint32_t > m_length {};
	[[= Getter( "hash" )]] std::shared_ptr< KeyAlgorithm > m_hash {};
};

} // namespace idhan::js::crypto
