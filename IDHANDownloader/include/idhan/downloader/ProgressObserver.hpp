#pragma once

#include <json/json.h>

#include <functional>
#include <string_view>
#include <utility>

namespace idhan::downloader
{

using ProgressObserver = std::function< void( std::string_view, Json::Value ) >;

inline void notifyProgress(
	const ProgressObserver& observer,
	const std::string_view event,
	Json::Value payload = {} ) noexcept
{
	if ( !observer ) return;

	try
	{
		observer( event, std::move( payload ) );
	}
	catch ( ... )
	{
		// Progress delivery must not interrupt a parser or transfer.
	}
}

} // namespace idhan::downloader
