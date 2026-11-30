#include "SessionUrlsDialog.hpp"

#include <moc_SessionUrlsDialog.cpp>

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>

SessionUrlsDialog::SessionUrlsDialog( const QString& title, const bool ask_name, QWidget* parent ) :
  QDialog( parent ),
  m_urls( new QPlainTextEdit( this ) ),
  m_buttons( new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this ) )
{
	setWindowTitle( title );
	resize( 640, 400 );

	auto* layout { new QFormLayout( this ) };

	if ( ask_name )
	{
		m_name = new QLineEdit( this );
		layout->addRow( "Name", m_name );
		connect( m_name, &QLineEdit::textChanged, this, &SessionUrlsDialog::updateAcceptButton );
	}

	m_urls->setPlaceholderText( "One URL per line" );
	layout->addRow( "URLs", m_urls );
	layout->addRow( m_buttons );

	connect( m_urls, &QPlainTextEdit::textChanged, this, &SessionUrlsDialog::updateAcceptButton );
	connect( m_buttons, &QDialogButtonBox::accepted, this, &SessionUrlsDialog::accept );
	connect( m_buttons, &QDialogButtonBox::rejected, this, &SessionUrlsDialog::reject );

	updateAcceptButton();
}

void SessionUrlsDialog::updateAcceptButton()
{
	m_buttons->button( QDialogButtonBox::Ok )->setEnabled( !name().isEmpty() || !urls().isEmpty() );
}

QString SessionUrlsDialog::name() const
{
	if ( m_name == nullptr ) return {};

	return m_name->text().trimmed();
}

QStringList SessionUrlsDialog::urls() const
{
	QStringList urls {};
	for ( const auto& line : m_urls->toPlainText().split( '\n' ) )
	{
		const auto url { line.trimmed() };
		if ( url.isEmpty() ) continue;

		urls.append( url );
	}

	return urls;
}
