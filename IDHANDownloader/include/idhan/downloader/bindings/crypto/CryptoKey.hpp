#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "CryptoAlgorithm.hpp"
#include "KeyAlgorithm.hpp"
#include "idhan/downloader/bindings/reflect/GetSet.hpp"

namespace idhan::js::crypto
{

class CryptoKey
{
  public:

	[[= Getter( "type" )]] std::string m_type { "secret" };
	[[= Getter( "extractable" )]] bool m_extractable {};
	[[= Getter( "algorithm" )]] std::shared_ptr< KeyAlgorithm > m_algorithm {};
	[[= Getter( "usages" )]] std::vector< std::string > m_usages {};

	CryptoAlgorithm m_kind {};
	std::optional< CryptoAlgorithm > m_hash {};
	std::vector< std::byte > m_material {};
};

} // namespace idhan::js::crypto
