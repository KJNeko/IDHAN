#pragma once

#include <memory>

#include "idhan/downloader/handles/JSReturn.hpp"

namespace idhan::js
{

class IDHANJSRuntime;

class PendingPromise
{
	JSReturn m_resolve;
	JSReturn m_reject;

	void settle( const JSReturn& function, JSReturn& argument );

  public:

	PendingPromise( JSReturn resolve, JSReturn reject ) noexcept;

	[[nodiscard]] std::weak_ptr< IDHANJSRuntime > runtime() const;

	void resolve( JSReturn value );
	void reject( JSReturn reason );
};

} // namespace idhan::js
