#pragma once

#include <QObject>
#include <QRunnable>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "HydrusImporter.hpp"

class ImportTimesWorker : public QObject, public QRunnable
{
	Q_OBJECT

	idhan::hydrus::HydrusImporter* m_importer;
	bool m_preprocessed { false };

	std::string m_files_table {};
	std::string m_timestamp_column {};
	std::int64_t m_timestamp_divisor { 1 };

  signals:
	void preprocessingFinished( bool success );
	void finished();
	void processedMaxFiles( std::size_t count );
	void processedFiles( std::size_t count, std::size_t updated );
	void statusMessage( const QString& message );
	void errorOccurred( const QString& message );

  public:

	Q_DISABLE_COPY_MOVE( ImportTimesWorker )

	ImportTimesWorker( QObject* parent, idhan::hydrus::HydrusImporter* importer );
	void preprocess();
	void process();

	void run() override;

  private:

	std::int64_t flushImportTimes( std::vector< std::pair< idhan::hydrus::HashID, std::int64_t > >& batch );
};
