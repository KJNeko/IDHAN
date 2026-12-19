#pragma once

#include <folly/Executor.h>

#include <thread>

namespace idhan::db
{
class DBContext;
}

namespace idhan::maintenance
{
std::jthread startTagMaintenance( db::DBContext& db, folly::Executor::KeepAlive<> executor );
}
