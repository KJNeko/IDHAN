#pragma once

#include <QElapsedTimer>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include <memory>

#include "ptr/PTRImportWorker.hpp"

class PTRHistoryModel;

namespace Ui
{
class PTRImportWidget;
}

//! Qt widget driving the import of downloaded PTR update files (wraps PTRImportWorker) and showing progress.
class PTRImportWidget final : public QWidget
{
	Q_OBJECT

  public:

	explicit PTRImportWidget( QWidget* parent = nullptr );
	~PTRImportWidget() override;

	Q_DISABLE_COPY_MOVE( PTRImportWidget )

  public slots:

	void setDirectory( const QString& path );
	void onSelectDirectory();
	void onImport();
	void onCancel();
	void onProgress( const QString& status );
	void onSubProgress(
		int current,
		int total,
		const QString& status,
		const QString& path,
		const QString& source,
		const QString& target );
	void onTagProgress(
		int resolved,
		int total,
		const QString& status,
		qint64 requests,
		qint64 submitted,
		qint64 cached,
		qint64 last_size );
	void onFileProcessed( int current, int total );
	void onUpdateCompleted( const idhan::hydrus::ptr::PTRHistoryEntry& entry );
	void onImportFinished( bool success, const QString& message );

  private:

	void resetRun();
	void showStep(
		int current,
		int total,
		const QString& status,
		const QString& unit,
		const QString& details,
		const QString& source = {},
		const QString& target = {} );
	void updateTiming();
	void showPlan( int chunks, bool hasRelationships, int resumed, bool relationshipsDone );
	void updateTotals();
	void setRunning( bool running );
	void updateCorpusNote();

	Ui::PTRImportWidget* ui;
	std::unique_ptr< idhan::hydrus::ptr::PTRImportWorker > m_worker {};
	PTRHistoryModel* m_history_model;
	QThreadPool m_pool {};
	QTimer m_timer {};
	QElapsedTimer m_elapsed {};
	bool m_importing {};
	bool m_compact {};
	bool m_cancelled {};
	bool m_relationships_pending {};
	bool m_relationships_done {};
	int m_resumed {};
	qint64 m_records {};
	qint64 m_mappings {};
	qint64 m_parents {};
	qint64 m_aliases {};
};
