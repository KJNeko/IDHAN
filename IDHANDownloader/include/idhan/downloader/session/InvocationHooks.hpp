#pragma once

#include <json/json.h>

#include <functional>
#include <memory>
#include <string>

namespace idhan::downloader
{

class FollowState;

struct InvocationHooks
{
	std::function< std::shared_ptr< FollowState >( std::string, Json::Value ) > enqueue;
	std::shared_ptr< FollowState > completion;
	Json::Value tags;
};

} // namespace idhan::downloader
