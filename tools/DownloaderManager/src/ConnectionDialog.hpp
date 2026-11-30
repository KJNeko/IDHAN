#pragma once

#include <QDialog>

class QCheckBox;
class QLineEdit;
class QSettings;
class QSpinBox;

class ConnectionDialog final : public QDialog
{
	Q_OBJECT

	QSettings& m_settings;
	QLineEdit* m_hostname;
	QSpinBox* m_port;
	QLineEdit* m_key;
	QCheckBox* m_use_tls;

  public:

	Q_DISABLE_COPY_MOVE( ConnectionDialog )

	ConnectionDialog( QSettings& settings, QWidget* parent = nullptr );

	void accept() override;
};
