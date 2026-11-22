#pragma once

#include <folly/coro/Task.h>

#include <cstddef>
#include <vector>

namespace idhan::js::fetch
{

class ByteStreamSource
{
  public:

	virtual ~ByteStreamSource() = default;
	virtual folly::coro::Task< std::vector< std::byte > > read() = 0;

	virtual void cancel() {}
};

} // namespace idhan::js::fetch
