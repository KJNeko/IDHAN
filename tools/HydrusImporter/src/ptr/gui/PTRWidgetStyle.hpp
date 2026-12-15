#pragma once
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>

namespace ptrui
{
inline QString number( qlonglong value )
{
	return QLocale().toString( value );
}

inline QString progressText( int done, int total )
{
	if ( !total ) return QStringLiteral( "—" );
	return QString( "%1 / %2    %3%" ).arg( number( done ), number( total ) ).arg( 100LL * done / total );
}

inline void emphasize( QLabel* label, int extraPoints )
{
	auto font = label->font();
	font.setWeight( QFont::DemiBold );
	if ( font.pointSizeF() > 0 )
		font.setPointSizeF( font.pointSizeF() + extraPoints );
	else
		font.setPixelSize( font.pixelSize() + extraPoints );
	label->setFont( font );
}

inline QString durationText( qint64 seconds )
{
	return QStringLiteral( "%1:%2:%3" )
	    .arg( seconds / 3600 )
	    .arg( seconds / 60 % 60, 2, 10, QChar( '0' ) )
	    .arg( seconds % 60, 2, 10, QChar( '0' ) );
}

inline void apply( QWidget* widget, QPushButton* primary, QLabel* status )
{
	primary->setProperty( "primary", true );
	status->setTextFormat( Qt::PlainText );
	emphasize( status, 2 );
	for ( auto* button : widget->findChildren< QToolButton* >() )
	{
		if ( button->objectName().startsWith( "select" ) )
			button->setIcon( widget->style()->standardIcon( QStyle::SP_DirOpenIcon ) );
	}
	widget->setStyleSheet( R"(
 QFrame[card="true"], QFrame#progressPanel, QFrame#recordsPanel, QFrame#mappingsPanel, QFrame#parentsPanel, QFrame#aliasesPanel {
   background: palette(base); border: 1px solid palette(midlight); border-radius: 7px;
 }
 QFrame#progressPanel { border-left: 4px solid palette(highlight); }
 QProgressBar { background: palette(midlight); min-height: 8px; max-height: 8px; border: none; border-radius: 3px; }
 QProgressBar::chunk { background: palette(highlight); border-radius: 3px; }
 QPushButton { padding: 6px 16px; border-radius: 5px; border: 1px solid palette(mid); }
 QPushButton[primary="true"]:enabled { background: palette(highlight); color: palette(highlighted-text); border-color: palette(highlight); }
 QPushButton:hover { border-color: palette(text); }
 QPushButton:pressed { padding-top: 7px; padding-bottom: 5px; }
 QLineEdit { padding: 4px; }
 QLabel#emptyHistory, QTableView { background: palette(base); border: 1px solid palette(midlight); border-radius: 5px; }
 QHeaderView::section { background: palette(alternate-base); padding: 7px; border: none; border-bottom: 1px solid palette(mid); }
 QTableView::item { padding: 0px 5px; }
 )" );
}
} // namespace ptrui
