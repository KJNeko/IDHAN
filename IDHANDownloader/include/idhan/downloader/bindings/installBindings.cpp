
#include "installBindings.hpp"

#include <spdlog/spdlog.h>

#include "fetch/fetch.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "misc/Headers.hpp"
#include "reflect/install.hpp"
#include "url/URL.hpp"
#include "url/URLSearchParamsBindings.hpp"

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
