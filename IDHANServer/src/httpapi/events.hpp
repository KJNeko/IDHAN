#pragma once

#include "idhan/http/routing/ReflectedRoutes.hpp"
#include "idhan/http/websocket/WebSocket.hpp"

namespace idhan::db
{
class DBContext;
}

namespace idhan::httpapi
{

// clang-format off
[[= http::WebSocketEndpoint{"/events"}]]
[[= http::Public{}]]
http::HTTPTask<> events( db::DBContext& db, http::WebSocket socket );
// clang-format on

} // namespace idhan::httpapi
