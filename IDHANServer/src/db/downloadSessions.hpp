#pragma once

#include <json/json.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "IDHANTypes.hpp"
#include "idhan/SHA256.hpp"
#include "idhan/downloader/GeneratorInvocation.hpp"
#include "idhan/runtime/Task.hpp"

namespace idhan::db
{

class DBContext;
class DBTransaction;

struct DownloadSessionWork
{
	std::vector< std::string > urls;
	std::vector< downloader::GeneratorInvocation > generators;
};

struct PendingDownloadWork
{
	DownloadSessionID session;
	SessionUrlID id;
	std::string url;
	std::optional< SessionUrlID > parent;
	Json::Value tags;
	std::optional< downloader::GeneratorInvocation > generator {};
	Json::Value url_import {};
	std::optional< SubscriptionID > subscription {};
	bool subscription_synced {};
	std::optional< SessionUrlID > subscription_root {};
};

enum class RetryDownloadWorkError
{
	missing_item,
	not_retryable
};

enum class DownloadRemoval
{
	removed,
	missing,
	busy
};

struct DownloadSessionStatus
{
	DownloadSessionID id;
	std::string name;
	bool is_subscription;
	std::int64_t pending;
	std::int64_t running;
	std::int64_t completed;
	std::int64_t failed;
	std::int64_t canceled;
	std::int64_t skipped;
	std::int64_t unavailable;
	std::int64_t unresolved;
};

struct DownloadSessionRecord
{
	RecordID record_id;
	std::optional< std::int64_t > imported_time;
	std::optional< bool > existing;
};

struct DownloadSessionWorkStatus
{
	SessionUrlID id;
	std::optional< SessionUrlID > parent_id;
	std::string status;
	std::int64_t created_at;
	std::optional< std::int64_t > finished_at;
	std::optional< std::string > error_message;
	std::optional< std::string > unavailable_reason;
	std::optional< std::string > url;
	std::optional< std::string > tags_json;
	std::optional< std::string > generator_json;
	bool error_silenced {};
	std::vector< DownloadSessionRecord > record_ids {};
};

struct DownloadSessionDetails
{
	DownloadSessionStatus session;
	std::optional< std::vector< DownloadSessionWorkStatus > > work;
};

struct DownloadSessionUrl
{
	SessionUrlID id;
	std::string url;
};

struct DownloadSessionError
{
	SessionUrlID id;
	std::optional< std::string > url;
	std::optional< std::string > error_message;
	bool error_silenced {};
};

[[nodiscard]] runtime::Task< bool > setDownloadErrorSilenced(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID item,
	bool silenced );

struct LearnedDownloadHost
{
	std::string parser;
	std::string origin;
	std::string url_class;
};

[[nodiscard]] runtime::Task< std::vector< LearnedDownloadHost > > learnedDownloadHosts( DBContext& db );
[[nodiscard]] runtime::Task<> saveLearnedDownloadHost( DBContext& db, LearnedDownloadHost host );

[[nodiscard]] runtime::Task< DownloadSessionID > createDownloadSession(
	DBContext& db,
	std::optional< std::string > name );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadWork > > createDownloadSessionWithWork(
	DBContext& db,
	DownloadSessionWork work );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadWork > > insertDownloadSessionWork(
	DBTransaction& transaction,
	DownloadSessionID id,
	DownloadSessionWork work );
[[nodiscard]] runtime::Task< bool > lockIdleDownloadSession( DBTransaction& transaction, DownloadSessionID id );
[[nodiscard]] runtime::Task< bool > lockRemovableDownloadSessions(
	DBTransaction& transaction,
	std::vector< DownloadSessionID > sessions );
[[nodiscard]] runtime::Task< bool > renameDownloadSession( DBContext& db, DownloadSessionID id, std::string name );
[[nodiscard]] runtime::Task< DownloadRemoval > deleteDownloadSession( DBContext& db, DownloadSessionID id );
[[nodiscard]] runtime::Task< std::optional< std::vector< PendingDownloadWork > > > addDownloadSessionWork(
	DBContext& db,
	DownloadSessionID id,
	DownloadSessionWork work );
[[nodiscard]] runtime::Task< std::vector< DownloadSessionStatus > > downloadSessionStatus(
	DBContext& db,
	bool show_subs );
[[nodiscard]] runtime::Task< std::vector< DownloadSessionStatus > > downloadSessionStatuses(
	DBContext& db,
	std::vector< DownloadSessionID > ids );
[[nodiscard]] runtime::Task< std::optional< DownloadSessionDetails > > downloadSessionDetails(
	DBContext& db,
	DownloadSessionID id,
	bool show_urls );
[[nodiscard]] runtime::Task< std::optional< std::vector< DownloadSessionUrl > > > downloadSessionUrls(
	DBContext& db,
	DownloadSessionID id );
[[nodiscard]] runtime::Task< std::optional< std::vector< DownloadSessionError > > > downloadSessionErrors(
	DBContext& db,
	DownloadSessionID id );
[[nodiscard]] runtime::Task< std::vector< DownloadSessionWorkStatus > > downloadSessionItems(
	DBContext& db,
	DownloadSessionID session,
	std::optional< std::vector< SessionUrlID > > ids );
[[nodiscard]] runtime::Task< std::optional< DownloadSessionWorkStatus > > downloadSessionItem(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID item );
[[nodiscard]] runtime::Task< std::vector< PendingDownloadWork > > restoreDownloadWork( DBContext& db );
enum class DownloadWorkStart
{
	started,
	resume_metadata,
	skipped,
	unavailable
};

//! A followed row whose URL an earlier row of the session already holds is marked skipped instead of started.
[[nodiscard]] runtime::Task< DownloadWorkStart > startDownloadWork(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID id,
	std::vector< std::string > spellings );

//! When requested, a plain follow returns no work when its URL is already in the session.
[[nodiscard]] runtime::Task< std::optional< PendingDownloadWork > > addFollowedDownloadUrl(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID parent,
	std::string url,
	Json::Value tags,
	Json::Value url_import,
	bool discard_seen_url = false );

struct FollowedUrlImport
{
	SessionUrlID id;
	std::string status;
	std::optional< std::string > error_message;
};

[[nodiscard]] runtime::Task< std::optional< FollowedUrlImport > > followedUrlImport(
	DBContext& db,
	SessionUrlID parent,
	std::string url,
	const Json::Value& url_import );
[[nodiscard]] runtime::Task< std::expected< PendingDownloadWork, RetryDownloadWorkError > > retryDownloadWork(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID id );
[[nodiscard]] runtime::Task< std::optional< std::vector< PendingDownloadWork > > > retryFailedDownloadWork(
	DBContext& db,
	DownloadSessionID session );

struct ImportMetadata
{
	std::int64_t id;
	RecordID record;
	Json::Value metadata;
	std::string source_url;
	std::optional< std::int64_t > posted_us;
	std::optional< std::int64_t > source_us;
};

struct SavedImport
{
	std::int64_t id;
	bool linked;
};

[[nodiscard]] runtime::Task< SavedImport > addDownloadSessionRecord(
	DBContext& db,
	SessionUrlID item,
	const ImportMetadata& data,
	bool existing );
[[nodiscard]] runtime::Task< std::vector< ImportMetadata > > pendingImportMetadata( DBContext& db, SessionUrlID item );
[[nodiscard]] runtime::Task<> completeImportMetadata( DBContext& db, std::int64_t id );
[[nodiscard]] runtime::Task< std::optional< RecordID > > findDownloadSessionRecordByHash(
	DBContext& db,
	SessionUrlID item,
	const SHA256& hash );
[[nodiscard]] runtime::Task< bool > downloadSessionHasLinkedUrl(
	DBContext& db,
	SessionUrlID item,
	std::vector< std::string > spellings );
[[nodiscard]] runtime::Task< bool > downloadSessionSeenUrl(
	DBContext& db,
	SessionUrlID item,
	std::vector< std::string > spellings );

enum class DownloadWorkOutcome
{
	completed,
	skipped,
	skipped_unparsable,
	unavailable
};

[[nodiscard]] std::string_view downloadWorkStatus( DownloadWorkOutcome outcome );

struct FinishedDownloadWork
{
	std::optional< std::string > error;
};

[[nodiscard]] runtime::Task< std::optional< FinishedDownloadWork > > finishDownloadWork(
	DBContext& db,
	DownloadSessionID session,
	SessionUrlID id,
	std::optional< std::string > error,
	std::optional< std::string > canonical_url,
	DownloadWorkOutcome outcome,
	bool dead_subscription,
	std::optional< std::string > unavailable_reason );
[[nodiscard]] runtime::Task<> requeueDownloadWork( DBContext& db, DownloadSessionID session, SessionUrlID id );

} // namespace idhan::db
