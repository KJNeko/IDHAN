#pragma once

#include <QMainWindow>
#include <QSettings>
#include <QTimer>

#include <memory>
#include <optional>

namespace idhan
{
class IDHANClient;
}

class SessionsWidget;
class SecretsWidget;

struct ConnectionOverrides
{
	std::optional< QString > host {};
	std::optional< QString > key {};
};

class MainWindow final : public QMainWindow
{
	Q_OBJECT

	QSettings m_settings { QSettings::IniFormat, QSettings::UserScope, "IDHAN", "IDHAN Downloader Manager" };
	ConnectionOverrides m_overrides;
	std::unique_ptr< idhan::IDHANClient > m_client {};
	QTimer m_heartbeat_timer { this };
	SessionsWidget* m_sessions { nullptr };
	SecretsWidget* m_secrets { nullptr };

  public:

	Q_DISABLE_COPY_MOVE( MainWindow )

	explicit MainWindow( ConnectionOverrides overrides, QWidget* parent = nullptr );
	~MainWindow() override;

  private:

	void openConnectionDialog();
	void applyConnectionSettings();
	void checkHeartbeat();
	QString apiKey() const;
};
