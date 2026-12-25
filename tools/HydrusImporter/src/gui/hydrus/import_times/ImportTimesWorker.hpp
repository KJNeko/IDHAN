#pragma once

#include <QObject>
#include <QRunnable>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "HydrusImporter.hpp"

class ImportTimesWorker : public QObject, public QRunnable
{
	Q_OBJECT

	idhan::hydrus::HydrusImporter* m_importer;
	bool m_preprocessed { false };

	struct HistoryEntry
	{
		idhan::hydrus::HashID hash_id;
		std::optional< std::int64_t > imported;
		std::optional< std::int64_t > deleted;
		std::int64_t size;
	};

	std::string m_history_query;
	bool m_has_local_hashes { false };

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

	std::int64_t flushImportTimes( std::vector< HistoryEntry >& batch );
};
