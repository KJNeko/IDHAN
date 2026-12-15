#pragma once

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "ptr/PTRFileParser.hpp"

namespace idhan::hydrus::ptr
{

class PTRDownloader : public QObject
{
	Q_OBJECT

  public:

	enum class State
	{
		Idle,
		DownloadingMetadata,
		DownloadingUpdates,
		Saving,
		Done,
		Error
	};

	PTRDownloader(
		const std::filesystem::path& output_dir,
		QString host = "ptr.hydrus.network",
		quint16 port = 45871,
		QString access_key = "4a285629721ca442541ef2c15ea17d1f7f7578b0c3f4f5f2a05f8f0ab297786f",
		QObject* parent = nullptr );

	~PTRDownloader() override;

	void startSync();
	void cancel();

	State state() const { return m_state; }

  signals:

	void metadataReceived( int updates, int local, int queued );
	void fileDownloading( const QString& hash_hex, int current, int total );
	void transferProgress( qint64 received, qint64 total );
	void fileFinished( const QString& hash, qint64 bytes, const QString& error );
	void progress( const QString& status );
	void finished( bool success, const QString& message );

  private slots:

	void onMetadataReply( QNetworkReply* reply );
	void onUpdateReply( QNetworkReply* reply, QString hash_hex );

  private:

	void finishQueue();
	void loadMetadata();
	void saveMetadata();
	QUrl makeUrl( const QString& subpath ) const;
	void downloadMetadata();
	bool updateExists( const std::string& value );
	void downloadNextUpdate();
	void processMetadataResponse( const QByteArray& data );
	MetadataUpdate parseMetadataBytes( const QByteArray& data );
	bool loadCachedMetadata();
	void buildDownloadQueue();

	static constexpr const char* METADATA_FILENAME = "metadata.ptrupdate";
	static constexpr std::chrono::hours METADATA_MAX_AGE { 24 };
	static constexpr int HEARTBEAT_INTERVAL_MS = 30'000;

	QNetworkAccessManager m_network;
	QPointer< QNetworkReply > m_active_reply {};
	std::filesystem::path m_output_dir;
	QString m_host;
	quint16 m_port;
	QString m_access_key;

	State m_state { State::Idle };
	bool m_cancelled { false };

	QString m_persist_state { "running" };
	QTimer m_heartbeat_timer;

	MetadataUpdate m_metadata;
	int m_last_update_index { -1 };
	std::set< std::string > m_downloaded_hashes;

	std::vector< std::string > m_pending_downloads;
	int m_current_download_index { 0 };
	int m_total_downloads { 0 };
	int m_completed_downloads { 0 };
	int m_skipped_downloads {};
};

} // namespace idhan::hydrus::ptr
