#include "output-dialog.hpp"

#include "obs-module.h"
#include "stream-key-input.hpp"
#include "util/platform.h"
#include <obs-frontend-api.h>
#include <obs.h>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantMap>
#include <media-io/video-io.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr const char *kInstagramEbcOutputPrefix = "aitum_multi_ebc_output_";

struct InstagramEbcTrack {
	QString outputName;
	int index = -1;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t fpsNum = 0;
	uint32_t fpsDen = 0;
};

static bool IsInstagramDestination(const QString &server, const QString &name)
{
	return server.contains(QStringLiteral("instagram.com"), Qt::CaseInsensitive) ||
	       name.contains(QStringLiteral("instagram"), Qt::CaseInsensitive);
}

static QString FormatInstagramTrackFps(uint32_t numerator, uint32_t denominator)
{
	if (!denominator)
		return QStringLiteral("FPS desconocidos");
	const double fps = static_cast<double>(numerator) / denominator;
	const double rounded = std::round(fps);
	if (std::fabs(fps - rounded) < 0.05)
		return QStringLiteral("%1 FPS").arg(static_cast<int>(rounded));
	return QStringLiteral("%1 FPS").arg(fps, 0, 'f', 2);
}

static bool EnumerateInstagramEbcOutput(void *opaque, obs_output_t *output)
{
	auto *tracks = static_cast<std::vector<InstagramEbcTrack> *>(opaque);
	const char *outputName = obs_output_get_name(output);
	if (!outputName || std::strncmp(outputName, kInstagramEbcOutputPrefix,
					 std::strlen(kInstagramEbcOutputPrefix)) != 0 ||
	    !obs_output_active(output))
		return true;

	const QString ebcName = QString::fromUtf8(outputName + std::strlen(kInstagramEbcOutputPrefix));
	for (size_t index = 0; index < MAX_OUTPUT_VIDEO_ENCODERS; ++index) {
		obs_encoder_t *encoder = obs_output_get_video_encoder2(output, index);
		if (!encoder)
			continue;

		const uint32_t width = obs_encoder_get_width(encoder);
		const uint32_t height = obs_encoder_get_height(encoder);
		video_t *parentVideo = obs_encoder_parent_video(encoder);
		if (!parentVideo)
			parentVideo = obs_encoder_video(encoder);
		const struct video_output_info *videoInfo = parentVideo ? video_output_get_info(parentVideo) : nullptr;
		if (!width || !height || !videoInfo || !videoInfo->fps_num || !videoInfo->fps_den)
			continue;

		const uint32_t divisor = (std::max)(1U, obs_encoder_get_frame_rate_divisor(encoder));
		const uint64_t fpsDen = static_cast<uint64_t>(videoInfo->fps_den) * divisor;
		if (fpsDen > UINT32_MAX)
			continue;

		InstagramEbcTrack track;
		track.outputName = ebcName;
		track.index = static_cast<int>(index);
		track.width = width;
		track.height = height;
		track.fpsNum = videoInfo->fps_num;
		track.fpsDen = static_cast<uint32_t>(fpsDen);
		tracks->push_back(track);
	}
	return true;
}

static std::vector<InstagramEbcTrack> GetActiveInstagramEbcTracks()
{
	std::vector<InstagramEbcTrack> tracks;
	obs_enum_outputs(EnumerateInstagramEbcOutput, &tracks);
	std::stable_sort(tracks.begin(), tracks.end(), [](const InstagramEbcTrack &left,
							 const InstagramEbcTrack &right) {
		auto score = [](const InstagramEbcTrack &track) {
			const double fps = track.fpsDen
					   ? static_cast<double>(track.fpsNum) / track.fpsDen
					   : 0.0;
			if (track.width == 720 && track.height == 1280 && std::fabs(fps - 60.0) < 0.1)
				return 0;
			if (track.width == 720 && track.height == 1280 && std::fabs(fps - 30.0) < 0.1)
				return 1;
			if (track.height > track.width)
				return 2;
			return 3;
		};
		return score(left) < score(right);
	});
	return tracks;
}

static QVariantMap InstagramEbcTrackData(const InstagramEbcTrack &track)
{
	QVariantMap data;
	data.insert(QStringLiteral("valid"), true);
	data.insert(QStringLiteral("output_name"), track.outputName);
	data.insert(QStringLiteral("video_index"), track.index);
	data.insert(QStringLiteral("width"), static_cast<int>(track.width));
	data.insert(QStringLiteral("height"), static_cast<int>(track.height));
	data.insert(QStringLiteral("fps_num"), static_cast<int>(track.fpsNum));
	data.insert(QStringLiteral("fps_den"), static_cast<int>(track.fpsDen));
	return data;
}

static QString InstagramEbcTrackLabel(const InstagramEbcTrack &track)
{
	return QStringLiteral("%1 — Pista %2 — %3×%4 — %5")
		.arg(track.outputName)
		.arg(track.index + 1)
		.arg(track.width)
		.arg(track.height)
		.arg(FormatInstagramTrackFps(track.fpsNum, track.fpsDen));
}
} // namespace

// Reset output values, e.g. when user hits the back button
void OutputDialog::resetOutputs()
{
	outputName = QString("");
	outputServer = QString("");
	outputKey = QString("");
}

// For when we're done
void OutputDialog::acceptOutputs()
{
	accept();
}

// For validating the current values and then updating the confirm button state
void OutputDialog::validateOutputs(QPushButton *confirmButton)
{

	if (outputName.isEmpty() || otherNames.contains(outputName)) {
		confirmButton->setEnabled(false);
		return;
	}

	const QString method = tiktokSettings
		? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method"))
		: QString();
	const bool dynamicTikTok = verticalCanvasTarget && tiktokTarget &&
		!method.isEmpty() && method != "custom";
	const bool keylessProtocol = outputServer.contains("whip", Qt::CaseInsensitive) ||
		outputServer.startsWith("srt://", Qt::CaseInsensitive) ||
		outputServer.startsWith("rist://", Qt::CaseInsensitive);
	const bool validServer = !outputServer.isEmpty();
	const bool validKey = !outputKey.isEmpty() || keylessProtocol;

	confirmButton->setEnabled(dynamicTikTok || (validServer && validKey));
}

// Helper for generating info QLabels
QLabel *generateInfoLabel(std::string text)
{
	auto label = new QLabel;
	label->setTextFormat(Qt::RichText);
	label->setOpenExternalLinks(true);
	label->setText(QString::fromUtf8(obs_module_text(text.c_str())));
	label->setWordWrap(true);
	label->setAlignment(Qt::AlignTop);

	return label;
}

// Helper for generating form QLabels
QLabel *generateFormLabel(std::string text)
{
	auto label = new QLabel(QString::fromUtf8(obs_module_text(text.c_str())));
	label->setStyleSheet("font-weight: bold;");

	return label;
}

// Helper for generating output name field
QLineEdit *OutputDialog::generateOutputNameField(std::string text, QPushButton *confirmButton, bool edit)
{
	auto field = new QLineEdit;
	field->setText(QString::fromUtf8(obs_module_text(text.c_str())));
	field->setStyleSheet("padding: 4px 8px;");

	if (edit) { // edit mode, set field value from output value
		field->setText(outputName);
	}

	connect(field, &QLineEdit::textEdited, [this, field, confirmButton] {
		outputName = field->text();
		validateOutputs(confirmButton);
	});

	return field;
}

// Helper for generating output server field
QLineEdit *OutputDialog::generateOutputServerField(QPushButton *confirmButton, bool locked, bool edit)
{
	auto field = new QLineEdit;
	field->setStyleSheet("padding: 4px 8px;");
	field->setDisabled(locked);

	if (edit) { // edit mode, set field value from output value
		field->setText(outputServer);
	}

	if (!locked) {
		connect(field, &QLineEdit::textEdited, [this, field, confirmButton] {
			outputServer = field->text();
			validateOutputs(confirmButton);
		});
	}

	return field;
}

// Helper for generating QComboBoxes for server selection
QComboBox *OutputDialog::generateOutputServerCombo(std::string service, QPushButton *confirmButton, bool edit)
{
	auto combo = new QComboBox;
	combo->setMinimumHeight(30);
	combo->setStyleSheet("padding: 4px 8px;");

	obs_data_t *rawOptions = nullptr;

	if (service == "Twitch") {
		auto twitch_cache = obs_module_get_config_path(obs_get_module("rtmp-services"), "twitch_ingests.json");
		if (twitch_cache) {
			auto json = obs_data_create_from_json_file(twitch_cache);
			bfree(twitch_cache);
			combo->addItem(QString::fromUtf8(obs_frontend_get_locale_string("Default")),
				       QString::fromUtf8("rtmp://live.twitch.tv/app"));
			auto ingests = obs_data_get_array(json, "ingests");
			obs_data_array_enum(
				ingests,
				[](obs_data_t *ingest_data, void *param) {
					auto c = (QComboBox *)param;
					auto url = QString::fromUtf8(obs_data_get_string(ingest_data, "url_template"));
					url.replace(QString::fromUtf8("/{stream_key}"), QString::fromUtf8(""));
					c->addItem(QString::fromUtf8(obs_data_get_string(ingest_data, "name")), url);
				},
				combo);
			obs_data_array_release(ingests);
			obs_data_release(json);
		}
	} else if (service == "Twitter") {
		combo->addItem(QString::fromUtf8(obs_frontend_get_locale_string("Default")),
			       QString::fromUtf8("rtmps://a.live.x.com/x"));
		//rawOptions = getService("X");
	}

	if (!rawOptions) {
		rawOptions = getService(service);
	}

	// turn raw options into actual selectable options
	if (rawOptions != nullptr) {
		auto servers = obs_data_get_array(rawOptions, "servers");
		auto totalServers = obs_data_array_count(servers);

		for (size_t idx = 0; idx < totalServers; idx++) {
			auto item = obs_data_array_item(servers, idx);
			auto name = obs_data_get_string(item, "name");
			auto url = obs_data_get_string(item, "url");
			combo->addItem(name, url);
		}
	}

	// If we're edit, look up the current value for outputServer and try to set the index
	if (edit) {
		auto selectionIndex = combo->findData(outputServer);
		//		blog(LOG_WARNING, "[Aitum Multistream] edit selection %i for value %s", selectionIndex, outputServer.toStdString().c_str());
		if (selectionIndex != -1) {
			combo->setCurrentIndex(selectionIndex);
		}
	}

	// Hook event up after
	connect(combo, &QComboBox::currentIndexChanged, [this, combo, confirmButton] {
		outputServer = combo->currentData().toString();
		validateOutputs(confirmButton);
	});

	// Set default value for server
	//	outputServer = combo->currentData().toString();

	return combo;
}

// Helper for generating output key field
QLineEdit *OutputDialog::generateOutputKeyField(QPushButton *confirmButton, bool edit)
{
	auto field = new StreamKeyInput;
	field->setStyleSheet("padding: 4px 8px;");

	if (edit) { // edit mode, set field value from output value
		field->setText(outputKey);
	}

	// Immediately hide
	field->setEchoMode(StreamKeyInput::EchoMode::Password);

	// On focus, show field
	connect(field, &StreamKeyInput::focusGained, [this, field] { field->setEchoMode(StreamKeyInput::EchoMode::Normal); });

	// On blur, hide field
	connect(field, &StreamKeyInput::focusLost, [this, field] { field->setEchoMode(StreamKeyInput::EchoMode::Password); });

	connect(field, &QLineEdit::textEdited, [this, field, confirmButton] {
		outputKey = field->text();
		validateOutputs(confirmButton);
	});

	return field;
}

// Helper for generating wizard button layout
QHBoxLayout *OutputDialog::generateWizardButtonLayout(QPushButton *confirmButton, QPushButton *serviceButton, bool edit)
{
	auto layout = new QHBoxLayout;
	layout->setSpacing(0);
	layout->setContentsMargins(0, 0, 0, 0);

	if (!edit && serviceButton != nullptr) { // Not edit mode and we have a service (back) button
		layout->addWidget(serviceButton, 1);
		layout->addStretch(1);

		layout->addWidget(confirmButton, 0, Qt::AlignRight);
	} else { // edit mode, push the button to the right
		layout->addWidget(confirmButton, 0, Qt::AlignRight);
	}

	return layout;
}

// Helper for generating QPushButtons w/ style
QPushButton *generateButton(QString text)
{
	auto button = new QPushButton;
	button->setText(text);
	button->setStyleSheet("padding: 4px 12px;");
	button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

	return button;
}

// Helper for generating back button
QPushButton *OutputDialog::generateBackButton()
{
	auto button = generateButton(QString("< Back"));

	connect(button, &QPushButton::clicked, [this] {
		stackedWidget->setCurrentIndex(0);
		resetOutputs();
	});

	return button;
}

QToolButton *OutputDialog::selectionButton(std::string title, QIcon icon, int selectionStep)
{
	auto button = new QToolButton;

	button->setText(QString::fromUtf8(title));
	button->setIcon(icon);
	button->setIconSize(QSize(32, 32));
	button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
	button->setStyleSheet(
		"min-width: 110px; max-width: 110px; min-height: 90px; max-height: 90px; padding-top: 16px; font-weight: bold;");

	connect(button, &QPushButton::clicked, [this, selectionStep] {
		if (verticalCanvasTarget) {
			tiktokTarget = selectionStep == 7;
			instagramTarget = selectionStep == 9;
			if (instagramTarget) {
				// New Instagram destinations default to the negotiated Twitch
				// track selector. The user can explicitly switch to the original
				// shared Vertical Canvas encoder in the next page.
				instagramEbcReuse = true;
				instagramOriginalSharedEncoder = false;
			}
		}
		stackedWidget->setCurrentIndex(selectionStep);
	});

	return button;
}

// Gets a service from the service array matched by name
obs_data_t *OutputDialog::getService(std::string serviceName)
{
	auto total = obs_data_array_count(servicesData);

	for (size_t idx = 0; idx < total; idx++) {
		auto item = obs_data_array_item(servicesData, idx);
		//		blog(LOG_WARNING, "[Aitum Multistream] %s", obs_data_get_string(item, "name"));

		if (serviceName == obs_data_get_string(item, "name")) {
			return item;
		}
	}

	return nullptr;
}

OutputDialog::OutputDialog(QDialog *parent, QStringList _otherNames, bool _verticalCanvasTarget)
	: QDialog(parent), otherNames(_otherNames), verticalCanvasTarget(_verticalCanvasTarget)
{
	// Load the services from rtmp-services plugin
	auto servicesPath = obs_module_get_config_path(obs_get_module("rtmp-services"), "services.json");
	auto absolutePath = os_get_abs_path_ptr(servicesPath);
	auto allData = obs_data_create_from_json_file(absolutePath);

	servicesData = obs_data_get_array(allData, "services");

	bfree(allData);
	bfree(servicesPath);
	bfree(absolutePath);

	// Blank info
	resetOutputs();
	if (verticalCanvasTarget) {
		tiktokSettings = obs_data_create();
	}

	//
	setModal(true);
	setContentsMargins(0, 0, 0, 0);
	setFixedSize(650, verticalCanvasTarget ? 560 : 470);

	stackedWidget = new QStackedWidget;

	stackedWidget->setStyleSheet("padding: 0px; margin: 0px;");

	// Service selection page
	stackedWidget->addWidget(WizardServicePage());

	// Pages for each service
	stackedWidget->addWidget(WizardInfoKick());
	stackedWidget->addWidget(WizardInfoYouTube());
	stackedWidget->addWidget(WizardInfoTwitter());
	stackedWidget->addWidget(WizardInfoUnknown());
	stackedWidget->addWidget(WizardInfoTwitch());
	stackedWidget->addWidget(WizardInfoVimeo());
	stackedWidget->addWidget(WizardInfoTikTok());
	stackedWidget->addWidget(WizardInfoFacebook());
	stackedWidget->addWidget(WizardInfoInstagram());

	stackedWidget->setCurrentIndex(0);

	stackedWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	setWindowTitle(obs_module_text("NewOutputWindowTitle"));

	auto stackedLayout = new QVBoxLayout;
	stackedLayout->setContentsMargins(0, 0, 0, 0);
	stackedLayout->addWidget(stackedWidget, 1);

	setLayout(stackedLayout);
	show();
}

// Edit mode
OutputDialog::OutputDialog(QDialog *parent, QString name, QString server, QString key, QStringList _otherNames,
				   bool _verticalCanvasTarget, obs_data_t *existingSettings)
	: QDialog(parent),
	  otherNames(_otherNames),
	  verticalCanvasTarget(_verticalCanvasTarget)
{

	// Load the services from rtmp-services plugin
	auto module = obs_get_module("rtmp-services");
	auto servicesPath = module ? obs_module_get_config_path(module, "services.json") : nullptr;
	auto absolutePath = servicesPath ? os_get_abs_path_ptr(servicesPath) : nullptr;
	auto allData = absolutePath ? obs_data_create_from_json_file(absolutePath) : nullptr;

	servicesData = obs_data_get_array(allData, "services");

	obs_data_release(allData);
	bfree(servicesPath);
	bfree(absolutePath);

	// Blank info
	resetOutputs();

	// Set info from constructor
	outputName = name;
	outputServer = server;
	outputKey = key;
	twitchEnhancedBroadcasting = existingSettings && obs_data_get_bool(existingSettings, "twitch_enhanced_broadcasting");
	if (existingSettings) {
		instagramEbcReuse = obs_data_get_bool(existingSettings, "instagram_ebc_reuse");
		// Preserve the pre-feature Instagram route for existing destinations:
		// it reused OBS's active main encoder rather than a per-destination encoder.
		instagramOriginalSharedEncoder = obs_data_has_user_value(existingSettings, "instagram_original_shared_encoder")
			? obs_data_get_bool(existingSettings, "instagram_original_shared_encoder")
			: !instagramEbcReuse;
		instagramEbcOutputName = QString::fromUtf8(obs_data_get_string(existingSettings, "instagram_ebc_output_name"));
		instagramEbcVideoIndex = static_cast<int>(obs_data_get_int(existingSettings, "instagram_ebc_video_index"));
		instagramEbcWidth = static_cast<uint32_t>(obs_data_get_int(existingSettings, "instagram_ebc_width"));
		instagramEbcHeight = static_cast<uint32_t>(obs_data_get_int(existingSettings, "instagram_ebc_height"));
		instagramEbcFpsNum = static_cast<uint32_t>(obs_data_get_int(existingSettings, "instagram_ebc_fps_num"));
		instagramEbcFpsDen = static_cast<uint32_t>(obs_data_get_int(existingSettings, "instagram_ebc_fps_den"));
	}
	if (existingSettings) {
		const QString savedPreset = QString::fromUtf8(obs_data_get_string(existingSettings, "twitch_ebc_preset"));
		if (savedPreset == QStringLiteral("auto") || savedPreset == QStringLiteral("p1") ||
		    savedPreset == QStringLiteral("p2") || savedPreset == QStringLiteral("p3") ||
		    savedPreset == QStringLiteral("p4") || savedPreset == QStringLiteral("p5") ||
		    savedPreset == QStringLiteral("p6") || savedPreset == QStringLiteral("p7")) {
			twitchEbcPreset = savedPreset;
		}
	}
	if (verticalCanvasTarget) {
		tiktokSettings = obs_data_create();
		if (existingSettings)
			obs_data_apply(tiktokSettings, existingSettings);
		tiktokTarget = obs_data_get_bool(tiktokSettings, "tiktok_target") ||
			obs_data_has_user_value(tiktokSettings, "tiktok_method") ||
			server.contains("tiktokcdn-", Qt::CaseInsensitive) ||
			server.contains("tiktok", Qt::CaseInsensitive) ||
			name.contains("tiktok", Qt::CaseInsensitive);
		instagramTarget = obs_data_get_bool(tiktokSettings, "instagram_target") ||
			IsInstagramDestination(server, name);
		if (instagramTarget)
			tiktokTarget = false;
	}

	//
	setModal(true);
	setContentsMargins(0, 0, 0, 0);
	setFixedSize(650, verticalCanvasTarget ? 560 : 470);

	auto layout = new QVBoxLayout();

	// Add the appropriate page to the layout based upon the server URL.
	// A native TikTok target can use a placeholder RTMP URL, so identify it from
	// the settings marker rather than trying to infer its provider from the URL.
	if (verticalCanvasTarget && instagramTarget) {
		layout->addWidget(WizardInfoInstagram(true));
	} else if (verticalCanvasTarget && tiktokTarget) {
		layout->addWidget(WizardInfoTikTok(true));
	} else if (outputServer.contains(QString::fromUtf8("ingest.global-contribute.live-video.net")) ||
	    outputServer.contains(QString::fromUtf8(".contribute.live-video.net")) ||
	    outputServer.contains(QString::fromUtf8(".twitch.tv"))) { // twitch
		layout->addWidget(WizardInfoTwitch(true));
	} else if (outputServer.contains(QString::fromUtf8(".youtube.com"))) { // youtube
		layout->addWidget(WizardInfoYouTube(true));
	} else if (outputServer.contains(QString::fromUtf8("fa723fc1b171.global-contribute.live-video.net"))) { // kick
		layout->addWidget(WizardInfoKick(true));
	} else if (outputServer.contains(QString::fromUtf8(".tiktokcdn-"))) { // tiktok
		layout->addWidget(WizardInfoTikTok(true));
	} else if (outputServer.contains(QString::fromUtf8(".pscp.tv")) ||
		   outputServer.contains(QString::fromUtf8(".live.x.com"))) { // twitter
		layout->addWidget(WizardInfoTwitter(true));
	} else if (outputServer.contains(QString::fromUtf8(".fbcdn.net")) ||
		   outputServer.contains(QString::fromUtf8(".facebook.com"))) { // facebook
		layout->addWidget(WizardInfoFacebook(true));
	} else { // unknown
		layout->addWidget(WizardInfoUnknown(true));
	}

	setLayout(layout);

	setWindowTitle(obs_module_text("EditOutputWindowTitle"));

	show();
}

OutputDialog::~OutputDialog()
{
	obs_data_array_release(servicesData);
	if (tiktokSettings)
		obs_data_release(tiktokSettings);
}

QWidget *OutputDialog::WizardServicePage()
{
	auto page = new QWidget(this);
	auto pageLayout = new QVBoxLayout;
	pageLayout->setAlignment(Qt::AlignTop);

	auto description = new QLabel(QString::fromUtf8(obs_module_text("NewOutputSelectService")));
	description->setWordWrap(true);
	description->setStyleSheet("margin-bottom: 20px;");
	pageLayout->addWidget(description);

	// layout for service selection
	auto selectionLayout = new QVBoxLayout;
	selectionLayout->setAlignment(Qt::AlignCenter);

	auto spacerTest = new QSpacerItem(20, 45, QSizePolicy::Fixed, QSizePolicy::Fixed);

	pageLayout->addSpacerItem(spacerTest);

	// row 1
	auto rowOne = new QHBoxLayout;

	rowOne->addWidget(selectionButton("Twitch", platformIconTwitch, 5));
	rowOne->addWidget(selectionButton("YouTube", platformIconYouTube, 2));
	rowOne->addWidget(selectionButton("TikTok", platformIconTikTok, 7));
	rowOne->addWidget(selectionButton("Facebook", platformIconFacebook, 8));

	selectionLayout->addLayout(rowOne);

	// row 2
	auto rowTwo = new QHBoxLayout;

	rowTwo->addWidget(selectionButton("X (Twitter)", platformIconTwitter, 3));
	rowTwo->addWidget(selectionButton("Kick", platformIconKick, 1));
	rowTwo->addWidget(selectionButton("Vimeo", platformIconVimeo, 6));
	rowTwo->addWidget(selectionButton(obs_module_text("OtherService"), platformIconUnknown, 4));

	selectionLayout->addLayout(rowTwo);

	if (verticalCanvasTarget) {
		auto rowThree = new QHBoxLayout;
		rowThree->addWidget(selectionButton("Instagram", platformIconUnknown, 9));
		selectionLayout->addLayout(rowThree);
	}

	//
	pageLayout->addLayout(selectionLayout);
	page->setLayout(pageLayout);

	return page;
}

QWidget *OutputDialog::WizardInfoKick(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text(edit ? "KickServiceInfoEdit" : "KickServiceInfo")));
	title->setWordWrap(true);
	title->setTextFormat(Qt::RichText);
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("KickOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server field
	auto serverSelection = generateOutputServerField(confirmButton, true, edit);
	serverSelection->setText("rtmps://fa723fc1b171.global-contribute.live-video.net");
	formLayout->addRow(generateFormLabel("KickServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("KickServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("KickStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("KickStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 1) {
					outputName = outputNameField->text();
					outputServer = serverSelection->text();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

QWidget *OutputDialog::WizardInfoYouTube(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("YouTubeServiceInfo")));
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("YouTubeOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server selection
	auto serverSelection = generateOutputServerCombo("YouTube - RTMPS", confirmButton, edit);
	formLayout->addRow(generateFormLabel("YouTubeServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("YouTubeServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("YouTubeStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("YouTubeStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 2) {
					outputName = outputNameField->text();
					outputServer = serverSelection->currentData().toString();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

QWidget *OutputDialog::WizardInfoTwitter(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("TwitterServiceInfo")));
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("TwitterOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server selection
	auto serverSelection = generateOutputServerCombo("Twitter", confirmButton, edit);
	formLayout->addRow(generateFormLabel("TwitterServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("TwitterServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("TwitterStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("TwitterStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 3) {
					outputName = outputNameField->text();
					outputServer = serverSelection->currentData().toString();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

QWidget *OutputDialog::WizardInfoUnknown(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("CustomServiceInfo")));
	title->setWordWrap(true);
	title->setTextFormat(Qt::RichText);
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("CustomOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server field
	auto serverSelection = generateOutputServerField(confirmButton, false, edit);
	formLayout->addRow(generateFormLabel("CustomServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("CustomServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("CustomStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("CustomStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// Confirm the generic custom RTMP destination.
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 4) {
					outputName = outputNameField->text();
					outputServer = serverSelection->text();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}


QWidget *OutputDialog::WizardInfoInstagram(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(10);

	auto title = new QLabel(QString::fromUtf8(obs_module_text(edit ? "InstagramServiceInfoEdit" : "InstagramServiceInfo")));
	title->setWordWrap(true);
	pageLayout->addWidget(title);

	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(10);

	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));
	auto outputNameField = generateOutputNameField("InstagramOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	auto serverSelection = generateOutputServerField(confirmButton, false, edit);
	formLayout->addRow(generateFormLabel("CustomServer"), serverSelection);
	formLayout->addWidget(generateInfoLabel("CustomServerInfo"));

	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("CustomStreamKey"), outputKeyField);
	formLayout->addWidget(generateInfoLabel("CustomStreamKeyInfo"));

	auto modeCombo = new QComboBox(page);
	modeCombo->setMinimumHeight(30);
	modeCombo->setStyleSheet("padding: 4px 8px;");
	modeCombo->addItem(QString::fromUtf8(obs_module_text("InstagramEncoderModeEbc")), QStringLiteral("ebc"));
	modeCombo->addItem(QString::fromUtf8(obs_module_text("InstagramEncoderModeMain")), QStringLiteral("original"));
	modeCombo->setCurrentIndex(instagramEbcReuse ? 0 : 1);
	formLayout->addRow(generateFormLabel("InstagramEncoderMode"), modeCombo);

	auto trackRow = new QWidget(page);
	auto trackLayout = new QHBoxLayout(trackRow);
	trackLayout->setContentsMargins(0, 0, 0, 0);
	auto trackCombo = new QComboBox(trackRow);
	trackCombo->setMinimumHeight(30);
	trackCombo->setStyleSheet("padding: 4px 8px;");
	auto refreshButton = new QPushButton(QString::fromUtf8(obs_module_text("InstagramEbcRefresh")), trackRow);
	trackLayout->addWidget(trackCombo, 1);
	trackLayout->addWidget(refreshButton);
	formLayout->addRow(generateFormLabel("InstagramEbcVideoSource"), trackRow);

	auto trackInfo = new QLabel(page);
	trackInfo->setWordWrap(true);
	formLayout->addRow(QString(), trackInfo);

	auto originalInfo = new QLabel(page);
	originalInfo->setWordWrap(true);
	originalInfo->setText(QString::fromUtf8(obs_module_text("InstagramEncoderModeMainInfo")));
	formLayout->addRow(QString(), originalInfo);

	auto populateTracks = [this, trackCombo, trackInfo] {
		const bool hasSavedSelection = !instagramEbcOutputName.isEmpty() && instagramEbcVideoIndex >= 0 &&
			instagramEbcWidth && instagramEbcHeight && instagramEbcFpsNum && instagramEbcFpsDen;
		const QString savedOutput = instagramEbcOutputName;
		const int savedIndex = instagramEbcVideoIndex;
		const uint32_t savedWidth = instagramEbcWidth;
		const uint32_t savedHeight = instagramEbcHeight;
		const uint32_t savedFpsNum = instagramEbcFpsNum;
		const uint32_t savedFpsDen = instagramEbcFpsDen;

		const QSignalBlocker blocker(trackCombo);
		trackCombo->clear();
		trackCombo->addItem(QString::fromUtf8(obs_module_text("InstagramEbcSelectTrack")), QVariantMap());
		const auto tracks = GetActiveInstagramEbcTracks();
		int savedItem = -1;
		int firstItem = -1;
		for (const auto &track : tracks) {
			const int itemIndex = trackCombo->count();
			trackCombo->addItem(InstagramEbcTrackLabel(track), InstagramEbcTrackData(track));
			if (firstItem < 0)
				firstItem = itemIndex;
			if (track.outputName == savedOutput && track.index == savedIndex &&
			    track.width == savedWidth && track.height == savedHeight &&
			    track.fpsNum == savedFpsNum && track.fpsDen == savedFpsDen)
				savedItem = itemIndex;
		}

		if (savedItem >= 0) {
			trackCombo->setCurrentIndex(savedItem);
			trackInfo->setText(QString::fromUtf8(obs_module_text("InstagramEbcVideoSourceInfo")));
		} else if (!tracks.empty()) {
			trackCombo->setCurrentIndex(firstItem);
			trackInfo->setText(QString::fromUtf8(obs_module_text("InstagramEbcVideoSourceInfo")));
		} else if (hasSavedSelection) {
			InstagramEbcTrack savedTrack;
			savedTrack.outputName = savedOutput;
			savedTrack.index = savedIndex;
			savedTrack.width = savedWidth;
			savedTrack.height = savedHeight;
			savedTrack.fpsNum = savedFpsNum;
			savedTrack.fpsDen = savedFpsDen;
			trackCombo->addItem(QString::fromUtf8(obs_module_text("InstagramEbcSavedTrackOffline")).arg(InstagramEbcTrackLabel(savedTrack)),
					    InstagramEbcTrackData(savedTrack));
			trackCombo->setCurrentIndex(1);
			trackInfo->setText(QString::fromUtf8(obs_module_text("InstagramEbcSavedTrackOfflineInfo")));
		} else {
			trackCombo->setCurrentIndex(0);
			trackInfo->setText(QString::fromUtf8(obs_module_text("InstagramEbcNoActiveTracks")));
		}
	};

	auto updateSelection = [this, trackCombo, modeCombo, confirmButton, trackRow, trackInfo, originalInfo,
				outputNameField, serverSelection, outputKeyField] {
		const bool useEbc = modeCombo->currentData().toString() == QStringLiteral("ebc");
		instagramOriginalSharedEncoder = !useEbc;
		instagramEbcReuse = false;
		if (useEbc) {
			const QVariantMap data = trackCombo->currentData().toMap();
			instagramEbcReuse = data.value(QStringLiteral("valid")).toBool();
			if (instagramEbcReuse) {
				instagramEbcOutputName = data.value(QStringLiteral("output_name")).toString();
				instagramEbcVideoIndex = data.value(QStringLiteral("video_index")).toInt();
				instagramEbcWidth = static_cast<uint32_t>(data.value(QStringLiteral("width")).toUInt());
				instagramEbcHeight = static_cast<uint32_t>(data.value(QStringLiteral("height")).toUInt());
				instagramEbcFpsNum = static_cast<uint32_t>(data.value(QStringLiteral("fps_num")).toUInt());
				instagramEbcFpsDen = static_cast<uint32_t>(data.value(QStringLiteral("fps_den")).toUInt());
			}
		}
		trackRow->setVisible(useEbc);
		trackInfo->setVisible(useEbc);
		originalInfo->setVisible(!useEbc);

		outputName = outputNameField->text();
		outputServer = serverSelection->text();
		outputKey = outputKeyField->text();
		validateOutputs(confirmButton);
		if (useEbc && !instagramEbcReuse)
			confirmButton->setEnabled(false);
	};

	connect(modeCombo, &QComboBox::currentIndexChanged, [populateTracks, updateSelection](int) {
		populateTracks();
		updateSelection();
	});
	connect(trackCombo, &QComboBox::currentIndexChanged, [updateSelection](int) {
		updateSelection();
	});
	connect(refreshButton, &QPushButton::clicked, [populateTracks, updateSelection] {
		populateTracks();
		updateSelection();
	});
	connect(outputNameField, &QLineEdit::textChanged, [this, updateSelection](const QString &value) {
		outputName = value;
		updateSelection();
	});
	connect(serverSelection, &QLineEdit::textChanged, [this, updateSelection](const QString &value) {
		outputServer = value;
		updateSelection();
	});
	connect(outputKeyField, &QLineEdit::textChanged, [this, updateSelection](const QString &value) {
		outputKey = value;
		updateSelection();
	});

	populateTracks();
	updateSelection();

	auto serviceButton = edit ? nullptr : generateBackButton();
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);
	connect(confirmButton, &QPushButton::clicked, [this, outputNameField, serverSelection, outputKeyField, updateSelection] {
		outputName = outputNameField->text();
		outputServer = serverSelection->text();
		outputKey = outputKeyField->text();
		updateSelection();
		instagramTarget = true;
		acceptOutputs();
	});

	pageLayout->addLayout(formLayout);
	pageLayout->addStretch(1);
	pageLayout->addLayout(controlsLayout);
	page->setLayout(pageLayout);
	return page;
}


QWidget *OutputDialog::WizardInfoTwitch(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("TwitchServiceInfo")));
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("TwitchOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server selection
	auto serverSelection = generateOutputServerCombo("Twitch", confirmButton, edit);
	formLayout->addRow(generateFormLabel("TwitchServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("TwitchServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("TwitchStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("TwitchStreamKeyInfo"));

	// Enhanced Broadcasting is an output-level option, independent of OBS's
	// built-in stream output and any other destination.
	auto enhancedBroadcasting = new QCheckBox(QString::fromUtf8(obs_module_text("TwitchEnhancedBroadcasting")));
	enhancedBroadcasting->setChecked(twitchEnhancedBroadcasting);
	enhancedBroadcasting->setToolTip(QString::fromUtf8(obs_module_text("TwitchEnhancedBroadcastingInfo")));

	auto ebcPreset = new QComboBox;
	ebcPreset->setMinimumHeight(30);
	ebcPreset->setStyleSheet("padding: 4px 8px;");
	ebcPreset->addItem(QString::fromUtf8(obs_module_text("TwitchEbcPresetAuto")), QStringLiteral("auto"));
	for (int preset = 1; preset <= 7; ++preset) {
		const QString value = QStringLiteral("p%1").arg(preset);
		ebcPreset->addItem(value.toUpper(), value);
	}
	int ebcPresetIndex = ebcPreset->findData(twitchEbcPreset);
	if (ebcPresetIndex < 0) {
		twitchEbcPreset = QStringLiteral("auto");
		ebcPresetIndex = 0;
	}
	ebcPreset->setCurrentIndex(ebcPresetIndex);
	ebcPreset->setEnabled(twitchEnhancedBroadcasting);

	connect(enhancedBroadcasting, &QCheckBox::toggled, [this, ebcPreset](bool enabled) {
		twitchEnhancedBroadcasting = enabled;
		ebcPreset->setEnabled(enabled);
	});
	connect(ebcPreset, &QComboBox::currentIndexChanged, [this, ebcPreset](int) {
		twitchEbcPreset = ebcPreset->currentData().toString();
	});

	formLayout->addRow(QString(), enhancedBroadcasting);
	formLayout->addRow(generateFormLabel("TwitchEbcPreset"), ebcPreset);
	formLayout->addWidget(generateInfoLabel("TwitchEbcPresetInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 5) {
					blog(LOG_WARNING, "[Aitum Multistream] default outputname %s ",
					     outputNameField->text().toUtf8().constData());
					outputName = outputNameField->text();
					outputServer = serverSelection->currentData().toString();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

QWidget *OutputDialog::WizardInfoTikTok(bool edit)
{
	// The Main Canvas uses Aitum's generic RTMP TikTok page.
	// Vertical Canvas must continue to use WEST's native TikTok editor,
	// which configures the existing Desktop/Mobile/Streamlabs/Custom LIVE runtime.
	if (verticalCanvasTarget)
		return WizardInfoVerticalTikTok(edit);

	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("TikTokServiceInfo")));
	title->setWordWrap(true);
	title->setTextFormat(Qt::RichText);
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("TikTokOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server field
	auto serverSelection = generateOutputServerField(confirmButton, false, edit);
	formLayout->addRow(generateFormLabel("TikTokServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("TikTokServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("TikTokStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("TikTokStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 7) {
					outputName = outputNameField->text();
					outputServer = serverSelection->text();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

bool OutputDialog::ConfigureVerticalTikTok(QWidget *parent)
{
	if (!verticalCanvasTarget || !tiktokSettings)
		return false;

	auto *handler = obs_get_proc_handler();
	if (!handler) {
		QMessageBox::warning(parent, "TikTok", "Aitum Vertical Canvas is not available.");
		return false;
	}

	calldata_t cd;
	calldata_init(&cd);
	const QByteArray outputNameBytes = outputName.toUtf8();
	calldata_set_ptr(&cd, "parent", parent);
	calldata_set_ptr(&cd, "settings", tiktokSettings);
	calldata_set_string(&cd, "name", outputNameBytes.constData());
	const bool called = proc_handler_call(handler, "aitum_vertical_configure_tiktok_output", &cd);
	const bool accepted = called && calldata_bool(&cd, "accepted");
	calldata_free(&cd);

	if (!called) {
		QMessageBox::warning(parent, "TikTok",
			"Aitum Vertical Canvas is outdated or does not expose the TikTok configuration dialog. Update Vertical Canvas first.");
	}
	return accepted;
}

QWidget *OutputDialog::WizardInfoFacebook(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("FacebookServiceInfo")));
	title->setWordWrap(true);
	title->setTextFormat(Qt::RichText);
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("FacebookOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server field
	auto serverSelection = generateOutputServerField(confirmButton, false, edit);
	if (!edit) {
		serverSelection->setText("rtmps://rtmp-api.facebook.com:443/rtmp/");
	}

	formLayout->addRow(generateFormLabel("FacebookServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("FacebookServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("FacebookStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("FacebookStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 8) {
					outputName = outputNameField->text();
					outputServer = serverSelection->text();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

QWidget *OutputDialog::WizardInfoVerticalTikTok(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);
	auto title = new QLabel(edit
		? "Edit this TikTok destination for Vertical Canvas. Choose how it connects below."
		: "Add a TikTok destination for Vertical Canvas. Choose TikTok LIVE Studio Desktop or Mobile, Streamlabs Desktop, or Custom RTMP.");
	title->setWordWrap(true);
	pageLayout->addWidget(title);

	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));
	auto outputNameField = generateOutputNameField("TikTokOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	auto configureButton = generateButton("Configure TikTok connection…");
	configureButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	auto methodSummary = new QLabel;
	methodSummary->setWordWrap(true);
	auto connectionInfo = new QLabel;
	connectionInfo->setWordWrap(true);
	formLayout->addRow(QString(), configureButton);
	formLayout->addRow(QString(), methodSummary);
	formLayout->addRow(QString(), connectionInfo);

	auto serverSelection = generateOutputServerField(confirmButton, false, edit);
	auto serverRow = new QWidget(page);
	auto serverLayout = new QVBoxLayout(serverRow);
	serverLayout->setContentsMargins(0, 0, 0, 0);
	serverLayout->addWidget(serverSelection);
	formLayout->addRow(generateFormLabel("TikTokServer"), serverRow);
	auto serverInfo = generateInfoLabel("TikTokServerInfo");
	formLayout->addRow(QString(), serverInfo);

	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	auto keyRow = new QWidget(page);
	auto keyRowLayout = new QVBoxLayout(keyRow);
	keyRowLayout->setContentsMargins(0, 0, 0, 0);
	keyRowLayout->addWidget(outputKeyField);
	formLayout->addRow(generateFormLabel("TikTokStreamKey"), keyRow);
	auto keyInfo = generateInfoLabel("TikTokStreamKeyInfo");
	formLayout->addRow(QString(), keyInfo);

	auto methodName = [this] {
		const QString method = tiktokSettings ? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method")) : QString();
		if (method == "live-studio") return QString("TikTok LIVE Studio — Desktop");
		if (method == "live-studio-mobile") return QString("TikTok LIVE Studio — Mobile");
		if (method == "streamlabs") return QString("Streamlabs Desktop");
		return QString("Custom RTMP / stream key");
	};
	auto updateMethod = [this, methodSummary, connectionInfo, serverRow, serverInfo, keyRow, keyInfo, serverSelection, outputKeyField, confirmButton, methodName] {
		const QString method = tiktokSettings ? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method")) : QString();
		const bool custom = method.isEmpty() || method == "custom";
		serverRow->setVisible(custom);
		serverInfo->setVisible(custom);
		keyRow->setVisible(custom);
		keyInfo->setVisible(custom);
		if (!custom) {
			outputServer = "rtmp://placeholder.invalid/live";
			outputKey = "pending";
			serverSelection->setText(outputServer);
			outputKeyField->setText(outputKey);
		} else {
			outputServer = serverSelection->text();
			outputKey = outputKeyField->text();
		}
		const bool configured = tiktokSettings && obs_data_has_user_value(tiktokSettings, "tiktok_method");
		methodSummary->setText(configured ? QString("Connection: %1").arg(methodName()) :
			QString("Choose a connection method. Custom RTMP can be entered below."));
		connectionInfo->setText(custom
			? QString("For Custom RTMP, enter the server and stream key supplied by your provider.")
			: QString("The provider will supply a fresh RTMP server and stream key when this Vertical Canvas output starts. You do not need to paste them here."));
		validateOutputs(confirmButton);
	};

	connect(configureButton, &QPushButton::clicked, this,
		 [this, outputNameField, serverSelection, outputKeyField, updateMethod] {
			outputName = outputNameField->text();
			const QString oldMethod = tiktokSettings
				? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method")) : QString();
			if (ConfigureVerticalTikTok(this)) {
				const QString newMethod = tiktokSettings
					? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method")) : QString();
				if ((newMethod.isEmpty() || newMethod == "custom") &&
					!oldMethod.isEmpty() && oldMethod != "custom") {
					serverSelection->clear();
					outputKeyField->clear();
				}
				updateMethod();
			}
		});

	connect(confirmButton, &QPushButton::clicked, [this, outputNameField, serverSelection, outputKeyField] {
		outputName = outputNameField->text();
		const QString method = tiktokSettings ? QString::fromUtf8(obs_data_get_string(tiktokSettings, "tiktok_method")) : QString();
		if (method.isEmpty() || method == "custom") {
			outputServer = serverSelection->text();
			outputKey = outputKeyField->text();
		} else {
			outputServer = "rtmp://placeholder.invalid/live";
			outputKey = "pending";
		}
		acceptOutputs();
	});

	pageLayout->addLayout(formLayout);
	pageLayout->addStretch(1);

	auto serviceButton = edit ? nullptr : generateBackButton();
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);
	pageLayout->addLayout(controlsLayout);
	page->setLayout(pageLayout);

	if (edit) {
		outputNameField->setText(outputName);
	} else {
		connect(stackedWidget, &QStackedWidget::currentChanged, this,
			[this, outputNameField, serverSelection, outputKeyField, updateMethod](int index) {
				if (index == 7) {
					outputName = outputNameField->text();
					outputServer = serverSelection->text();
					outputKey = outputKeyField->text();
					updateMethod();
				}
			});
	}
	updateMethod();
	return page;
}

QWidget *OutputDialog::WizardInfoVimeo(bool edit)
{
	auto page = new QWidget(this);
	page->setStyleSheet("padding: 0px; margin: 0px;");

	// Layout
	auto pageLayout = new QVBoxLayout;
	pageLayout->setSpacing(12);

	// Heading
	auto title = new QLabel(QString::fromUtf8(obs_module_text("VimeoServiceInfo")));
	pageLayout->addWidget(title);

	// Content
	auto contentLayout = new QVBoxLayout;

	// Confirm button - initialised here so we can set state in form input connects
	auto confirmButton = generateButton(QString(obs_module_text(edit ? "SaveOutput" : "CreateOutput")));

	// Form
	auto formLayout = new QFormLayout;
	formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	formLayout->setLabelAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
	formLayout->setSpacing(12);

	// Output name
	auto outputNameField = generateOutputNameField("VimeoOutput", confirmButton, edit);
	formLayout->addRow(generateFormLabel("OutputName"), outputNameField);

	// Server selection
	auto serverSelection = generateOutputServerCombo("Vimeo", confirmButton, edit);
	formLayout->addRow(generateFormLabel("VimeoServer"), serverSelection);

	// Server info
	formLayout->addWidget(generateInfoLabel("VimeoServerInfo"));

	// Server key
	auto outputKeyField = generateOutputKeyField(confirmButton, edit);
	formLayout->addRow(generateFormLabel("VimeoStreamKey"), outputKeyField);

	// Server key info
	formLayout->addWidget(generateInfoLabel("VimeoStreamKeyInfo"));

	contentLayout->addLayout(formLayout);

	// spacing
	auto spacer = new QSpacerItem(1, 20, QSizePolicy::Minimum, QSizePolicy::MinimumExpanding);
	contentLayout->addSpacerItem(spacer);

	pageLayout->addLayout(contentLayout);

	// back button
	auto serviceButton = edit ? nullptr : generateBackButton();

	// Controls layout
	auto controlsLayout = generateWizardButtonLayout(confirmButton, serviceButton, edit);

	// confirm button (initialised above so we can set state)
	connect(confirmButton, &QPushButton::clicked, [this] { acceptOutputs(); });

	// Hook it all together
	pageLayout->addLayout(controlsLayout, 1);
	page->setLayout(pageLayout);

	// Defaults for when we're changed to
	if (!edit) {
		connect(stackedWidget, &QStackedWidget::currentChanged,
			[this, outputNameField, serverSelection, outputKeyField, confirmButton] {
				if (stackedWidget->currentIndex() == 6) {
					outputName = outputNameField->text();
					outputServer = serverSelection->currentData().toString();
					outputKey = outputKeyField->text();
					validateOutputs(confirmButton);
				}
			});
	}

	return page;
}

