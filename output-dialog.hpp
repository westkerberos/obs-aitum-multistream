#pragma once

#include <QDialog>
#include <QWidget>
#include <QStackedWidget>
#include <QToolButton>
#include <QComboBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QString>
#include "obs-data.h"
#include <cstdint>

class OutputDialog : public QDialog {
	Q_OBJECT
private:
	QWidget *WizardServicePage();

	QToolButton *selectionButton(std::string title, QIcon icon, int selectionStep);

	QWidget *WizardInfoKick(bool edit = false);
	QWidget *WizardInfoYouTube(bool edit = false);
	QWidget *WizardInfoTwitter(bool edit = false);
	QWidget *WizardInfoUnknown(bool edit = false);
	QWidget *WizardInfoTwitch(bool edit = false);
	QWidget *WizardInfoVimeo(bool edit = false);
	QWidget *WizardInfoTikTok(bool edit = false);
	QWidget *WizardInfoFacebook(bool edit = false);
	QWidget *WizardInfoInstagram(bool edit = false);

	// Platform icons
	QIcon platformIconTwitch = QIcon(":/aitum/media/twitch.png");
	QIcon platformIconYouTube = QIcon(":/aitum/media/youtube.png");
	QIcon platformIconKick = QIcon(":/aitum/media/kick.png");
	QIcon platformIconTikTok = QIcon(":/aitum/media/tiktok.png");
	QIcon platformIconTwitter = QIcon(":/aitum/media/twitter.png");
	QIcon platformIconVimeo = QIcon(":/aitum/media/vimeo.png");
	QIcon platformIconFacebook = QIcon(":/aitum/media/facebook.png");
	QIcon platformIconUnknown = QIcon(":/aitum/media/unknown.png");

	obs_data_array_t *servicesData;

	void resetOutputs();
	void acceptOutputs();
	void validateOutputs(QPushButton *confirmButton);

	// Generators
	QLineEdit *generateOutputNameField(std::string text, QPushButton *confirmButton, bool edit = false);
	QLineEdit *generateOutputServerField(QPushButton *confirmButton, bool locked, bool edit = false);
	QComboBox *generateOutputServerCombo(std::string service, QPushButton *confirmButton, bool edit = false);
	QLineEdit *generateOutputKeyField(QPushButton *confirmButton, bool edit = false);
	QHBoxLayout *generateWizardButtonLayout(QPushButton *confirmButton, QPushButton *serviceButton, bool edit);
	QPushButton *generateBackButton();

	obs_data_t *getService(std::string serviceName);

	QStackedWidget *stackedWidget;
	QStringList otherNames;
	bool verticalCanvasTarget = false;
	bool tiktokTarget = false;
	bool instagramTarget = false;
	bool twitchEnhancedBroadcasting = false;
	QString twitchEbcPreset = QStringLiteral("auto");
	bool instagramEbcReuse = false;
	bool instagramOriginalSharedEncoder = true;
	QString instagramEbcOutputName;
	int instagramEbcVideoIndex = -1;
	uint32_t instagramEbcWidth = 0;
	uint32_t instagramEbcHeight = 0;
	uint32_t instagramEbcFpsNum = 0;
	uint32_t instagramEbcFpsDen = 0;
	obs_data_t *tiktokSettings = nullptr;

	bool ConfigureVerticalTikTok(QWidget *parent);
	QWidget *WizardInfoVerticalTikTok(bool edit = false);

public:
	OutputDialog(QDialog *parent, QStringList otherNames, bool verticalCanvasTarget = false);
	OutputDialog(QDialog *parent, QString name, QString server, QString key, QStringList otherNames,
		     bool verticalCanvasTarget = false, obs_data_t *settings = nullptr);
	~OutputDialog();

	QString outputName;
	QString outputServer;
	QString outputKey;
	bool IsVerticalTikTokTarget() const { return verticalCanvasTarget && tiktokTarget && !instagramTarget; }
	bool IsVerticalInstagramTarget() const { return verticalCanvasTarget && instagramTarget; }
	bool TwitchEnhancedBroadcastingEnabled() const { return twitchEnhancedBroadcasting; }
	QString TwitchEbcPreset() const { return twitchEbcPreset; }
	obs_data_t *TikTokSettings() const { return tiktokSettings; }
	bool InstagramEbcReuseEnabled() const { return instagramEbcReuse; }
	bool InstagramOriginalSharedEncoderEnabled() const { return instagramOriginalSharedEncoder; }
	QString InstagramEbcOutputName() const { return instagramEbcOutputName; }
	int InstagramEbcVideoIndex() const { return instagramEbcVideoIndex; }
	uint32_t InstagramEbcWidth() const { return instagramEbcWidth; }
	uint32_t InstagramEbcHeight() const { return instagramEbcHeight; }
	uint32_t InstagramEbcFpsNum() const { return instagramEbcFpsNum; }
	uint32_t InstagramEbcFpsDen() const { return instagramEbcFpsDen; }
};

