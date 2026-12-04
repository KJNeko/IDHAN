#pragma once

#include <json/json.h>

#include <memory>

#include "idhan/downloader/handles/JSValueHandle.hpp"

namespace idhan::downloader
{

[[nodiscard]] Json::Value jsonFromJS( const js::JSValueHandle& value );

[[nodiscard]] js::JSValueHandle jsonToJS( const std::shared_ptr< JSContext >& context, const Json::Value& value );

} // namespace idhan::downloader
