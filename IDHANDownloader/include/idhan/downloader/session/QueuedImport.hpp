#pragma once

#include <folly/coro/Baton.h>
#include <folly/coro/Task.h>

#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "idhan/downloader/bindings/reflect/Method.hpp"
#include "quickjs.h"

namespace idhan::downloader
{

enum class ImportState
{
	completed,
	failed,
	skipped,
	canceled
};

struct ImportStatus
{
	ImportState state;
	std::optional< std::string > error {};
};

JSValue convertFromNative( JSContext* ctx, ImportStatus&& status );

class QueuedImport
{
	std::mutex m_mutex {};
	std::optional< ImportStatus > m_status {};
	folly::coro::Baton m_settled {};

  public:

	[[nodiscard]] static std::shared_ptr< QueuedImport > settled( ImportStatus status );

	//! Only the first status is kept.
	void settle( ImportStatus status );

	[[= js::Method( "status" )]] folly::coro::Task< ImportStatus > status();
};

} // namespace idhan::downloader
