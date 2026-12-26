#pragma once

#include <folly/coro/Task.h>

#include <expected>
#include <functional>
#include <memory>
#include <string>

#include "idhan/downloader/handles/JSException.hpp"
#include "quickjs.h"

namespace idhan::js
{

enum class UrlKind
{
	unknown,
	direct,
	post
};

struct UrlLookupState
{
	UrlKind type { UrlKind::unknown };
	bool seen {};
	bool imported {};
	bool previously_imported {};
};

JSValue convertFromNative( JSContext* ctx, UrlLookupState&& state );

using UrlStateLookup = std::function< folly::coro::Task< UrlLookupState >( std::string ) >;

std::expected< void, JSException > installIDHANApi(
	const std::shared_ptr< IDHANJSRuntime >& runtime,
	UrlStateLookup lookup );

} // namespace idhan::js
