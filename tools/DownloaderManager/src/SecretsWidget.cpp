#include "SecretsWidget.hpp"

#include <moc_SecretsWidget.cpp>

#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include <idhan/IDHANClient.hpp>

#include "SecretEditDialog.hpp"

SecretsWidget::SecretsWidget( QWidget* parent ) :
  QWidget( parent ),
  m_host_list( new QListWidget( this ) ),
  m_status_label( new QLabel( this ) ),
  m_remove_button( new QPushButton( "Remove", this ) )
{
	auto* set_button { new QPushButton( "Set Secrets...", this ) };
	auto* refresh_button { new QPushButton( "Refresh", this ) };

	auto* button_row { new QHBoxLayout() };
	button_row->addWidget( set_button );
	button_row->addWidget( m_remove_button );
	button_row->addStretch();
	button_row->addWidget( refresh_button );

	auto* layout { new QVBoxLayout( this ) };
	layout->addLayout( button_row );
	layout->addWidget( m_host_list );
	layout->addWidget( m_status_label );

	m_remove_button->setEnabled( false );

	connect( set_button, &QPushButton::clicked, this, &SecretsWidget::editSecrets );
	connect( m_remove_button, &QPushButton::clicked, this, &SecretsWidget::removeSecrets );
	connect( refresh_button, &QPushButton::clicked, this, &SecretsWidget::refresh );
	connect(
		m_host_list,
		&QListWidget::currentItemChanged,
		this,
		[ this ]( QListWidgetItem* current ) { m_remove_button->setEnabled( current != nullptr ); } );

	refresh();
}

void SecretsWidget::refresh()
{
	auto showHosts = [ this ]( QFuture< QStringList > future )
	{
		try
		{
			const auto hostnames { future.result() };
			m_host_list->clear();
			m_host_list->addItems( hostnames );
			m_status_label->setText( QString( "%1 hostname(s) have stored secrets." ).arg( hostnames.size() ) );
		}
		catch ( const std::exception& error )
		{
			m_status_label->setText( QString( "Failed to list secrets: %1" ).arg( error.what() ) );
		}
	};

	idhan::IDHANClient::instance().listDownloaderSecretHosts().then( this, showHosts );
}

void SecretsWidget::editSecrets()
{
	const auto* current { m_host_list->currentItem() };
	SecretEditDialog dialog { current == nullptr ? QString {} : current->text(), this };
	if ( dialog.exec() != QDialog::Accepted ) return;

	QJsonObject updates {};
	updates[ dialog.hostname() ] = dialog.secrets();
	sendUpdates( updates, "save secrets" );
}

void SecretsWidget::removeSecrets()
{
	const auto* current { m_host_list->currentItem() };
	if ( current == nullptr ) return;

	const auto hostname { current->text() };
	const auto answer {
		QMessageBox::question( this, "Remove Secrets", QString( "Remove every stored secret for %1?" ).arg( hostname ) )
	};
	if ( answer != QMessageBox::Yes ) return;

	QJsonObject updates {};
	updates[ hostname ] = QJsonValue::Null;
	sendUpdates( updates, "remove secrets" );
}

void SecretsWidget::sendUpdates( const QJsonObject& updates, const QString& action )
{
	auto reportResult = [ this, action ]( QFuture< void > future )
	{
		try
		{
			future.waitForFinished();
			refresh();
		}
		catch ( const std::exception& error )
		{
			QMessageBox::warning( this, "Secrets", QString( "Failed to %1: %2" ).arg( action ).arg( error.what() ) );
		}
	};

	idhan::IDHANClient::instance().setDownloaderSecrets( updates ).then( this, reportResult );
}
