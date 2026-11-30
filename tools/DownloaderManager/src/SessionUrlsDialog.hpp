#pragma once

#include <QDialog>
#include <QStringList>

class QDialogButtonBox;
class QLineEdit;
class QPlainTextEdit;

class SessionUrlsDialog final : public QDialog
{
	Q_OBJECT

	QLineEdit* m_name { nullptr };
	QPlainTextEdit* m_urls;
	QDialogButtonBox* m_buttons;

	void updateAcceptButton();

  public:

	Q_DISABLE_COPY_MOVE( SessionUrlsDialog )

	SessionUrlsDialog( const QString& title, bool ask_name, QWidget* parent = nullptr );

	QString name() const;
	QStringList urls() const;
};
