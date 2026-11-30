#include "SessionsWidget.hpp"

#include <moc_SessionsWidget.cpp>

#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include <idhan/IDHANClient.hpp>

#include <utility>

#include "SessionUrlsDialog.hpp"

static constexpr int session_id_role { Qt::UserRole };
static constexpr int subscription_role { Qt::UserRole + 1 };

static void addImportedRecords( QTreeWidgetItem& url, const QJsonArray& imports )
{
	for ( const auto& value : imports )
	{
		const auto imported { value.toObject() };
		const auto id { imported.value( "recordId" ).toInteger() };
		if ( id <= 0 ) continue;

		const auto status { imported.value( "existing" ).toBool() ? "Already present" : "Imported" };
		new QTreeWidgetItem( &url, { QString( "Record #%1" ).arg( id ), status } );
	}
}

static QListWidgetItem* createSessionItem( const idhan::DownloadSessionSummary& session )
{
	auto label { QString( "#%1  %2" ).arg( session.id ).arg( session.name ) };
	if ( session.is_subscription ) label += "  [subscription]";

	auto* item { new QListWidgetItem( label ) };
	item->setData( session_id_role, QVariant::fromValue( static_cast< qlonglong >( session.id ) ) );
	item->setData( subscription_role, session.is_subscription );
	return item;
}

SessionsWidget::SessionsWidget( QWidget* parent ) :
  QWidget( parent ),
  m_session_list( new QListWidget( this ) ),
  m_status_label( new QLabel( this ) ),
  m_url_tree( new QTreeWidget( this ) ),
  m_add_urls_button( new QPushButton( "Add URLs...", this ) ),
  m_delete_button( new QPushButton( "Delete", this ) )
{
	auto* new_button { new QPushButton( "New Session...", this ) };
	auto* refresh_button { new QPushButton( "Refresh", this ) };

	auto* button_row { new QHBoxLayout() };
	button_row->addWidget( new_button );
	button_row->addWidget( m_add_urls_button );
	button_row->addWidget( m_delete_button );
	button_row->addStretch();
	button_row->addWidget( refresh_button );

	m_url_tree->setHeaderLabels( { "URL or record", "Status", "Error" } );
	m_url_tree->header()->setStretchLastSection( false );
	m_url_tree->header()->setSectionResizeMode( 0, QHeaderView::Stretch );
	m_url_tree->header()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );

	auto* details { new QWidget( this ) };
	auto* details_layout { new QVBoxLayout( details ) };
	details_layout->setContentsMargins( 0, 0, 0, 0 );
	details_layout->addWidget( m_status_label );
	details_layout->addWidget( m_url_tree );

	auto* splitter { new QSplitter( this ) };
	splitter->addWidget( m_session_list );
	splitter->addWidget( details );
	splitter->setStretchFactor( 1, 2 );

	auto* layout { new QVBoxLayout( this ) };
	layout->addLayout( button_row );
	layout->addWidget( splitter );

	connect( new_button, &QPushButton::clicked, this, &SessionsWidget::createSession );
	connect( m_add_urls_button, &QPushButton::clicked, this, &SessionsWidget::addUrls );
	connect( m_delete_button, &QPushButton::clicked, this, &SessionsWidget::deleteSession );
	connect( refresh_button, &QPushButton::clicked, this, &SessionsWidget::refresh );
	connect( m_session_list, &QListWidget::currentItemChanged, this, &SessionsWidget::clearStatus );
	connect( m_session_list, &QListWidget::currentItemChanged, this, &SessionsWidget::updateButtons );
	connect( m_session_list, &QListWidget::currentItemChanged, this, &SessionsWidget::refreshStatus );
	connect( &m_refresh_timer, &QTimer::timeout, this, &SessionsWidget::refresh );

	clearStatus();
	updateButtons();
	m_refresh_timer.start( 3000 );
	refresh();
}

std::optional< idhan::DownloadSessionID > SessionsWidget::selectedSession() const
{
	const auto* item { m_session_list->currentItem() };
	if ( item == nullptr ) return std::nullopt;

	return static_cast< idhan::DownloadSessionID >( item->data( session_id_role ).toLongLong() );
}

bool SessionsWidget::selectedIsSubscription() const
{
	const auto* item { m_session_list->currentItem() };
	if ( item == nullptr ) return false;

	return item->data( subscription_role ).toBool();
}

void SessionsWidget::refresh()
{
	refreshList();
	refreshStatus();
}

void SessionsWidget::refreshList()
{
	if ( m_list_pending ) return;

	m_list_pending = true;

	auto showSessions = [ this ]( QFuture< std::vector< idhan::DownloadSessionSummary > > future )
	{
		m_list_pending = false;
		try
		{
			const auto sessions { future.result() };
			const auto selected { selectedSession() };

			m_session_list->blockSignals( true );
			m_session_list->clear();
			for ( const auto& session : sessions )
			{
				auto* item { createSessionItem( session ) };
				m_session_list->addItem( item );
				if ( selected == session.id ) m_session_list->setCurrentItem( item );
			}
			m_session_list->blockSignals( false );

			if ( selected.has_value() && selectedSession() != selected ) clearStatus();

			updateButtons();
		}
		catch ( const std::exception& error )
		{
			m_status_label->setText( QString( "Failed to list sessions: %1" ).arg( error.what() ) );
		}
	};

	idhan::IDHANClient::instance().listDownloadSessions().then( this, showSessions );
}

void SessionsWidget::refreshStatus()
{
	const auto session_id { selectedSession() };
	if ( !session_id.has_value() ) return;

	if ( m_status_pending ) return;

	m_status_pending = true;

	auto showStatus = [ this, session_id ]( QFuture< idhan::DownloadSessionStatus > future )
	{
		m_status_pending = false;
		if ( selectedSession() != session_id )
		{
			refreshStatus();
			return;
		}

		try
		{
			const auto status { future.result() };
			m_status_label->setText(
				QString( "Pending: %1    Running: %2    Failed: %3" )
					.arg( status.pending )
					.arg( status.running )
					.arg( status.failed ? "yes" : "no" ) );

			showUrls( status.urls.isEmpty() ? status.results.toArray() : status.urls );
		}
		catch ( const std::exception& error )
		{
			m_status_label->setText( QString( "Failed to load session: %1" ).arg( error.what() ) );
		}
	};

	idhan::IDHANClient::instance().getDownloadSessionStatus( *session_id ).then( this, showStatus );
}

void SessionsWidget::showUrls( QJsonArray urls )
{
	if ( urls == m_displayed_urls ) return;

	QSet< qint64 > collapsed;
	for ( QTreeWidgetItemIterator item { m_url_tree }; *item; ++item )
	{
		if ( ( *item )->childCount() != 0 && !( *item )->isExpanded() )
			collapsed.insert( ( *item )->data( 0, Qt::UserRole ).toLongLong() );
	}

	const auto scroll { m_url_tree->verticalScrollBar()->value() };
	m_url_tree->setUpdatesEnabled( false );
	m_url_tree->clear();
	QHash< qint64, QTreeWidgetItem* > items;
	for ( const auto& value : urls )
	{
		const auto node { value.toObject() };
		const auto id { node.value( "id" ).toInteger() };
		const auto parent_id { node.value( "parent_id" ).toInteger() };
		const auto url { node.value( "url" ).toString() };
		const auto error { node.value( "error" ).toString() };
		auto* item { new QTreeWidgetItem( QStringList { url, node.value( "status" ).toString(), error } ) };
		item->setData( 0, Qt::UserRole, id );
		item->setToolTip( 0, url );
		item->setToolTip( 2, error );
		auto* parent { items.value( parent_id ) };
		if ( parent )
			parent->addChild( item );
		else
			m_url_tree->addTopLevelItem( item );

		addImportedRecords( *item, node.value( "imports" ).toArray() );
		if ( id > 0 )
			items.insert( id, item );
		else
			item->setExpanded( true );
	}

	for ( auto item : items ) item->setExpanded( !collapsed.contains( item->data( 0, Qt::UserRole ).toLongLong() ) );
	m_url_tree->verticalScrollBar()->setValue( scroll );
	m_url_tree->setUpdatesEnabled( true );
	m_displayed_urls = std::move( urls );
}

void SessionsWidget::clearStatus()
{
	m_status_label->setText( "Select a session to see its progress." );
	m_url_tree->clear();
	m_displayed_urls = QJsonArray {};
}

void SessionsWidget::updateButtons()
{
	const bool editable { selectedSession().has_value() && !selectedIsSubscription() };
	m_add_urls_button->setEnabled( editable );
	m_delete_button->setEnabled( editable );
}

void SessionsWidget::createSession()
{
	SessionUrlsDialog dialog { "New Download Session", true, this };
	if ( dialog.exec() != QDialog::Accepted ) return;

	auto selectCreated = [ this ]( QFuture< idhan::DownloadSessionSummary > future )
	{
		try
		{
			const auto session { future.result() };
			auto* item { createSessionItem( session ) };
			m_session_list->addItem( item );
			m_session_list->setCurrentItem( item );
			refreshList();
		}
		catch ( const std::exception& error )
		{
			showError( "create the session", error );
		}
	};

	idhan::IDHANClient::instance().createDownloadSession( dialog.name(), dialog.urls() ).then( this, selectCreated );
}

void SessionsWidget::addUrls()
{
	const auto session_id { selectedSession() };
	if ( !session_id.has_value() ) return;

	SessionUrlsDialog dialog { QString( "Add URLs to Session #%1" ).arg( *session_id ), false, this };
	if ( dialog.exec() != QDialog::Accepted ) return;

	auto reportQueued = [ this ]( QFuture< std::size_t > future )
	{
		try
		{
			future.waitForFinished();
			refreshStatus();
		}
		catch ( const std::exception& error )
		{
			showError( "add URLs", error );
		}
	};

	idhan::IDHANClient::instance().addDownloadSessionUrls( *session_id, dialog.urls() ).then( this, reportQueued );
}

void SessionsWidget::deleteSession()
{
	const auto session_id { selectedSession() };
	if ( !session_id.has_value() ) return;

	const auto answer { QMessageBox::question(
		this,
		"Delete Session",
		QString( "Delete download session #%1? Queued URLs that have not run are discarded." ).arg( *session_id ) ) };
	if ( answer != QMessageBox::Yes ) return;

	auto removeFromList = [ this ]( QFuture< void > future )
	{
		try
		{
			future.waitForFinished();
			refreshList();
		}
		catch ( const std::exception& error )
		{
			showError( "delete the session", error );
		}
	};

	idhan::IDHANClient::instance().deleteDownloadSession( *session_id ).then( this, removeFromList );
}

void SessionsWidget::showError( const QString& action, const std::exception& error )
{
	QMessageBox::warning( this, "Downloader", QString( "Failed to %1: %2" ).arg( action ).arg( error.what() ) );
}
