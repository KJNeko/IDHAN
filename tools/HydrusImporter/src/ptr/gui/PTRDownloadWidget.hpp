#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <memory>

namespace idhan::hydrus::ptr
{
class PTRDownloader;
}

namespace Ui
{
class PTRDownloadWidget;
}

class PTRDownloadWidget final : public QWidget
{
	Q_OBJECT

  public:

	explicit PTRDownloadWidget( QWidget* parent = nullptr );
	~PTRDownloadWidget() override;
	Q_DISABLE_COPY_MOVE( PTRDownloadWidget )

  signals:
	void directoryChanged( const QString& path );

  private:

	void reset();
	void setRunning( bool running );
	void onSelectDirectory();
	void onDownload();
	void onMetadataReceived( int updates, int local, int queued );
	void onFileDownloading( const QString& hash, int current, int total );
	void onTransferProgress( qint64 received, qint64 total );
	void onFileFinished( const QString& hash, qint64 bytes, const QString& error );
	void onDownloadFinished( bool success, const QString& message );
	void updateTiming();

	Ui::PTRDownloadWidget* ui;
	std::unique_ptr< idhan::hydrus::ptr::PTRDownloader > m_downloader {};
	QElapsedTimer m_elapsed {};
	QTimer m_timer {};
	bool m_downloading {};
	int m_queued {};
	int m_local {};
	int m_saved {};
	int m_failed {};
	int m_processed {};
	qint64 m_bytes {};
	qint64 m_received {};
};
