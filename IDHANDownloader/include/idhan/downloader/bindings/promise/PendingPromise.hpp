#pragma once

#include <memory>
#include <optional>

#include "idhan/downloader/handles/JSFunc.hpp"

namespace idhan::js
{

class IDHANJSRuntime;

class PendingPromise
{
	std::optional< JSFunc > m_resolve;
	std::optional< JSFunc > m_reject;

	std::expected< void, JSException > settle( const JSFunc& function, const JSValueHandle& argument );

	PendingPromise( JSFunc resolve, JSFunc reject );

  public:

	[[nodiscard]] static std::expected< PendingPromise, JSException > create(
		JSValueHandle resolve,
		JSValueHandle reject );

	[[nodiscard]] std::weak_ptr< IDHANJSRuntime > runtime() const;

	[[nodiscard]] std::expected< void, JSException > resolve( JSValueHandle value );
	[[nodiscard]] std::expected< void, JSException > reject( JSException reason );
};

} // namespace idhan::js
