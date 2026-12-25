#pragma once

#include <QCommandLineParser>
#include <QFuture>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkReply>
#include <QSettings>
#include <QUrlQuery>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <queue>
#include <string>

#include "IDHANTypes.hpp"
#include "Network.hpp"
#include "idhan/IDHANClientExport.hpp"
#include "logging/logger.hpp"

namespace spdlog
{
class logger;
}

namespace idhan
{
class SHA256;

struct StoredFileHistory
{
	std::string sha256;
	std::int64_t import_time;
	std::int64_t size;
};

struct DeletedFileHistory
{
	std::string sha256;
	std::optional< std::int64_t > import_time;
	std::int64_t delete_time;
	std::int64_t size;
};

struct VersionInfo
{
	struct ServerVersion
	{
		std::size_t major;
		std::size_t minor;
		std::size_t patch;
		std::string str;
	} server;

	struct ApiVersion
	{
		std::size_t major;
		std::size_t minor;
		std::size_t patch;
		std::string str;
	} api;

	QString branch;
	QString build_type;
	QString commit;
};

using IDHANResponseHandler = std::function< void( QNetworkReply* ) >;
using IDHANErrorHandler = std::function< void( QNetworkReply*, QNetworkReply::NetworkError, std::string server_msg ) >;

class IDHAN_CLIENT_EXPORT IDHANClient
{
	std::shared_ptr< spdlog::logger > m_logger { nullptr };
	static IDHANClient* m_instance;
	QUrl m_url_template {};

	Network network;

	using UrlVariant = std::variant< QString, QUrl >;

	QString m_key {};

  public:

	[[nodiscard]] std::shared_ptr< spdlog::logger > getLogger() const { return m_logger; }

	void setUrlInfo( QUrl& url );

	static IDHANClient& instance();

	QUrl getBaseUrl() const { return m_url_template; }

	void addKeyHeader( QNetworkRequest& request );

	Q_DISABLE_COPY_MOVE( IDHANClient )

	IDHANClient() = delete;

	IDHANClient(
		QCoreApplication& app,
		const QString& client_name,
		const QString& hostname,
		qint16 port,
		const QString& key,
		bool use_tls = false );

	~IDHANClient();

	void setAPIKey( const QString& key );

	void openConnection( const QString& hostname, qint16 port, QString key, bool use_tls = false );

	QFuture< std::vector< RecordID > > createRecords( const std::vector< std::array< std::byte, 32 > >& hashes );

	QFuture< std::vector< RecordID > > createRecords( const std::vector< std::string >& hashes );

	//! One ID per hash in input order. Zero means no file on disk.
	QFuture< std::vector< RecordID > > storedRecords( const std::vector< std::string >& hashes );

	//! Return zero for missing IDs, preserving input order.
	QFuture< std::vector< RecordID > > lookupRecords( const std::vector< std::string >& hashes );

	QFuture< RecordID > getRandomActiveRecord();

	QFuture< std::int64_t > setImportTimes( const std::vector< std::pair< std::string, std::int64_t > >& import_times );

	QFuture< std::int64_t > importStoredHistory( const std::vector< StoredFileHistory >& files );

	QFuture< std::int64_t > importDeletedHistory( const std::vector< DeletedFileHistory >& files );

	QFuture< VersionInfo > queryVersion();

	QFuture< std::vector< TagID > > createTags( const std::vector< std::string >& tags );

	QFuture< std::vector< TagID > > createTags( const std::vector< std::pair< std::string, std::string > >& tags );

	//! Return zero for missing IDs, preserving input order.
	QFuture< std::vector< TagID > > lookupTags( const std::vector< std::pair< std::string, std::string > >& tags );

	QFuture< TagID > createTag( const std::string& namespace_text, const std::string& subtag_text );

	QFuture< TagID > createTag( const std::string& tag_text );

	QFuture< std::vector< TagID > > getRecordTags( RecordID record_id, TagDomainID tag_domain_id );

	QFuture< std::vector< TagID > > getActiveRecordTags( RecordID record_id, TagDomainID tag_domain_id );

	QFuture< std::vector< std::string > > getTagText( const std::vector< TagID >& tag_ids );

	QFuture< std::string > getTagText( TagID tag_id );

	QFuture< std::vector< std::pair< TagID, std::string > > > autocompleteTag( const QString& text );

	QFuture< std::vector< std::pair< TagID, std::string > > > autocompleteTag(
		const QString& text,
		const std::vector< TagDomainID >& domains,
		const QString& display_type = QStringLiteral( "display" ),
		bool include_unused = true );

	QFuture< void > addTags(
		RecordID record_id,
		TagDomainID tag_domain_id,
		std::vector< std::pair< std::string, std::string > >&& tags );

	QFuture< void > addTags(
		std::vector< RecordID >&& record_ids,
		TagDomainID tag_domain_id,
		std::vector< std::vector< TagID > >&& tag_sets );

	QFuture< void > addTags(
		std::vector< RecordID >&& record_ids,
		TagDomainID tag_domain_id,
		std::vector< std::vector< std::pair< std::string, std::string > > >&& tag_sets );

	QFuture< void > removeTags( RecordID record_id, TagDomainID tag_domain_id, const std::vector< TagID >& tag_ids );

	QFuture< void > removeTags(
		std::vector< RecordID >&& record_ids,
		TagDomainID tag_domain_id,
		std::vector< std::vector< TagID > >&& tag_sets );

	QFuture< void > setAlternatives( std::vector< RecordID >& record_ids );

	QFuture< void > setDuplicates( RecordID worse_duplicate, RecordID better_duplicate );

	QFuture< void > setDuplicates( const std::vector< std::pair< RecordID, RecordID > >& pairs );

	QFuture< void > createParentRelationship( TagDomainID tag_domain_id, TagID parent_id, TagID child_id );

	QFuture< void > createParentRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< void > createAliasRelationship( TagDomainID tag_domain_id, TagID aliased_id, TagID alias_id );

	QFuture< void > createAliasRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< void > createSiblingRelationship( TagDomainID tag_domain_id, TagID older_id, TagID younger_id );

	QFuture< void > createSiblingRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< void > removeParentRelationship( TagDomainID tag_domain_id, TagID parent_id, TagID child_id );

	QFuture< void > removeParentRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< void > removeSiblingRelationship( TagDomainID tag_domain_id, TagID older_id, TagID younger_id );

	QFuture< void > removeSiblingRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< void > removeAliasRelationship( TagDomainID tag_domain_id, TagID aliased_id, TagID alias_id );

	QFuture< void > removeAliasRelationship(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs );

	QFuture< TagDomainID > createTagDomain( const std::string& name );

	QFuture< std::optional< TagDomainID > > getTagDomain( std::string_view name );

	struct TagRelationshipInfo
	{
		std::vector< TagID > m_aliased, m_aliases, m_parents, m_children, m_older_siblings, m_younger_siblings;
	};

	QFuture< TagRelationshipInfo > getTagRelationships( TagID tag_id, TagDomainID tag_domain_id );

	struct ActiveTagVerboseInfo
	{
		TagID tag_id;
		TagDomainID tag_domain_id;
		bool is_explicit;
		std::vector< TagID > aliased_from;
		std::vector< TagID > inherited_from;
	};

	QFuture< std::vector< ActiveTagVerboseInfo > > getActiveRecordTagsVerbose( RecordID record_id );

	struct TagInfo
	{
		TagID m_id;

		struct NamespaceInfo
		{
			NamespaceID m_id;
			std::string m_text;
		} m_namespace;

		struct SubtagInfo
		{
			std::string m_text;
		} m_subtag;

		[[nodiscard]] std::string toStdString() const
		{
			FGL_ASSERT( m_namespace.m_id != 0, "Namespace ID invalid" );

			if ( m_namespace.m_text.empty() ) return m_subtag.m_text;
			return format_ns::format( "{}:{}", m_namespace.m_text, m_subtag.m_text );
		}

		struct DomainCounts
		{
			TagDomainID tag_domain_id;
			std::int64_t storage_count;
			std::int64_t display_count;
		};

		std::int64_t storage_count {};
		std::int64_t display_count {};
		std::vector< DomainCounts > domain_counts;
	};

	QFuture< TagInfo > getTagInfo( TagID tag_id, const std::vector< TagDomainID >& domains = {} );

	struct TagDomainInfo
	{
		TagDomainID m_id;
		std::string m_name;
	};

	QFuture< std::vector< TagDomainInfo > > getTagDomains();

	QFuture< void > addUrls( RecordID record_id, const std::vector< std::string >& urls );

	QFuture< QStringList > listDownloaderSecretHosts();

	QFuture< void > setDownloaderSecrets( const QJsonObject& updates );

  private:

	QFuture< std::int64_t > postHistory( const UrlVariant& path, const QJsonArray& records );

	QFuture< std::vector< TagID > > requestTagIds(
		const std::vector< std::pair< std::string, std::string > >& tags,
		bool lookup_only );

	QFuture< std::vector< RecordID > > requestRecordIds(
		const std::vector< std::string >& hashes,
		const QString& path );

	QFuture< std::vector< TagID > > fetchRecordTagIds( const std::string& path, TagDomainID tag_domain_id );

	QFuture< void > postRelationshipPairs(
		TagDomainID tag_domain_id,
		const std::vector< std::pair< TagID, TagID > >& pairs,
		const QString& path,
		const QString& first_key,
		const QString& second_key,
		void ( *logFailure )( const std::string& ) = nullptr );

	void sendClientGet( UrlVariant url, IDHANResponseHandler&& responseHandler, IDHANErrorHandler&& errorHandler );

	void sendClientPost(
		QJsonDocument&& object,
		const UrlVariant& url,
		IDHANResponseHandler&& responseHandler,
		IDHANErrorHandler&& errorHandler );

	void sendClientJson(
		HttpMethod method,
		UrlVariant url,
		IDHANResponseHandler&& responseHandler,
		IDHANErrorHandler&& errorHandler,
		QJsonDocument&& object );
};

template < typename TPromise >
auto defaultErrorHandler(
	TPromise&& promise,
	void ( *logFailure )( const std::string& ) = []( const std::string& message ) { logging::error( "{}", message ); } )
{
	auto handler =
		[ promise, logFailure ](
			QNetworkReply* reply, [[maybe_unused]] QNetworkReply::NetworkError error, std::string server_msg )
	{
		const std::runtime_error exception { format_ns::format( "Server Message: {}", server_msg ) };

		logFailure( server_msg );

		promise->setException( std::make_exception_ptr( exception ) );

		promise->finish();
		reply->deleteLater();
	};

	return handler;
}

using TagRelationshipInfo = IDHANClient::TagRelationshipInfo;
using TagInfo = IDHANClient::TagInfo;
using TagDomainInfo = IDHANClient::TagDomainInfo;
using ActiveTagVerboseInfo = IDHANClient::ActiveTagVerboseInfo;
} // namespace idhan
