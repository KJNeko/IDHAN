#pragma once

#include <ada.h>
#include <utility>

namespace idhan::js
{

// Shared by a URL and its live searchParams object, which may outlive the URL wrapper.
struct URLState
{
	ada::url_aggregator url;
	ada::url_search_params params;

	explicit URLState( ada::url_aggregator parsed ) : url( std::move( parsed ) ), params( url.get_search() ) {}

	void resetParams() { params = ada::url_search_params { url.get_search() }; }
};

} // namespace idhan::js
