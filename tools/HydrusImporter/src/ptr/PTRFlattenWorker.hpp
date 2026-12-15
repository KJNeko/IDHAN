#pragma once

#include <QObject>
#include <QRunnable>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <filesystem>

#include "ptr/flatten/RunFlatten.hpp"

namespace idhan::hydrus::ptr
{

//! QRunnable wrapper around runFlatten.
class PTRFlattenWorker : public QObject, public QRunnable
{
	Q_OBJECT

  public:

	PTRFlattenWorker(
		std::filesystem::path ptr_directory,
		std::filesystem::path output_directory,
		FlattenOptions options,
		QObject* parent = nullptr );

	Q_DISABLE_COPY_MOVE( PTRFlattenWorker )
	~PTRFlattenWorker() override;

	void run() override;

	void requestCancel() { m_cancelled = true; }

  signals:

	void statsUpdated( const idhan::hydrus::ptr::FlattenLiveStats& stats );
	void finished( bool success, const QString& message );

  private:

	std::filesystem::path m_ptr_directory;
	std::filesystem::path m_output_directory;
	FlattenOptions m_options;
	std::atomic< bool > m_cancelled { false };
};

} // namespace idhan::hydrus::ptr
