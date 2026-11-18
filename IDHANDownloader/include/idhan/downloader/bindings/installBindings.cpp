
#include "installBindings.hpp"

#include <spdlog/spdlog.h>

#include "Headers.hpp"
#include "URL.hpp"
#include "URLSearchParamsBindings.hpp"
#include "ada/url_aggregator.h"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "reflect/base.hpp"

namespace idhan::js
{

std::shared_ptr< IDHANJSRuntime > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	installBindingsFor< Headers >( ctx );

	// ada bindings
	installBindingsFor< URL >( ctx );
	installURLSearchParamsBindings( ctx );

	return ctx;
}

} // namespace idhan::js
