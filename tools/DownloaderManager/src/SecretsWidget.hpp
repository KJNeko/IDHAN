#pragma once

#include <QJsonObject>
#include <QWidget>

class QLabel;
class QListWidget;
class QPushButton;

class SecretsWidget final : public QWidget
{
	Q_OBJECT

	QListWidget* m_host_list;
	QLabel* m_status_label;
	QPushButton* m_remove_button;

	void editSecrets();
	void removeSecrets();
	void sendUpdates( const QJsonObject& updates, const QString& action );

  public:

	Q_DISABLE_COPY_MOVE( SecretsWidget )

	explicit SecretsWidget( QWidget* parent = nullptr );

	void refresh();
};
