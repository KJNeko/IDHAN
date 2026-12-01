#pragma once

#include <folly/coro/Task.h>

#include <string>

#include "IDHANTypes.hpp"

namespace idhan::downloader
{

struct ImportOutcome;
struct SessionEntry;

class SessionPersistence
{
  public:

	virtual ~SessionPersistence() = default;
	[[nodiscard]] virtual folly::coro::Task< DownloadSessionUrlID > enqueue( const SessionEntry& entry ) = 0;
	[[nodiscard]] virtual folly::coro::Task< bool > claim( DownloadSessionUrlID id ) = 0;
	virtual folly::coro::Task<> finish( DownloadSessionUrlID id, std::string status, std::string error ) = 0;
	virtual folly::coro::Task<> selectParser(
		DownloadSessionUrlID id, std::string parser, std::string url_class, std::string origin ) = 0;
	virtual folly::coro::Task<> recordImport( DownloadSessionUrlID id, const ImportOutcome& outcome ) = 0;
};

}
