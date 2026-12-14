#pragma once

#include <QWidget>

#include "gui/hydrus/ImportServiceStatus.hpp"

class ImportTimesWorker;

namespace idhan::hydrus
{
class HydrusImporter;
}

namespace Ui
{
class ImportTimesWidget;
}

class ImportTimesWidget : public QWidget
{
	Q_OBJECT

	Ui::ImportTimesWidget* ui;
	idhan::hydrus::HydrusImporter* m_importer;
	ImportTimesWorker* m_worker { nullptr };
	idhan::hydrus::ImportServiceStatus* m_status { nullptr };
	bool m_preprocessed { false };
	std::size_t m_max_files { 0 };

  signals:
	void preprocessingComplete( bool success );

  public:

	Q_DISABLE_COPY_MOVE( ImportTimesWidget )

	explicit ImportTimesWidget( idhan::hydrus::HydrusImporter* importer, QWidget* parent = nullptr );
	~ImportTimesWidget() override;

  public slots:
	void startPreImport();
	void startImport();
	void statusMessage( const QString& msg );
	void preprocessingFinished( bool success );
	void importFinished();
	void processedMaxFiles( std::size_t count );
	void processedFiles( std::size_t count, std::size_t updated );
};
