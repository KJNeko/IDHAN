#pragma once

#include "Blob.hpp"

namespace idhan::js
{

class File final : public Blob
{
  public:

	File( FileIOUring file, std::string name, std::string type, std::int64_t last_modified );

	[[= Getter( "name" )]] const std::string& name() const noexcept { return m_name; }

	[[= Getter( "lastModified" )]] std::int64_t lastModified() const noexcept { return m_last_modified; }

  private:

	std::string m_name;
	std::int64_t m_last_modified;
};

} // namespace idhan::js
