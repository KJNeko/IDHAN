#include "SecretEditDialog.hpp"

#include <moc_SecretEditDialog.cpp>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>

#include <set>

static constexpr int key_column { 0 };
static constexpr int type_column { 1 };
static constexpr int value_column { 2 };

static QString cellText( const QTableWidget& table, const int row, const int column )
{
	const auto* item { table.item( row, column ) };
	if ( item == nullptr ) return {};

	return item->text();
}

static std::optional< QJsonValue > convertSecretValue( const QString& type, const QString& text )
{
	if ( type == "String" ) return QJsonValue( text );

	if ( type == "Boolean" )
	{
		if ( text.trimmed().compare( "true", Qt::CaseInsensitive ) == 0 ) return QJsonValue( true );

		if ( text.trimmed().compare( "false", Qt::CaseInsensitive ) == 0 ) return QJsonValue( false );

		return std::nullopt;
	}

	bool converted { false };
	const double number { text.trimmed().toDouble( &converted ) };
	if ( !converted ) return std::nullopt;

	return QJsonValue( number );
}

SecretEditDialog::SecretEditDialog( const QString& hostname, QWidget* parent ) :
  QDialog( parent ),
  m_hostname( new QLineEdit( hostname, this ) ),
  m_table( new QTableWidget( 0, 3, this ) )
{
	setWindowTitle( "Set Downloader Secrets" );
	resize( 640, 420 );

	m_hostname->setPlaceholderText( "example.com" );

	m_table->setHorizontalHeaderLabels( { "Key", "Type", "Value" } );
	m_table->horizontalHeader()->setSectionResizeMode( value_column, QHeaderView::Stretch );
	m_table->setSelectionBehavior( QAbstractItemView::SelectRows );

	auto* notice { new QLabel(
		"Saving replaces every stored secret for this hostname. "
		"Stored values cannot be read back, so enter the full set.",
		this ) };
	notice->setWordWrap( true );

	auto* add_button { new QPushButton( "Add Field", this ) };
	auto* remove_button { new QPushButton( "Remove Field", this ) };
	auto* row_buttons { new QHBoxLayout() };
	row_buttons->addWidget( add_button );
	row_buttons->addWidget( remove_button );
	row_buttons->addStretch();

	auto* buttons { new QDialogButtonBox( QDialogButtonBox::Save | QDialogButtonBox::Cancel, this ) };

	auto* layout { new QFormLayout( this ) };
	layout->addRow( notice );
	layout->addRow( "Hostname", m_hostname );
	layout->addRow( m_table );
	layout->addRow( row_buttons );
	layout->addRow( buttons );

	connect( add_button, &QPushButton::clicked, this, &SecretEditDialog::addRow );
	connect( remove_button, &QPushButton::clicked, this, &SecretEditDialog::removeSelectedRows );
	connect( buttons, &QDialogButtonBox::accepted, this, &SecretEditDialog::accept );
	connect( buttons, &QDialogButtonBox::rejected, this, &SecretEditDialog::reject );

	addRow();
}

void SecretEditDialog::addRow()
{
	const int row { m_table->rowCount() };
	m_table->insertRow( row );

	auto* type { new QComboBox( m_table ) };
	type->addItems( { "String", "Number", "Boolean" } );
	m_table->setCellWidget( row, type_column, type );
}

void SecretEditDialog::removeSelectedRows()
{
	std::set< int, std::greater<> > rows {};
	for ( const auto& index : m_table->selectionModel()->selectedRows() ) rows.insert( index.row() );

	for ( const int row : rows ) m_table->removeRow( row );
}

std::optional< QJsonObject > SecretEditDialog::collectSecrets()
{
	QJsonObject secrets {};
	for ( int row = 0; row < m_table->rowCount(); ++row )
	{
		const auto key { cellText( *m_table, row, key_column ).trimmed() };
		if ( key.isEmpty() ) continue;

		if ( secrets.contains( key ) )
		{
			QMessageBox::warning( this, "Secrets", QString( "The key \"%1\" is listed twice." ).arg( key ) );
			return std::nullopt;
		}

		const auto* type { qobject_cast< QComboBox* >( m_table->cellWidget( row, type_column ) ) };
		const auto value { convertSecretValue( type->currentText(), cellText( *m_table, row, value_column ) ) };
		if ( !value.has_value() )
		{
			QMessageBox::warning(
				this,
				"Secrets",
				QString( "The value for \"%1\" is not a valid %2." ).arg( key ).arg( type->currentText() ) );
			return std::nullopt;
		}

		secrets[ key ] = *value;
	}

	return secrets;
}

QString SecretEditDialog::hostname() const
{
	return m_hostname->text().trimmed();
}

QJsonObject SecretEditDialog::secrets() const
{
	return m_secrets;
}

void SecretEditDialog::accept()
{
	if ( hostname().isEmpty() )
	{
		QMessageBox::warning( this, "Secrets", "Enter a hostname." );
		return;
	}

	const auto secrets { collectSecrets() };
	if ( !secrets.has_value() ) return;

	m_secrets = *secrets;
	QDialog::accept();
}
