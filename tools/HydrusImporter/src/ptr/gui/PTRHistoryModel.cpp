#include "PTRHistoryModel.hpp"

#include <QLocale>

using idhan::hydrus::ptr::ImportStep;
using idhan::hydrus::ptr::PTRHistoryEntry;

PTRHistoryModel::PTRHistoryModel( QObject* parent ) : QAbstractTableModel( parent )
{}

int PTRHistoryModel::rowCount( const QModelIndex& parent ) const
{
	return parent.isValid() ? 0 : static_cast< int >( m_entries.size() );
}

int PTRHistoryModel::columnCount( const QModelIndex& parent ) const
{
	return parent.isValid() ? 0 : ColumnCount;
}

QVariant PTRHistoryModel::data( const QModelIndex& index, int role ) const
{
	if ( !index.isValid() || index.row() >= rowCount() ) return {};
	if ( role == Qt::TextAlignmentRole )
		return int( Qt::AlignVCenter | ( index.column() == Step ? Qt::AlignLeft : Qt::AlignRight ) );
	if ( role != Qt::DisplayRole && role != Qt::ToolTipRole ) return {};

	// Append in completion order and display the latest entry first.
	const auto& entry = m_entries[ m_entries.size() - 1 - static_cast< std::size_t >( index.row() ) ];
	const auto& stats = entry.stats;
	const auto number = []( qlonglong n ) { return QLocale().toString( n ); };
	const auto changes = [ & ]( int adds, int removes )
	{
		if ( role == Qt::ToolTipRole ) return tr( "%1 added, %2 removed" ).arg( number( adds ), number( removes ) );
		if ( !adds && !removes ) return QStringLiteral( "—" );
		if ( !removes ) return "+" + number( adds );
		if ( !adds ) return "−" + number( removes );
		return QString( "+%1  −%2" ).arg( number( adds ), number( removes ) );
	};
	switch ( index.column() )
	{
		case Step:
			if ( entry.step == ImportStep::Dictionary ) return tr( "Dictionary index" );
			if ( entry.step == ImportStep::Relationships ) return tr( "Relationships" );
			if ( entry.step == ImportStep::ChunkRemovals )
				return tr( "Chunk %1 deletions" ).arg( number( entry.update_index ) );
			return ( entry.step == ImportStep::Chunk ? tr( "Chunk %1" ) : tr( "Update %1" ) )
			    .arg( number( entry.update_index ) );
		case FileCount:
			return number( entry.file_count );
		case Records:
			return stats.records_created ? number( stats.records_created ) : QStringLiteral( "—" );
		case Tags:
			if ( role == Qt::ToolTipRole && entry.step == ImportStep::Dictionary )
				return tr( "Tag definitions indexed locally" );
			if ( role == Qt::ToolTipRole && entry.step != ImportStep::Update )
				return tr( "%1 distinct tags, %2 reused from cache" )
				    .arg( number( stats.tag_count ), number( stats.tags_reused ) );
			return stats.tag_count ? number( stats.tag_count ) : QStringLiteral( "—" );
		case Mappings:
			return changes( stats.mappings_added, stats.mappings_removed );
		case Parents:
			return changes( stats.parents_added, stats.parents_removed );
		case Aliases:
			return changes( stats.aliases_added, stats.aliases_removed );
		default:
			return {};
	}
}

QVariant PTRHistoryModel::headerData( int section, Qt::Orientation orientation, int role ) const
{
	if ( orientation != Qt::Horizontal ) return {};
	if ( role == Qt::TextAlignmentRole )
		return int( Qt::AlignVCenter | ( section == Step ? Qt::AlignLeft : Qt::AlignRight ) );
	if ( role == Qt::ToolTipRole && section == Tags )
		return tr( "Tags indexed or referenced in this step, including cached tags" );
	if ( role != Qt::DisplayRole ) return {};
	switch ( section )
	{
		case Step:
			return tr( "Step" );
		case FileCount:
			return tr( "Files" );
		case Records:
			return tr( "Records" );
		case Tags:
			return tr( "Tags" );
		case Mappings:
			return tr( "Mappings" );
		case Parents:
			return tr( "Parents" );
		case Aliases:
			return tr( "Aliases" );
		default:
			return {};
	}
}

void PTRHistoryModel::addEntry( const PTRHistoryEntry& entry )
{
	beginInsertRows( QModelIndex(), 0, 0 );
	m_entries.push_back( entry );
	endInsertRows();
}

void PTRHistoryModel::clear()
{
	if ( m_entries.empty() ) return;
	beginResetModel();
	m_entries.clear();
	endResetModel();
}
