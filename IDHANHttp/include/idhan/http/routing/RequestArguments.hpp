#pragma once

#include <tuple>

#include "idhan/http/request/RequestContext.hpp"

namespace idhan::http
{

template < typename T >
struct Query
{
	T value {};
};

template < typename T >
struct JsonBody
{
	T value {};
};

enum class RequestArgumentSource
{
	injected,
	query,
	jsonBody
};

template < typename T >
struct RequestArgumentTraits
{
	static constexpr auto source { RequestArgumentSource::injected };
};

template < typename T >
struct RequestArgumentTraits< Query< T > >
{
	using Value = T;
	static constexpr auto source { RequestArgumentSource::query };
};

template < typename T >
struct RequestArgumentTraits< JsonBody< T > >
{
	using Value = T;
	static constexpr auto source { RequestArgumentSource::jsonBody };
};

template < typename T >
struct HandlerArguments;

template < typename R, typename... Args >
struct HandlerArguments< R ( * )( Args... ) >
{
	using Tuple = std::tuple< Args... >;
};

} // namespace idhan::http
