
#include "installBindings.hpp"

#include <spdlog/spdlog.h>

#include "Headers.hpp"
#include "URL.hpp"
#include "URLSearchParamsBindings.hpp"
#include "ada/url_aggregator.h"
#include "fetch/fetch.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "reflect/install.hpp"

namespace idhan::js
{

std::shared_ptr< IDHANJSRuntime > installBindings( std::shared_ptr< IDHANJSRuntime > ctx )
{
	installClassBindings< Headers >( ctx );

	// ada bindings
	installClassBindings< URL >( ctx );
	installURLSearchParamsBindings( ctx );
	fetch::installBindings( ctx );

	return ctx;
}

} // namespace idhan::js
