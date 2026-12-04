#pragma once

#include <expected>
#include <memory>
#include <optional>

#include "NetworkContext.hpp"
#include "idhan/downloader/handles/JSException.hpp"

namespace idhan::js
{
class IDHANJSRuntime;
}

namespace idhan::js::fetch
{

std::expected< void, JSException > installBindings( std::shared_ptr< IDHANJSRuntime > ctx );

std::expected< network::NetworkContext::Request, JSException > fetchRequest(
	const JSValueHandle& input,
	const std::optional< JSValueHandle >& init );

std::expected< void, JSException > appendHeaders(
	network::NetworkContext::Request& request,
	const JSValueHandle& headers );

JSValueHandle startFetch( const std::shared_ptr< JSContext >& context, network::NetworkContext::Request request );

} // namespace idhan::js::fetch
