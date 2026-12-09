#pragma once
#include <proxygen/lib/http/HTTPMethod.h>

#include <functional>
#include <string>
#include <vector>

#include "idhan/http/request/ParameterRules.hpp"
#include "idhan/http/request/RequestContext.hpp"
#include "idhan/http/response/Response.hpp"
#include "idhan/http/websocket/WebSocket.hpp"

namespace idhan::http
{

using RequestValidation =
	std::function< HTTPTask< std::optional< Response > >( const proxygen::HTTPMessage&, const RequestParameters& ) >;

struct PathParameter
{
	std::string name;
	std::function< std::expected< void, ParseError >( std::string_view ) > validate;
};

struct RouteMetadata
{
	proxygen::HTTPMethod method;
	std::string path;
	std::vector< PathParameter > path_parameters;
	std::vector< RequestValidation > before_body;
	std::optional< ParameterRules > parameters {};
};

using WebSocketHandler = std::function< HTTPTask<>( RequestContext, WebSocket ) >;

struct RouteDefinition
{
	RouteMetadata metadata;
	std::function< HTTPTask< Response >( RequestContext ) > invoke;
	WebSocketHandler accept {};
};

} // namespace idhan::http
