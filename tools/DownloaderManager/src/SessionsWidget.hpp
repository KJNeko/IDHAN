#pragma once

#include <QJsonArray>
#include <QTimer>
#include <QWidget>

#include <exception>
#include <optional>

#include "IDHANTypes.hpp"

class QLabel;
class QListWidget;
class QPushButton;
class QTreeWidget;

class SessionsWidget final : public QWidget
{
	Q_OBJECT

	QListWidget* m_session_list;
	QLabel* m_status_label;
	QTreeWidget* m_url_tree;
	QJsonArray m_displayed_urls;
	QPushButton* m_add_urls_button;
	QPushButton* m_delete_button;
	QTimer m_refresh_timer { this };
	bool m_list_pending {};
	bool m_status_pending {};

	std::optional< idhan::DownloadSessionID > selectedSession() const;
	bool selectedIsSubscription() const;
	void refreshList();
	void refreshStatus();
	void showUrls( QJsonArray urls );
	void clearStatus();
	void updateButtons();
	void createSession();
	void addUrls();
	void deleteSession();
	void showError( const QString& action, const std::exception& error );

  public:

	Q_DISABLE_COPY_MOVE( SessionsWidget )

	explicit SessionsWidget( QWidget* parent = nullptr );

	void refresh();
};
