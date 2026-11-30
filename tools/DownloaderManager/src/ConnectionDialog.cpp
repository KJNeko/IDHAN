#include "ConnectionDialog.hpp"

#include <moc_ConnectionDialog.cpp>

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QSettings>
#include <QSpinBox>

#include "NET_CONSTANTS.hpp"

ConnectionDialog::ConnectionDialog( QSettings& settings, QWidget* parent ) :
  QDialog( parent ),
  m_settings( settings ),
  m_hostname( new QLineEdit( this ) ),
  m_port( new QSpinBox( this ) ),
  m_key( new QLineEdit( this ) ),
  m_use_tls( new QCheckBox( "Use TLS", this ) )
{
	setWindowTitle( "Server Connection" );

	m_hostname->setText( m_settings.value( "hostname", "localhost" ).toString() );

	m_port->setRange( 1, 32767 );
	m_port->setValue( m_settings.value( "port", static_cast< uint >( idhan::IDHAN_DEFAULT_PORT ) ).toInt() );

	m_key->setEchoMode( QLineEdit::Password );
	m_key->setText( m_settings.value( "key", "" ).toString() );

	m_use_tls->setChecked( m_settings.value( "use_tls", false ).toBool() );

	auto* buttons { new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this ) };
	connect( buttons, &QDialogButtonBox::accepted, this, &ConnectionDialog::accept );
	connect( buttons, &QDialogButtonBox::rejected, this, &ConnectionDialog::reject );

	auto* layout { new QFormLayout( this ) };
	layout->addRow( "Hostname", m_hostname );
	layout->addRow( "Port", m_port );
	layout->addRow( "API key", m_key );
	layout->addRow( m_use_tls );
	layout->addRow( buttons );
}

void ConnectionDialog::accept()
{
	m_settings.setValue( "hostname", m_hostname->text().trimmed() );
	m_settings.setValue( "port", m_port->value() );
	m_settings.setValue( "key", m_key->text() );
	m_settings.setValue( "use_tls", m_use_tls->isChecked() );
	m_settings.setValue( "first_launch", false );
	m_settings.sync();

	QDialog::accept();
}
