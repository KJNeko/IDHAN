#pragma once

#include <QDialog>
#include <QJsonObject>

#include <optional>

class QLineEdit;
class QTableWidget;

class SecretEditDialog final : public QDialog
{
	Q_OBJECT

	QLineEdit* m_hostname;
	QTableWidget* m_table;
	QJsonObject m_secrets {};

	void addRow();
	void removeSelectedRows();
	std::optional< QJsonObject > collectSecrets();

  public:

	Q_DISABLE_COPY_MOVE( SecretEditDialog )

	SecretEditDialog( const QString& hostname, QWidget* parent = nullptr );

	QString hostname() const;
	QJsonObject secrets() const;

	void accept() override;
};
