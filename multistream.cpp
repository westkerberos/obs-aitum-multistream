#include "config-utils.hpp"
#include "multistream.hpp"
#include "twitch-ebc.hpp"
#include "obs-module.h"
#include "version.h"
#include <obs-frontend-api.h>
#include <obs-output.h>
#include <media-io/video-io.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <QDesktopServices>
#include <QGroupBox>
#include <QLabel>
#include <QMainWindow>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <util/config-file.h>
#include <util/platform.h>
#include <vector>
#include <utility>

extern "C" {
#include "file-updater.h"
}

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("Aitum");
OBS_MODULE_USE_DEFAULT_LOCALE("aitum-multistream", "en-US")

static MultistreamDock *multistream_dock = nullptr;

namespace {
struct DeferredEbcResources {
	obs_output_t *output = nullptr;
	std::vector<obs_weak_encoder_t *> encoders;
	TwitchEbcEncoderGroup group;
	std::shared_ptr<obs_canvas_t> canvas;
};

// Intentionally process-lifetime containers: a timed-out OBS shutdown must
// not run C++ destructors that release objects still referenced by worker threads.
auto *deferred_ebc_resources = new std::vector<DeferredEbcResources>();
auto *deferred_output_resources = new std::vector<std::pair<obs_output_t *, obs_service_t *>>();
auto *shutdown_ebc_resources = new std::vector<DeferredEbcResources>();
auto *shutdown_output_resources = new std::vector<std::pair<obs_output_t *, obs_service_t *>>();

static bool GetInstagramEbcEncoderFrameRate(obs_encoder_t *encoder, uint32_t &numerator, uint32_t &denominator)
{
	if (!encoder)
		return false;
	video_t *parentVideo = obs_encoder_parent_video(encoder);
	if (!parentVideo)
		parentVideo = obs_encoder_video(encoder);
	const struct video_output_info *info = parentVideo ? video_output_get_info(parentVideo) : nullptr;
	if (!info || !info->fps_num || !info->fps_den)
		return false;
	const uint64_t effectiveDenominator =
		static_cast<uint64_t>(info->fps_den) * (std::max)(1U, obs_encoder_get_frame_rate_divisor(encoder));
	if (effectiveDenominator > UINT32_MAX)
		return false;
	numerator = info->fps_num;
	denominator = static_cast<uint32_t>(effectiveDenominator);
	return true;
}

static bool IsInstagramDestination(const char *server, const char *name)
{
	return (server && QString::fromUtf8(server).contains(QStringLiteral("instagram.com"), Qt::CaseInsensitive)) ||
	       (name && QString::fromUtf8(name).contains(QStringLiteral("instagram"), Qt::CaseInsensitive));
}

static void CaptureEbcEncoders(DeferredEbcResources &resources, obs_output_t *output)
{
	if (!output)
		return;

	// Weak references let us observe whether an encoder still exists/has active
	// consumers without adding another strong OBS reference that must later be
	// released during the same asynchronous shutdown path.
	for (size_t i = 0; i < MAX_OUTPUT_VIDEO_ENCODERS; ++i) {
		auto *borrowed = obs_output_get_video_encoder2(output, i);
		if (!borrowed)
			continue;
		if (auto *weak = obs_encoder_get_weak_encoder(borrowed))
			resources.encoders.push_back(weak);
	}
}

static bool EbcEncodersStillActive(const DeferredEbcResources &resources)
{
	// If no encoder could be observed, we cannot prove the canvas is unused.
	if (resources.encoders.empty())
		return true;

	for (auto *weak : resources.encoders) {
		if (!weak)
			continue;
		auto *encoder = obs_weak_encoder_get_encoder(weak);
		if (!encoder)
			continue;
		const bool active = obs_encoder_active(encoder);
		obs_encoder_release(encoder);
		if (active)
			return true;
	}
	return false;
}

static bool TryReleaseEbcResources(DeferredEbcResources &resources)
{
	if (resources.output && obs_output_active(resources.output))
		return false;
	if (EbcEncodersStillActive(resources))
		return false;

	if (resources.output) {
		ReleaseTwitchEnhancedBroadcastingOutput(resources.output);
		resources.output = nullptr;
	}
	// The EBC output and group own the encoders' strong references. Once all
	// tracked encoders are inactive, release those owners and only then release
	// our weak observers; do not manually release encoder objects here.
	resources.group.reset();
	for (auto *weak : resources.encoders) {
		if (weak)
			obs_weak_encoder_release(weak);
	}
	resources.encoders.clear();
	resources.canvas.reset();
	return true;
}

static void PollDeferredEbcResources()
{
	for (auto it = deferred_ebc_resources->begin(); it != deferred_ebc_resources->end();) {
		if (TryReleaseEbcResources(*it))
			it = deferred_ebc_resources->erase(it);
		else
			++it;
	}
	for (auto it = deferred_output_resources->begin(); it != deferred_output_resources->end();) {
		if (it->first && obs_output_active(it->first)) {
			++it;
			continue;
		}
		if (it->first)
			obs_output_release(it->first);
		if (it->second)
			obs_service_release(it->second);
		it = deferred_output_resources->erase(it);
	}
}

static void ScheduleDeferredEbcPoll(QObject *context)
{
	if (!context || (deferred_ebc_resources->empty() && deferred_output_resources->empty()))
		return;
	QTimer::singleShot(250, context, [context] {
		PollDeferredEbcResources();
		if (!deferred_ebc_resources->empty() || !deferred_output_resources->empty())
			ScheduleDeferredEbcPoll(context);
	});
}
} // namespace

update_info_t *version_update_info = nullptr;

bool version_info_downloaded(void *param, struct file_download_data *file)
{
	UNUSED_PARAMETER(param);
	if (!file || !file->buffer.num) {
		return true;
	}
	if (multistream_dock) {
		QMetaObject::invokeMethod(multistream_dock, "ApiInfo",
					  Q_ARG(QString, QString::fromUtf8((const char *)file->buffer.array)));
	}

	if (version_update_info) {
		update_info_destroy(version_update_info);
		version_update_info = nullptr;
	}
	return true;
}

bool obs_module_load(void)
{
	if (obs_get_module("aitum-stream-suite")) {
		blog(LOG_ERROR, "[Aitum Multistream] Aitum Stream Suite detected, please uninstall it to use Aitum Multistream.");
		return false;
	}
	blog(LOG_INFO, "[Aitum-Multistream] loaded version %s (WEST build %s, commit %s)", PROJECT_VERSION, WEST_BUILD_ID, WEST_BUILD_COMMIT);

	const auto main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	multistream_dock = new MultistreamDock(main_window);
	obs_frontend_add_dock_by_id("AitumMultistreamDock", obs_module_text("AitumMultistream"), multistream_dock);


	std::string url = "https://api.aitum.tv/plugin/multi?version=" PROJECT_VERSION;
	const char *pguid = config_get_string(obs_frontend_get_app_config(), "General", "InstallGUID");
	if (pguid) {
		url += "&uuid=";
		url += pguid;
	}

	version_update_info =
		update_info_create_single("[Aitum Multistream]", "OBS", url.c_str(), version_info_downloaded, nullptr);
	return true;
}

void obs_module_post_load()
{
	if (obs_get_module("aitum-stream-suite")) {
		obs_frontend_remove_dock("AitumMultistreamDock");
		if (multistream_dock) {
			multistream_dock->deleteLater();
		}
	} else if (multistream_dock) {
		multistream_dock->LoadVerticalOutputs(true);
		multistream_dock->LoadWebsocket();
	}
}

void obs_module_unload()
{
	if (version_update_info) {
		update_info_destroy(version_update_info);
		version_update_info = nullptr;
	}
	if (multistream_dock) {
		delete multistream_dock;
	}
}

const char *obs_module_name(void)
{
	return obs_module_text("AitumMultistream");
}

void RemoveWidget(QWidget *widget);

void RemoveLayoutItem(QLayoutItem *item)
{
	if (!item) {
		return;
	}
	RemoveWidget(item->widget());
	if (item->layout()) {
		while (QLayoutItem *item2 = item->layout()->takeAt(0)) {
			RemoveLayoutItem(item2);
		}
	}
	delete item;
}

void RemoveWidget(QWidget *widget)
{
	if (!widget) {
		return;
	}
	if (widget->layout()) {
		auto l = widget->layout();
		QLayoutItem *item;
		while (l->count() > 0 && (item = l->takeAt(0))) {
			RemoveLayoutItem(item);
		}
		delete l;
	}
	delete widget;
}

// Output button styling
void MultistreamDock::outputButtonStyle(QPushButton *button)
{
	button->setMinimumHeight(24);

	std::string baseStyles = "min-width: 30px; padding: 2px 10px; border-width: 2px;";

	button->setStyleSheet(QString::fromUtf8(baseStyles + (button->isChecked() ? "background: rgb(0,210,153);" : "")));

	button->setIcon(button->isChecked() ? streamActiveIcon : streamInactiveIcon);
}

// Common styling things here
auto canvasGroupStyle = QString("padding: 0px 0px 0px 0px;");                          // Main Canvas, Vertical Canvas
auto canvasGroupHeaderStyle = QString("padding: 0px 0px 0px 0px; font-weight: bold;"); // header of each group
auto outputTitleStyle = QString("QLabel{}");                                           // "Built -in stream"
auto outputGroupStyle = QString("background-color: %1; padding: 0px;")
				.arg(QPalette().color(QPalette::ColorRole::Mid).name(QColor::HexRgb)); // wrapper around above

auto outputPlatformIconSize = 36;

// For showing warning for no vertical integration
void showVerticalWarning(QVBoxLayout *verticalLayout)
{
	auto verticalWarning = new QWidget;
	verticalWarning->setContentsMargins(0, 0, 0, 0);

	auto verticalWarningLayout = new QVBoxLayout;
	verticalWarningLayout->setContentsMargins(0, 0, 0, 0);

	auto label = new QLabel(QString::fromUtf8(obs_module_text("NoVerticalWarning")));
	label->setStyleSheet(QString("padding: 0px;"));
	label->setWordWrap(true);
	label->setTextFormat(Qt::RichText);
	label->setOpenExternalLinks(true);
	verticalWarningLayout->addWidget(label);
	verticalWarning->setLayout(verticalWarningLayout);

	verticalLayout->addWidget(verticalWarning);
}

config_t *get_user_config(void)
{
	return obs_frontend_get_user_config();
}

MultistreamDock::MultistreamDock(QWidget *parent) : QFrame(parent)
{
	// Main layout
	mainLayout = new QVBoxLayout;
	mainLayout->setContentsMargins(0, 0, 0, 0);
	setLayout(mainLayout);

	auto t = new QWidget;
	auto tl = new QVBoxLayout;
	tl->setSpacing(8); // between canvas groups
	tl->setContentsMargins(0, 0, 0, 0);
	t->setStyleSheet(QString("padding: 0px; margin:0px;"));
	t->setLayout(tl);

	// Group for built in canvas
	auto mainCanvasGroup = new QGroupBox;
	mainCanvasGroup->setStyleSheet(canvasGroupStyle);

	mainCanvasLayout = new QVBoxLayout;
	mainCanvasLayout->setSpacing(4); // between outputs on main canvas

	// Layout for header row
	auto mainCanvasTitleRowLayout = new QHBoxLayout;

	auto mainCanvasLabel = new QLabel(QString::fromUtf8(obs_module_text("MainCanvas")));
	mainCanvasLabel->setStyleSheet(canvasGroupHeaderStyle);
	mainCanvasTitleRowLayout->addWidget(mainCanvasLabel);

	mainCanvasLayout->addLayout(mainCanvasTitleRowLayout);

	// We store the actual outputs here
	mainCanvasOutputLayout = new QVBoxLayout;
	mainCanvasOutputLayout->setSpacing(4); // between outputs on main canvas

	auto mainStreamGroup = new QGroupBox;
	mainStreamGroup->setStyleSheet(outputGroupStyle);

	auto mainStreamLayout = new QVBoxLayout;

	auto l2 = new QHBoxLayout;

	// Label for built in stream
	auto bisHeaderLabel = new QLabel(QString::fromUtf8(obs_module_text("BuiltinStream")));
	bisHeaderLabel->setStyleSheet(outputTitleStyle);

	// blank because we're pulling settings through from bis later
	mainPlatformIconLabel = new QLabel;
	auto platformIcon = ConfigUtils::getPlatformIconFromEndpoint(QString::fromUtf8(""));
	mainPlatformIconLabel->setPixmap(platformIcon.pixmap(outputPlatformIconSize, outputPlatformIconSize));

	l2->addWidget(mainPlatformIconLabel);
	l2->addWidget(bisHeaderLabel, 1);

	mainStreamButton = new QPushButton;
	mainStreamButton->setObjectName(QStringLiteral("canvasStream"));
	mainStreamButton->setIcon(streamInactiveIcon);
	mainStreamButton->setCheckable(true);
	mainStreamButton->setChecked(false);

	outputButtonStyle(mainStreamButton);

	connect(mainStreamButton, &QPushButton::clicked, [this] {
		const auto config = get_user_config();
		if (obs_frontend_streaming_active()) {
			bool stop = true;
			bool warnBeforeStreamStop = config_get_bool(config, "BasicWindow", "WarnBeforeStoppingStream");
			if (warnBeforeStreamStop && isVisible()) {
				auto button = QMessageBox::question(
					this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Title")),
					QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Text")),
					QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
				if (button == QMessageBox::No) {
					stop = false;
				}
			}
			if (stop) {
				obs_frontend_streaming_stop();
				mainStreamButton->setChecked(false);
			} else {
				mainStreamButton->setChecked(true);
			}
		} else {
			bool warnBeforeStreamStart = config_get_bool(config, "BasicWindow", "WarnBeforeStartingStream");
			if (warnBeforeStreamStart && isVisible()) {
				auto button = QMessageBox::question(
					this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Title")),
					QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Text")),
					QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
				if (button == QMessageBox::No) {
					mainStreamButton->setChecked(false);
				} else {
					obs_frontend_streaming_start();
				}
			} else {
				obs_frontend_streaming_start();
			}
			mainStreamButton->setChecked(true);
		}
		outputButtonStyle(mainStreamButton);
	});
	//streamButton->setSizePolicy(sp2);
	mainStreamButton->setToolTip(QString::fromUtf8(obs_module_text("Stream")));
	l2->addWidget(mainStreamButton);
	mainStreamLayout->addLayout(l2);

	mainStreamGroup->setLayout(mainStreamLayout);

	mainCanvasOutputLayout->addWidget(mainStreamGroup);

	mainCanvasLayout->addLayout(mainCanvasOutputLayout);
	mainCanvasGroup->setLayout(mainCanvasLayout);

	tl->addWidget(mainCanvasGroup);

	// VERTICAL
	auto verticalCanvasGroup = new QGroupBox;
	verticalCanvasGroup->setStyleSheet(canvasGroupStyle);

	verticalCanvasLayout = new QVBoxLayout;
	verticalCanvasGroup->setLayout(verticalCanvasLayout);
	tl->addWidget(verticalCanvasGroup);

	tl->addStretch(1);

	// Layout for header row
	auto verticalCanvasTitleRowLayout = new QHBoxLayout;

	auto verticalCanvasLabel = new QLabel(QString::fromUtf8(obs_module_text("VerticalCanvas")));
	verticalCanvasLabel->setStyleSheet(canvasGroupHeaderStyle);
	verticalCanvasTitleRowLayout->addWidget(verticalCanvasLabel);

	verticalCanvasLayout->addLayout(verticalCanvasTitleRowLayout);

	// We store the actual outputs here
	verticalCanvasOutputLayout = new QVBoxLayout;
	verticalCanvasOutputLayout->setSpacing(4); // between outputs on vertical canvas

	verticalCanvasLayout->addLayout(verticalCanvasOutputLayout); // Add output layout to parent

	//tl->addWidget(verticalCanvasGroup);
	QScrollArea *scrollArea = new QScrollArea;
	scrollArea->setWidget(t);
	scrollArea->setWidgetResizable(true);
	scrollArea->setLineWidth(0);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	mainLayout->addWidget(scrollArea, 1);

	// Bottom Button Row
	auto buttonRow = new QHBoxLayout;
	buttonRow->setContentsMargins(8, 6, 8, 4);
	buttonRow->setSpacing(8);

	// Config Button
	configButton = new QPushButton;
	configButton->setMinimumHeight(30);
	configButton->setProperty("themeID", "configIconSmall");
	configButton->setProperty("class", "icon-gear");
	configButton->setFlat(true);
	configButton->setAutoDefault(false);
	//configButton->setSizePolicy(sp2);
	configButton->setToolTip(QString::fromUtf8(obs_module_text("AitumMultistreamSettings")));
	QPushButton::connect(configButton, &QPushButton::clicked, [this] {
		if (!configDialog) {
			configDialog = new OBSBasicSettings((QMainWindow *)obs_frontend_get_main_window());
		}
		auto settings = obs_data_create();
		if (current_config) {
			obs_data_apply(settings, current_config);
		}
		configDialog->LoadSettings(settings);
		configDialog->LoadVerticalSettings(true);
		configDialog->LoadOutputStats(&oldVideo);
		configDialog->SetNewerVersion(newer_version_available);
		configDialog->setResult(QDialog::Rejected);
		if (configDialog->exec() == QDialog::Accepted) {
			if (current_config) {
				obs_data_apply(current_config, settings);
				obs_data_release(settings);
				SaveSettings();
				LoadSettings();
				configDialog->SaveVerticalSettings();
				LoadVerticalOutputs(false);
			} else {
				current_config = settings;
			}
		} else {
			obs_data_release(settings);
		}
	});

	buttonRow->addWidget(configButton);

	// Contribute Button
	auto contributeButton = new QPushButton;
	contributeButton->setMinimumHeight(30);
	contributeButton->setIcon(ConfigUtils::generateEmojiQIcon("❤️"));
	contributeButton->setToolTip(QString::fromUtf8(obs_module_text("AitumMultistreamDonate")));
	QPushButton::connect(contributeButton, &QPushButton::clicked,
			     [] { QDesktopServices::openUrl(QUrl("https://aitum.tv/contribute")); });
	buttonRow->addWidget(contributeButton);

	// Aitum Button
	auto aitumButton = new QPushButton;
	aitumButton->setMinimumHeight(30);
	//aitumButton->setSizePolicy(sp2);
	aitumButton->setIcon(QIcon(":/aitum/media/aitum.png"));
	aitumButton->setToolTip(QString::fromUtf8("https://aitum.tv"));
	QPushButton::connect(aitumButton, &QPushButton::clicked, [] { QDesktopServices::openUrl(QUrl("https://aitum.tv")); });
	buttonRow->addWidget(aitumButton);

	mainLayout->addLayout(buttonRow);

	obs_frontend_add_event_callback(frontend_event, this);

	mainVideo = obs_get_video();
	connect(&videoCheckTimer, &QTimer::timeout, [this] {
		if (exiting) {
			return;
		}
		if (obs_get_video() != mainVideo) {
			oldVideo.push_back(mainVideo);
			mainVideo = obs_get_video();
			for (auto it = outputs.begin(); it != outputs.end(); it++) {
				auto venc = obs_output_get_video_encoder(std::get<obs_output_t *>(*it));
				if (venc && !obs_encoder_active(venc)) {
					obs_encoder_set_video(venc, mainVideo);
				}
			}
		}

		auto service = obs_frontend_get_streaming_service();
		auto url = QString::fromUtf8(service ? obs_service_get_connect_info(service, OBS_SERVICE_CONNECT_INFO_SERVER_URL)
						     : "");
		if (url != mainPlatformUrl) {
			mainPlatformUrl = url;
			mainPlatformIconLabel->setPixmap(ConfigUtils::getPlatformIconFromEndpoint(url).pixmap(
				outputPlatformIconSize, outputPlatformIconSize));
		}

		int idx = 0;
		while (auto item = mainCanvasOutputLayout->itemAt(idx++)) {
			auto streamGroup = item->widget();
			if (idx == 1) {
				auto active = obs_frontend_streaming_active();
				foreach(QObject * c, streamGroup->children())
				{
					std::string cn = c->metaObject()->className();
					if (cn == "QPushButton") {
						auto pb = (QPushButton *)c;
						if (pb->isChecked() != active) {
							pb->setChecked(active);
							outputButtonStyle(pb);
						}
					}
				}
				continue;
			}
			std::string name = streamGroup->objectName().toUtf8().constData();
			if (name.empty()) {
				continue;
			}
			for (auto it = outputs.begin(); it != outputs.end(); it++) {
				if (std::get<std::string>(*it) != name) {
					continue;
				}

				auto active = obs_output_active(std::get<obs_output_t *>(*it));
				foreach(QObject * c, streamGroup->children())
				{
					std::string cn = c->metaObject()->className();
					if (cn == "QPushButton") {
						auto pb = (QPushButton *)c;
						if (pb->isChecked() != active) {
							pb->setChecked(active);
							outputButtonStyle(pb);
						}
					}
				}
			}
		}
		auto ph = obs_get_proc_handler();
		struct calldata cd;
		calldata_init(&cd);
		idx = 0;
		while (auto item = verticalCanvasOutputLayout->itemAt(idx++)) {
			auto streamGroup = item->widget();
			std::string name = streamGroup->objectName().toUtf8().constData();
			if (name.empty()) {
				continue;
			}
			obs_output_t *output = nullptr;
			calldata_set_string(&cd, "name", name.c_str());
			if (proc_handler_call(ph, "aitum_vertical_get_stream_output", &cd)) {
				output = (obs_output_t *)calldata_ptr(&cd, "output");
			}
			bool active = obs_output_active(output);
			obs_output_release(output);
			foreach(QObject * c, streamGroup->children())
			{
				std::string cn = c->metaObject()->className();
				if (cn == "QPushButton") {
					auto pb = (QPushButton *)c;
					if (pb->isChecked() != active) {
						pb->setChecked(active);
						outputButtonStyle(pb);
					}
				}
			}
		}
		calldata_free(&cd);
	});
	videoCheckTimer.start(500);
	LoadSettingsFile();
}

MultistreamDock::~MultistreamDock()
{
	if (vendor && obs_get_module("obs-websocket")) {
		obs_websocket_vendor_unregister_request(vendor, "version");
		obs_websocket_vendor_unregister_request(vendor, "get_outputs");
		obs_websocket_vendor_unregister_request(vendor, "start_output");
		obs_websocket_vendor_unregister_request(vendor, "stop_output");
		vendor = nullptr;
	}
	videoCheckTimer.stop();

	std::vector<DeferredEbcResources> ebc_leases;
	std::vector<std::pair<obs_output_t *, obs_service_t *>> other_outputs;
	for (auto &entry : outputs) {
		const std::string &settings_name = std::get<std::string>(entry);
		auto *output = std::get<obs_output_t *>(entry);
		if (!output)
			continue;

		signal_handler_t *signal = obs_output_get_signal_handler(output);
		signal_handler_disconnect(signal, "start", stream_output_start, this);
		signal_handler_disconnect(signal, "stop", stream_output_stop, this);

		auto group_it = enhanced_encoder_groups.find(settings_name);
		if (group_it != enhanced_encoder_groups.end()) {
			DeferredEbcResources resources;
			resources.output = output; // transfer the output's owning reference
			CaptureEbcEncoders(resources, output);
			resources.group = std::move(group_it->second);
			enhanced_encoder_groups.erase(group_it);

			auto canvas_it = enhanced_encoder_canvases.find(settings_name);
			if (canvas_it != enhanced_encoder_canvases.end()) {
				resources.canvas = std::move(canvas_it->second);
				enhanced_encoder_canvases.erase(canvas_it);
			}
			ebc_leases.push_back(std::move(resources));
		} else {
			other_outputs.emplace_back(output, obs_output_get_service(output));
		}

		if (obs_output_active(output)) {
			blog(LOG_INFO, "[Aitum Multistream] Stopping output '%s' before releasing its resources",
			     obs_output_get_name(output) ? obs_output_get_name(output) : "(unknown)");
			obs_output_force_stop(output);
		}
	}

	// The EBC parent RTMP output can stop while one of its grouped video
	// encoders is still consumed by a Vertical Canvas destination. Wait for
	// both the outputs and every retained encoder, not just the parent output.
	bool all_resources_stopped = false;
	for (int wait = 0; wait < 2000; ++wait) {
		all_resources_stopped = true;
		for (const auto &resources : ebc_leases) {
			if ((resources.output && obs_output_active(resources.output)) ||
			    EbcEncodersStillActive(resources)) {
				all_resources_stopped = false;
				break;
			}
		}
		if (all_resources_stopped) {
			for (const auto &output : other_outputs) {
				if (output.first && obs_output_active(output.first)) {
					all_resources_stopped = false;
					break;
				}
			}
		}
		if (all_resources_stopped)
			break;
		os_sleep_ms(10);
	}

	if (exiting) {
		// OBS is already tearing down. Do not run plugin-owned OBS releases
		// against contexts that may be entering libobs shutdown.
		for (auto &resources : ebc_leases)
			shutdown_ebc_resources->push_back(std::move(resources));
		for (auto &output : other_outputs)
			shutdown_output_resources->push_back(output);
		for (auto &resources : *deferred_ebc_resources)
			shutdown_ebc_resources->push_back(std::move(resources));
		deferred_ebc_resources->clear();
	} else if (all_resources_stopped) {
		for (auto &resources : ebc_leases)
			TryReleaseEbcResources(resources);
		for (auto &output : other_outputs) {
			if (output.first)
				obs_output_release(output.first);
			if (output.second)
				obs_service_release(output.second);
		}
		PollDeferredEbcResources();
	} else {
		blog(LOG_ERROR,
		     "[Aitum Multistream] An EBC output or grouped encoder remained active after 20 seconds; preserving its output, encoder group and canvas references until process exit");
		for (auto &resources : ebc_leases)
			shutdown_ebc_resources->push_back(std::move(resources));
		for (auto &output : other_outputs) {
			if (output.first && obs_output_active(output.first))
				shutdown_output_resources->push_back(output);
			else {
				if (output.first)
					obs_output_release(output.first);
				if (output.second)
					obs_service_release(output.second);
			}
		}
		for (auto &resources : *deferred_ebc_resources)
			shutdown_ebc_resources->push_back(std::move(resources));
		deferred_ebc_resources->clear();
	}

	// Any orphaned map entry is retained conservatively: without its parent
	// output we cannot prove that no encoder still references its canvas.
	for (auto &entry : enhanced_encoder_groups) {
		DeferredEbcResources resources;
		resources.group = std::move(entry.second);
		auto canvas_it = enhanced_encoder_canvases.find(entry.first);
		if (canvas_it != enhanced_encoder_canvases.end()) {
			resources.canvas = std::move(canvas_it->second);
			enhanced_encoder_canvases.erase(canvas_it);
		}
		shutdown_ebc_resources->push_back(std::move(resources));
	}
	enhanced_encoder_groups.clear();
	for (auto &entry : enhanced_encoder_canvases) {
		DeferredEbcResources resources;
		resources.canvas = std::move(entry.second);
		shutdown_ebc_resources->push_back(std::move(resources));
	}
	enhanced_encoder_canvases.clear();

	outputs.clear();
	obs_data_array_release(vertical_outputs);
	obs_data_release(current_config);
	obs_frontend_remove_event_callback(frontend_event, this);
	multistream_dock = nullptr;
}
void MultistreamDock::frontend_event(enum obs_frontend_event event, void *private_data)
{
	auto md = (MultistreamDock *)private_data;
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		md->finished_loading = true;
		md->LoadSettingsFile();
		md->LoadVerticalOutputs(false);
		if (!md->newer_version_available.isEmpty()) {
			md->AskUpdate();
		}
	} else if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGED) {
		md->LoadSettingsFile();
	} else if (event == OBS_FRONTEND_EVENT_PROFILE_CHANGING || event == OBS_FRONTEND_EVENT_PROFILE_RENAMED) {
		md->SaveSettings();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		md->SaveSettings();
		md->exiting = true;
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STARTING || event == OBS_FRONTEND_EVENT_STREAMING_STARTED) {
		md->mainStreamButton->setChecked(true);
		md->outputButtonStyle(md->mainStreamButton);
		md->mainStreamButton->setIcon(md->streamActiveIcon);
		md->storeMainStreamEncoders();
	} else if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPING || event == OBS_FRONTEND_EVENT_STREAMING_STOPPED) {
		md->mainStreamButton->setChecked(false);
		md->outputButtonStyle(md->mainStreamButton);
	}
}

void MultistreamDock::LoadSettingsFile()
{
	char *profile = obs_frontend_get_current_profile();
	if (current_config && strcmp(obs_data_get_string(current_config, "name"), profile) == 0) {
		bfree(profile);
		return;
	}
	const char *duplicate = nullptr;
	auto profile_config = obs_frontend_get_profile_config();
	if (profile_config) {
		auto profile_name = config_get_string(profile_config, "AitumMultistream", "ProfileName");
		if (current_config && profile_name && strcmp(obs_data_get_string(current_config, "name"), profile_name) == 0) {
			char **profiles = obs_frontend_get_profiles();
			size_t index = 0;
			char *value = nullptr;
			do {
				value = profiles[index];
				if (value && strcmp(value, profile_name) == 0) {
					duplicate = profile_name;
				}
				index++;
			} while (value);
			bfree(profiles);
			if (!duplicate) {
				obs_data_set_string(current_config, "name", profile);
				bfree(profile);
				blog(LOG_INFO, "[Aitum Multistream] rename profile '%s' to '%s'", profile_name, profile);
				return;
			}
		}
		if (!duplicate && (!profile_name || strcmp(profile_name, profile) != 0)) {
			config_set_string(profile_config, "AitumMultistream", "ProfileName", profile);
			config_save(profile_config);
		}
	}

	obs_data_release(current_config);
	current_config = nullptr;
	char *path = obs_module_config_path("config.json");
	if (!path) {
		bfree(profile);
		return;
	}
	obs_data_t *config = obs_data_create_from_json_file_safe(path, "bak");
	bfree(path);
	if (!config) {
		config = obs_data_create();
		blog(LOG_WARNING, "[Aitum Multistream] No configuration file loaded");
	} else {
		blog(LOG_INFO, "[Aitum Multistream] Loaded configuration file");
	}
	partnerBlockTime = obs_data_get_int(config, "partner_block");

	auto profiles = obs_data_get_array(config, "profiles");
	auto pc = obs_data_array_count(profiles);
	obs_data_t *pd = nullptr;
	for (size_t i = 0; i < pc; i++) {
		obs_data_t *t = obs_data_array_item(profiles, i);
		if (!t) {
			continue;
		}
		auto name = obs_data_get_string(t, "name");
		if (strcmp(profile, name) == 0) {
			pd = t;
			break;
		}
		if (duplicate && strcmp(duplicate, name) == 0) {
			pd = obs_data_create();
			obs_data_apply(pd, t);
			obs_data_release(t);
			obs_data_set_string(pd, "name", profile);
			obs_data_array_push_back(profiles, pd);
			blog(LOG_INFO, "[Aitum Multistream] duplicate profile '%s' to '%s'", duplicate, profile);
			break;
		}
		obs_data_release(t);
	}
	obs_data_array_release(profiles);

	obs_data_release(config);
	if (!pd) {
		current_config = obs_data_create();
		obs_data_set_string(current_config, "name", profile);
		bfree(profile);
		blog(LOG_INFO, "[Aitum Multistream] profile not found");
		LoadSettings();
		return;
	}
	bfree(profile);
	current_config = pd;
	LoadSettings();
}

void MultistreamDock::LoadSettings()
{

	auto outputs2 = obs_data_get_array(current_config, "outputs");
	int idx = 1;
	while (auto item = mainCanvasOutputLayout->itemAt(idx)) {
		auto streamGroup = item->widget();
		mainCanvasOutputLayout->removeWidget(streamGroup);
		RemoveWidget(streamGroup);
	}

	obs_data_array_enum(
		outputs2,
		[](obs_data_t *data2, void *param) {
			auto d = (MultistreamDock *)param;
			d->LoadOutput(data2, false);
		},
		this);
	obs_data_array_release(outputs2);
}

void MultistreamDock::LoadOutput(obs_data_t *output_data, bool vertical)
{
	auto nameChars = obs_data_get_string(output_data, "name");
	auto name = QString::fromUtf8(nameChars);
	if (vertical) {
		for (int i = 0; i < verticalCanvasOutputLayout->count(); i++) {
			auto item = verticalCanvasOutputLayout->itemAt(i);
			auto oName = item->widget()->objectName();
			if (oName == name) {
				return;
			}
		}
	} else {
		for (int i = 1; i < mainCanvasOutputLayout->count(); i++) {
			auto item = mainCanvasOutputLayout->itemAt(i);
			auto oName = item->widget()->objectName();
			if (oName == name) {
				return;
			}
		}
	}
	auto streamButton = new QPushButton;
	for (auto it = outputs.begin(); it != outputs.end(); it++) {
		if (std::get<std::string>(*it) != nameChars) {
			continue;
		}
		if (obs_data_get_bool(output_data, "advanced")) {
			auto output = std::get<obs_output_t *>(*it);
			auto video_encoder = obs_output_get_video_encoder(output);
			if (video_encoder &&
			    strcmp(obs_encoder_get_id(video_encoder), obs_data_get_string(output_data, "video_encoder")) == 0) {
				auto ves = obs_data_get_obj(output_data, "video_encoder_settings");
				obs_encoder_update(video_encoder, ves);
				obs_data_release(ves);
			}
		}
		std::get<QPushButton *>(*it) = streamButton;
	}
	auto streamGroup = new QGroupBox;
	streamGroup->setStyleSheet(outputGroupStyle);
	streamGroup->setObjectName(name);
	auto streamLayout = new QVBoxLayout;

	auto l2 = new QHBoxLayout;

	auto endpoint = QString::fromUtf8(obs_data_get_string(output_data, "stream_server"));
	auto platformIconLabel = new QLabel;
	const bool nativeTikTok = vertical && obs_data_get_bool(output_data, "tiktok_target");
	auto platformIcon = nativeTikTok ? QIcon(":/aitum/media/tiktok.png") :
		ConfigUtils::getPlatformIconFromEndpoint(endpoint);

	platformIconLabel->setPixmap(platformIcon.pixmap(outputPlatformIconSize, outputPlatformIconSize));

	l2->addWidget(platformIconLabel);

	l2->addWidget(new QLabel(name), 1);

	streamButton->setMinimumHeight(30);
	streamButton->setObjectName(QStringLiteral("canvasStream"));
	streamButton->setIcon(streamInactiveIcon);
	streamButton->setCheckable(true);
	streamButton->setChecked(false);
	outputButtonStyle(streamButton);

	if (vertical) {
		std::string output_name = obs_data_get_string(output_data, "name");
		connect(streamButton, &QPushButton::clicked, [this, streamButton, output_name] {
			auto ph = obs_get_proc_handler();
			struct calldata cd;
			calldata_init(&cd);
			calldata_set_string(&cd, "name", output_name.c_str());
			auto config = get_user_config();
			if (streamButton->isChecked()) {
				bool start = true;
				bool warnBeforeStreamStart = config_get_bool(config, "BasicWindow", "WarnBeforeStartingStream");
				if (warnBeforeStreamStart && isVisible()) {
					auto button = QMessageBox::question(
						this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Title")),
						QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Text")),
						QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
					if (button == QMessageBox::No) {
						start = false;
					}
				}
				if (!start || !proc_handler_call(ph, "aitum_vertical_start_stream_output", &cd)) {
					streamButton->setChecked(false);
				}
			} else {
				bool stop = true;
				bool warnBeforeStreamStop = config_get_bool(config, "BasicWindow", "WarnBeforeStoppingStream");
				if (warnBeforeStreamStop && isVisible()) {
					auto button = QMessageBox::question(
						this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Title")),
						QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Text")),
						QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
					if (button == QMessageBox::No) {
						stop = false;
					}
				}
				if (stop) {
					proc_handler_call(ph, "aitum_vertical_stop_stream_output", &cd);
				} else {
					streamButton->setChecked(true);
				}
			}
			calldata_free(&cd);

			outputButtonStyle(streamButton);
		});
	} else {
		connect(streamButton, &QPushButton::clicked, [this, streamButton, output_data] {
			if (streamButton->isChecked()) {
				blog(LOG_INFO, "[Aitum Multistream] start stream clicked '%s'",
				     obs_data_get_string(output_data, "name"));
				if (!StartOutput(output_data, streamButton)) {
					streamButton->setChecked(false);
				}
			} else {
				bool stop = true;
				bool warnBeforeStreamStop =
					config_get_bool(get_user_config(), "BasicWindow", "WarnBeforeStoppingStream");
				if (warnBeforeStreamStop && isVisible()) {
					auto button = QMessageBox::question(
						this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Title")),
						QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStop.Text")),
						QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
					if (button == QMessageBox::No) {
						stop = false;
					}
				}
				if (stop) {
					blog(LOG_INFO, "[Aitum Multistream] stop stream clicked '%s'",
					     obs_data_get_string(output_data, "name"));
					const char *name2 = obs_data_get_string(output_data, "name");
					for (auto it = outputs.begin(); it != outputs.end(); it++) {
						if (std::get<std::string>(*it) != name2) {
							continue;
						}

						obs_queue_task(
							OBS_TASK_GRAPHICS,
							[](void *param) { obs_output_stop((obs_output_t *)param); },
							std::get<obs_output *>(*it), false);
					}
				} else {
					streamButton->setChecked(true);
				}
			}
			outputButtonStyle(streamButton);
		});
	}
	//streamButton->setSizePolicy(sp2);
	streamButton->setToolTip(QString::fromUtf8(obs_module_text("Stream")));
	l2->addWidget(streamButton);
	streamLayout->addLayout(l2);

	streamGroup->setLayout(streamLayout);

	if (vertical) {
		verticalCanvasOutputLayout->addWidget(streamGroup);
	} else {
		mainCanvasOutputLayout->addWidget(streamGroup);
	}
}

static void ensure_directory(char *path)
{
#ifdef _WIN32
	char *backslash = strrchr(path, '\\');
	if (backslash) {
		*backslash = '/';
	}
#endif

	char *slash = strrchr(path, '/');
	if (slash) {
		*slash = 0;
		os_mkdirs(path);
		*slash = '/';
	}

#ifdef _WIN32
	if (backslash) {
		*backslash = '\\';
	}
#endif
}

void MultistreamDock::SaveSettings()
{
	char *path = obs_module_config_path("config.json");
	if (!path) {
		return;
	}
	obs_data_t *config = obs_data_create_from_json_file_safe(path, "bak");
	if (!config) {
		ensure_directory(path);
		config = obs_data_create();
		blog(LOG_WARNING, "[Aitum Multistream] New configuration file");
	}
	obs_data_set_int(config, "partner_block", partnerBlockTime);
	auto profiles = obs_data_get_array(config, "profiles");
	if (!profiles) {
		profiles = obs_data_array_create();
		obs_data_set_array(config, "profiles", profiles);
	}
	obs_data_t *pd = nullptr;
	if (current_config) {
		auto old_name = obs_data_get_string(current_config, "name");
		auto pc = obs_data_array_count(profiles);
		for (size_t i = 0; i < pc; i++) {
			obs_data_t *t = obs_data_array_item(profiles, i);
			if (!t) {
				continue;
			}
			auto name = obs_data_get_string(t, "name");
			if (strcmp(old_name, name) == 0) {
				pd = t;
				break;
			}
			obs_data_release(t);
		}
	}
	if (!pd) {
		pd = obs_data_create();
		obs_data_array_push_back(profiles, pd);
	}
	obs_data_array_release(profiles);
	char *profile = obs_frontend_get_current_profile();
	obs_data_set_string(pd, "name", profile);
	bfree(profile);
	if (current_config) {
		obs_data_apply(pd, current_config);
	}
	obs_data_release(pd);

	if (obs_data_save_json_safe(config, path, "tmp", "bak")) {
		blog(LOG_INFO, "[Aitum Multistream] Saved settings");
	} else {
		blog(LOG_ERROR, "[Aitum Multistream] Failed saving settings");
	}
	obs_data_release(config);
	bfree(path);
}

bool MultistreamDock::StartOutput(obs_data_t *settings, QPushButton *streamButton)
{
	if (!settings) {
		return false;
	}

	bool warnBeforeStreamStart = config_get_bool(get_user_config(), "BasicWindow", "WarnBeforeStartingStream");
	if (warnBeforeStreamStart && isVisible()) {
		auto button = QMessageBox::question(this, QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Title")),
						    QString::fromUtf8(obs_frontend_get_locale_string("ConfirmStart.Text")),
						    QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (button == QMessageBox::No) {
			return false;
		}
	}

	const char *name = obs_data_get_string(settings, "name");
	const bool creating_ebc = obs_data_get_bool(settings, "twitch_enhanced_broadcasting");
	if (creating_ebc) {
		PollDeferredEbcResources();
		if (!deferred_ebc_resources->empty()) {
			QMessageBox::warning(
				this, QStringLiteral("Twitch Enhanced Broadcasting"),
				QStringLiteral("Un grupo de encoders EBC anterior todavía está siendo utilizado por una salida vertical. Detené primero las salidas verticales y volvé a iniciar Twitch."));
			return false;
		}
	}

	for (auto it = outputs.begin(); it != outputs.end(); it++) {
		if (std::get<std::string>(*it) != name) {
			continue;
		}
		const std::string old_settings_name = std::get<std::string>(*it);
		auto old = std::get<obs_output_t *>(*it);
		signal_handler_t *signal = obs_output_get_signal_handler(old);
		signal_handler_disconnect(signal, "start", stream_output_start, this);
		signal_handler_disconnect(signal, "stop", stream_output_stop, this);

		auto group_it = enhanced_encoder_groups.find(old_settings_name);
		if (group_it != enhanced_encoder_groups.end()) {
			DeferredEbcResources resources;
			resources.output = old;
			CaptureEbcEncoders(resources, old);
			resources.group = std::move(group_it->second);
			enhanced_encoder_groups.erase(group_it);
			auto canvas_it = enhanced_encoder_canvases.find(old_settings_name);
			if (canvas_it != enhanced_encoder_canvases.end()) {
				resources.canvas = std::move(canvas_it->second);
				enhanced_encoder_canvases.erase(canvas_it);
			}
			if (obs_output_active(old))
				obs_output_force_stop(old);

			outputs.erase(it);
			if (TryReleaseEbcResources(resources))
				break;

			deferred_ebc_resources->push_back(std::move(resources));
			ScheduleDeferredEbcPoll(this);
			QMessageBox::information(
				this, QStringLiteral("Twitch Enhanced Broadcasting"),
				QStringLiteral("El output EBC anterior se está deteniendo, pero sus encoders todavía están siendo utilizados por otra salida. Cuando terminen de detenerse, iniciá Twitch nuevamente."));
			return false;
		}

		auto service = obs_output_get_service(old);
		if (obs_output_active(old)) {
			obs_output_force_stop(old);
			// Stop is asynchronous. Keep both borrowed/owned resources alive and
			// ask the user to retry after the old output has completely stopped.
			deferred_output_resources->emplace_back(old, service);
			ScheduleDeferredEbcPoll(this);
			outputs.erase(it);
			QMessageBox::information(
				this, QStringLiteral("Aitum Multistream"),
				QStringLiteral("La salida anterior todavía se está deteniendo. Volvé a iniciarla cuando OBS haya terminado de cerrarla."));
			return false;
		}
		obs_output_release(old);
		if (service)
			obs_service_release(service);
		outputs.erase(it);
		break;
	}

	// Twitch Enhanced Broadcasting is an independent Aitum output. It does not
	// depend on OBS's built-in stream being active and never changes YouTube.
	if (obs_data_get_bool(settings, "twitch_enhanced_broadcasting")) {
		const char *server = obs_data_get_string(settings, "stream_server");
		if (!server || !server[0]) server = obs_data_get_string(settings, "server");
		const char *key = obs_data_get_string(settings, "stream_key");
		if (!key || !key[0]) key = obs_data_get_string(settings, "key");
		if (!server || !key || !key[0] ||
		    (strstr(server, "twitch.tv") == nullptr && strstr(server, "contribute.live-video.net") == nullptr)) {
			QMessageBox::warning(this, QStringLiteral("Twitch Enhanced Broadcasting"),
					     QStringLiteral("La opción Enhanced Broadcasting requiere una salida de Twitch válida y una clave de transmisión."));
			return false;
		}

		// Aitum Vertical Canvas exposes its OBS canvas under this stable name.
		// If the plugin/canvas is unavailable, regular horizontal Enhanced Broadcasting
		// remains available as a fallback.
		std::shared_ptr<obs_canvas_t> vertical_canvas;
		obs_canvas_t *vertical_canvas_raw = obs_get_canvas_by_name("Aitum Vertical");
		if (vertical_canvas_raw) {
			obs_video_info vertical_info = {};
			if (obs_canvas_get_video(vertical_canvas_raw) &&
			    obs_canvas_get_video_info(vertical_canvas_raw, &vertical_info) &&
			    vertical_info.base_height > vertical_info.base_width) {
				vertical_canvas = std::shared_ptr<obs_canvas_t>(vertical_canvas_raw, obs_canvas_release);
				blog(LOG_INFO, "[Aitum EBC] Detected Aitum Vertical canvas: %ux%u",
				     vertical_info.base_width, vertical_info.base_height);
			} else {
				blog(LOG_WARNING, "[Aitum EBC] 'Aitum Vertical' exists but does not expose an active portrait video canvas");
				obs_canvas_release(vertical_canvas_raw);
			}
		} else {
			blog(LOG_WARNING, "[Aitum EBC] Aitum Vertical canvas not found; Twitch will receive horizontal canvas only");
		}

		obs_output_t *ebc_output = nullptr;
		TwitchEbcEncoderGroup encoder_group;
		QString ebc_error;
		const char *preset_override = obs_data_get_string(settings, "twitch_ebc_preset");
		if (!CreateTwitchEnhancedBroadcastingOutput(name, server, key, vertical_canvas.get(), preset_override,
						     &ebc_output, encoder_group, ebc_error)) {
			QMessageBox::warning(this, QStringLiteral("Twitch Enhanced Broadcasting"), ebc_error);
			return false;
		}
		if (vertical_canvas)
			enhanced_encoder_canvases[name] = std::move(vertical_canvas);

		config_t *profile_config = obs_frontend_get_profile_config();
		if (profile_config) {
			obs_data_t *output_settings = obs_data_create();
			obs_data_set_string(output_settings, "bind_ip", config_get_string(profile_config, "Output", "BindIP"));
			obs_data_set_string(output_settings, "ip_family", config_get_string(profile_config, "Output", "IPFamily"));
			obs_output_update(ebc_output, output_settings);
			obs_data_release(output_settings);

			const bool use_delay = config_get_bool(profile_config, "Output", "DelayEnable");
			const uint32_t delay_seconds = (uint32_t)config_get_int(profile_config, "Output", "DelaySec");
			const bool preserve_delay = config_get_bool(profile_config, "Output", "DelayPreserve");
			obs_output_set_delay(ebc_output, use_delay ? delay_seconds : 0,
					     preserve_delay ? OBS_OUTPUT_DELAY_PRESERVE : 0);
		}

		// Diagnose the synchronous gates in OBS's RTMP startup path. The stock
		// RTMP output can return false without setting last_error at these gates.
		obs_service_t *ebc_service = obs_output_get_service(ebc_output);
		const bool service_ready = ebc_service && obs_service_can_try_to_connect(ebc_service);
		const char *service_type = ebc_service ? obs_service_get_type(ebc_service) : nullptr;
		const char *service_url = ebc_service
						  ? obs_service_get_connect_info(ebc_service, OBS_SERVICE_CONNECT_INFO_SERVER_URL)
						  : nullptr;
		blog(LOG_INFO, "[Aitum EBC] Preflight service: type=%s can_try=%s server_present=%s",
		     service_type ? service_type : "(null)", service_ready ? "true" : "false",
		     service_url && service_url[0] ? "true" : "false");
		// obs_output_get_service returns a borrowed pointer. Do not release it
		// here; the EBC output keeps the service alive until output teardown.

		size_t video_encoder_count = 0;
		size_t audio_encoder_count = 0;
		for (size_t i = 0; i < MAX_OUTPUT_VIDEO_ENCODERS; ++i) {
			obs_encoder_t *encoder = obs_output_get_video_encoder2(ebc_output, i);
			if (!encoder)
				continue;
			++video_encoder_count;
			const char *encoder_name = obs_encoder_get_name(encoder);
			const char *encoder_id = obs_encoder_get_id(encoder);
			const char *codec = obs_encoder_get_codec(encoder);
			const char *encoder_error = obs_encoder_get_last_error(encoder);
			blog(LOG_INFO, "[Aitum EBC] Video encoder[%zu]: name=%s id=%s codec=%s last_error=%s",
			     i, encoder_name ? encoder_name : "(null)", encoder_id ? encoder_id : "(null)",
			     codec ? codec : "(null)", encoder_error && encoder_error[0] ? encoder_error : "(none)");
		}
		for (size_t i = 0; i < MAX_OUTPUT_AUDIO_ENCODERS; ++i) {
			obs_encoder_t *encoder = obs_output_get_audio_encoder(ebc_output, i);
			if (!encoder)
				continue;
			++audio_encoder_count;
			const char *encoder_name = obs_encoder_get_name(encoder);
			const char *encoder_id = obs_encoder_get_id(encoder);
			const char *codec = obs_encoder_get_codec(encoder);
			const char *encoder_error = obs_encoder_get_last_error(encoder);
			blog(LOG_INFO, "[Aitum EBC] Audio encoder[%zu]: name=%s id=%s codec=%s last_error=%s",
			     i, encoder_name ? encoder_name : "(null)", encoder_id ? encoder_id : "(null)",
			     codec ? codec : "(null)", encoder_error && encoder_error[0] ? encoder_error : "(none)");
		}
		blog(LOG_INFO, "[Aitum EBC] Encoder counts: video=%zu audio=%zu",
		     video_encoder_count, audio_encoder_count);

		auto fail_ebc_preflight = [this, ebc_output](const QString &detail) {
			ReleaseTwitchEnhancedBroadcastingOutput(ebc_output);
			QMessageBox::warning(this, QStringLiteral("Twitch Enhanced Broadcasting"),
					     QStringLiteral("No se pudo preparar Enhanced Broadcasting.\n\nDiagnóstico: %1")
						     .arg(detail));
			return false;
		};

		if (!service_ready) {
			const QString detail =
				QStringLiteral("El servicio RTMP personalizado de OBS no está listo para conectar (server vacío o servicio no disponible).");
			blog(LOG_ERROR, "[Aitum EBC] Preflight failed: %s", detail.toUtf8().constData());
			return fail_ebc_preflight(detail);
		}

		const bool can_begin = obs_output_can_begin_data_capture(ebc_output, 0);
		blog(LOG_INFO, "[Aitum EBC] Preflight obs_output_can_begin_data_capture: %s",
		     can_begin ? "true" : "false");
		if (!can_begin) {
			const QString detail =
				QStringLiteral("OBS no puede iniciar la captura: encoders de vídeo=%1, encoders de audio=%2. Revisá las líneas Video encoder y Audio encoder del registro.")
					.arg(video_encoder_count)
					.arg(audio_encoder_count);
			blog(LOG_ERROR, "[Aitum EBC] Preflight failed: %s", detail.toUtf8().constData());
			return fail_ebc_preflight(detail);
		}

		// This initializes each encoder once here; OBS's RTMP start path calls
		// the same API again, which is idempotent for initialized encoders.
		if (!obs_output_initialize_encoders(ebc_output, 0)) {
			QString detail;
			const char *output_error = obs_output_get_last_error(ebc_output);
			if (output_error && output_error[0])
				detail = QString::fromUtf8(output_error);
			for (size_t i = 0; i < MAX_OUTPUT_VIDEO_ENCODERS; ++i) {
				obs_encoder_t *encoder = obs_output_get_video_encoder2(ebc_output, i);
				if (!encoder)
					continue;
				const char *encoder_error = obs_encoder_get_last_error(encoder);
				if (encoder_error && encoder_error[0]) {
					if (!detail.isEmpty())
						detail += QStringLiteral("\n");
					detail += QStringLiteral("Vídeo %1: %2")
							  .arg(i)
							  .arg(QString::fromUtf8(encoder_error));
				}
			}
			for (size_t i = 0; i < MAX_OUTPUT_AUDIO_ENCODERS; ++i) {
				obs_encoder_t *encoder = obs_output_get_audio_encoder(ebc_output, i);
				if (!encoder)
					continue;
				const char *encoder_error = obs_encoder_get_last_error(encoder);
				if (encoder_error && encoder_error[0]) {
					if (!detail.isEmpty())
						detail += QStringLiteral("\n");
					detail += QStringLiteral("Audio %1: %2")
							  .arg(i)
							  .arg(QString::fromUtf8(encoder_error));
				}
			}
			if (detail.isEmpty())
				detail = QStringLiteral("OBS rechazó la inicialización de los encoders, pero no devolvió un texto de error. Revisá los mensajes [obs-nvenc] y [Aitum EBC] del registro.");
			blog(LOG_ERROR, "[Aitum EBC] Preflight obs_output_initialize_encoders failed: %s",
			     detail.toUtf8().constData());
			return fail_ebc_preflight(detail);
		}

		blog(LOG_INFO, "[Aitum EBC] Preflight passed: service, capture prerequisites and encoder initialization are OK.");

		signal_handler_t *ebc_signal = obs_output_get_signal_handler(ebc_output);
		signal_handler_connect(ebc_signal, "start", stream_output_start, this);
		signal_handler_connect(ebc_signal, "stop", stream_output_stop, this);
		if (!obs_output_start(ebc_output)) {
			const char *last_error_raw = obs_output_get_last_error(ebc_output);
			const QString last_error =
				last_error_raw && last_error_raw[0]
					? QString::fromUtf8(last_error_raw)
					: QStringLiteral("La validación del servicio y la inicialización de los encoders pasaron. OBS falló después, dentro del inicio RTMP o de la ruta de delay.");
			blog(LOG_ERROR, "[Aitum EBC] obs_output_start failed for '%s': %s",
			     name, last_error.toUtf8().constData());

			signal_handler_disconnect(ebc_signal, "start", stream_output_start, this);
			signal_handler_disconnect(ebc_signal, "stop", stream_output_stop, this);
			ReleaseTwitchEnhancedBroadcastingOutput(ebc_output);
			QMessageBox::warning(
				this, QStringLiteral("Twitch Enhanced Broadcasting"),
				QStringLiteral("OBS no pudo iniciar la salida Enhanced Broadcasting de Twitch.\n\nDetalle: %1")
					.arg(last_error));
			return false;
		}

		enhanced_encoder_groups[name] = std::move(encoder_group);
		outputs.push_back({name, ebc_output, streamButton});
		return true;
	}

	obs_encoder_t *venc = nullptr;
	obs_encoder_t *aenc = nullptr;
	auto advanced = obs_data_get_bool(settings, "advanced");
	const bool useInstagramEbcTrack = obs_data_get_bool(settings, "instagram_ebc_reuse");
	const bool useInstagramMainEncoder = obs_data_get_bool(settings, "instagram_main_encoder_reuse");
	const char *instagramServer = obs_data_get_string(settings, "stream_server");
	const char *instagramName = obs_data_get_string(settings, "name");
	const bool instagramDestination = IsInstagramDestination(instagramServer, instagramName);
	if (instagramDestination && !useInstagramEbcTrack && !useInstagramMainEncoder) {
		QMessageBox::warning(
			this, QStringLiteral("Instagram"),
			QString::fromUtf8(obs_module_text("InstagramEbcSelectTrackRequired")));
		return false;
	}
	if (useInstagramMainEncoder) {
		if (!instagramDestination) {
			QMessageBox::warning(this, QStringLiteral("Instagram"),
					     QStringLiteral("El modo de encoder principal solo se puede usar en una salida de Instagram."));
			return false;
		}

		// Exact legacy/original route: reuse OBS's active main streaming output.
		// Do not create, scale, or configure a per-destination encoder.
		auto main_output = obs_frontend_get_streaming_output();
		if (!main_output || !obs_output_active(main_output)) {
			if (main_output)
				obs_output_release(main_output);
			QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputNotActive")),
					     QString::fromUtf8(obs_module_text("MainOutputNotActive")));
			return false;
		}
		venc = obs_output_get_video_encoder(main_output);
		aenc = obs_output_get_audio_encoder(main_output, 0);
		const uint32_t width = venc ? obs_encoder_get_width(venc) : 0;
		const uint32_t height = venc ? obs_encoder_get_height(venc) : 0;
		const bool encodersActive = venc && aenc && obs_encoder_active(venc) && obs_encoder_active(aenc);
		obs_output_release(main_output);
		if (!encodersActive) {
			venc = nullptr;
			aenc = nullptr;
			QMessageBox::warning(this, QStringLiteral("Instagram"),
					     QStringLiteral("La salida principal de OBS no tiene encoders activos para compartir."));
			return false;
		}
		blog(LOG_INFO, "[Aitum Instagram] Reusing the original OBS main output encoder: %ux%u; no new encoders created.",
		     width, height);
	} else if (useInstagramEbcTrack) {
		if (!instagramDestination) {
			QMessageBox::warning(this, QStringLiteral("Instagram"),
					     QStringLiteral("La reutilización de Twitch EBC solo se puede usar en una salida de Instagram."));
			return false;
		}

		const char *sourceName = obs_data_get_string(settings, "instagram_ebc_output_name");
		const int selectedIndex = static_cast<int>(obs_data_get_int(settings, "instagram_ebc_video_index"));
		const uint32_t expectedWidth = static_cast<uint32_t>(obs_data_get_int(settings, "instagram_ebc_width"));
		const uint32_t expectedHeight = static_cast<uint32_t>(obs_data_get_int(settings, "instagram_ebc_height"));
		const uint32_t expectedFpsNum = static_cast<uint32_t>(obs_data_get_int(settings, "instagram_ebc_fps_num"));
		const uint32_t expectedFpsDen = static_cast<uint32_t>(obs_data_get_int(settings, "instagram_ebc_fps_den"));

		obs_output_t *ebcOutput = nullptr;
		for (auto &entry : outputs) {
			const std::string &candidateName = std::get<std::string>(entry);
			if (!sourceName || candidateName != sourceName ||
			    enhanced_encoder_groups.find(candidateName) == enhanced_encoder_groups.end())
				continue;
			auto *candidate = std::get<obs_output_t *>(entry);
			if (candidate && obs_output_active(candidate)) {
				ebcOutput = candidate;
				break;
			}
		}

		if (!ebcOutput || selectedIndex < 0 || !expectedWidth || !expectedHeight ||
		    !expectedFpsNum || !expectedFpsDen) {
			QMessageBox::warning(
				this, QStringLiteral("Instagram"),
				QString::fromUtf8(obs_module_text("InstagramEbcTrackNotAvailable")));
			blog(LOG_WARNING, "[Aitum Instagram] Selected Twitch EBC source '%s' is not active or its saved track metadata is incomplete.",
			     sourceName ? sourceName : "(null)");
			return false;
		}

		venc = obs_output_get_video_encoder2(ebcOutput, static_cast<size_t>(selectedIndex));
		uint32_t actualFpsNum = 0;
		uint32_t actualFpsDen = 0;
		const bool frameRateAvailable = GetInstagramEbcEncoderFrameRate(venc, actualFpsNum, actualFpsDen);
		const bool selectedTrackMatches = venc && obs_encoder_active(venc) &&
			obs_encoder_get_width(venc) == expectedWidth &&
			obs_encoder_get_height(venc) == expectedHeight &&
			frameRateAvailable && actualFpsNum == expectedFpsNum &&
			actualFpsDen == expectedFpsDen;
		if (!selectedTrackMatches) {
			venc = nullptr;
			QMessageBox::warning(
				this, QStringLiteral("Instagram"),
				QString::fromUtf8(obs_module_text("InstagramEbcTrackNotAvailable")));
			blog(LOG_WARNING,
			     "[Aitum Instagram] Twitch EBC track %d from '%s' no longer matches the saved signature %ux%u @ %u/%u FPS. No fallback encoder will be created.",
			     selectedIndex, sourceName, expectedWidth, expectedHeight, expectedFpsNum, expectedFpsDen);
			return false;
		}

		// Share both existing Twitch encoders. OBS takes its own references when
		// these are assigned to the Instagram RTMP output below.
		aenc = obs_output_get_audio_encoder(ebcOutput, 0);
		if (!aenc || !obs_encoder_active(aenc)) {
			venc = nullptr;
			aenc = nullptr;
			QMessageBox::warning(
				this, QStringLiteral("Instagram"),
				QStringLiteral("La salida EBC de Twitch no tiene una pista de audio activa para compartir."));
			return false;
		}

		blog(LOG_INFO, "[Aitum Instagram] Reusing Twitch EBC output '%s' video track %d: %ux%u @ %u/%u FPS; no new encoders created.",
		     sourceName, selectedIndex, expectedWidth, expectedHeight, expectedFpsNum, expectedFpsDen);
	} else if (advanced) {
		auto venc_name = obs_data_get_string(settings, "video_encoder");
		if (!venc_name || venc_name[0] == '\0') {
			//use main encoder
			auto main_output = obs_frontend_get_streaming_output();
			if (!obs_output_active(main_output)) {
				obs_output_release(main_output);
				blog(LOG_WARNING, "[Aitum Multistream] failed to start stream '%s' because main was not started",
				     obs_data_get_string(settings, "name"));
				QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputNotActive")),
						     QString::fromUtf8(obs_module_text("MainOutputNotActive")));
				return false;
			}
			auto vei = (int)obs_data_get_int(settings, "video_encoder_index");
			venc = obs_output_get_video_encoder2(main_output, vei);
			obs_output_release(main_output);
			if (!venc) {
				blog(LOG_WARNING,
				     "[Aitum Multistream] failed to start stream '%s' because encoder index %d was not found",
				     obs_data_get_string(settings, "name"), vei);
				QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputEncoderIndexNotFound")),
						     QString::fromUtf8(obs_module_text("MainOutputEncoderIndexNotFound")));
				return false;
			}
		} else {
			obs_data_t *s = nullptr;
			auto ves = obs_data_get_obj(settings, "video_encoder_settings");
			if (ves) {
				s = obs_data_create();
				obs_data_apply(s, ves);
				obs_data_release(ves);
			}
			std::string video_encoder_name = "aitum_multi_video_encoder_";
			video_encoder_name += name;
			venc = obs_video_encoder_create(venc_name, video_encoder_name.c_str(), s, nullptr);
			obs_data_release(s);
			obs_encoder_set_video(venc, obs_get_video());
			auto divisor = obs_data_get_int(settings, "frame_rate_divisor");
			if (divisor > 1) {
				obs_encoder_set_frame_rate_divisor(venc, (uint32_t)divisor);
			}

			bool scale = obs_data_get_bool(settings, "scale");
			if (scale) {
				obs_encoder_set_scaled_size(venc, (uint32_t)obs_data_get_int(settings, "width"),
							    (uint32_t)obs_data_get_int(settings, "height"));
				obs_encoder_set_gpu_scale_type(venc, (obs_scale_type)obs_data_get_int(settings, "scale_type"));
			}
		}
		auto aenc_name = obs_data_get_string(settings, "audio_encoder");
		if (!aenc_name || aenc_name[0] == '\0') {
			//use main encoder
			auto main_output = obs_frontend_get_streaming_output();
			if (!obs_output_active(main_output)) {
				obs_output_release(main_output);
				blog(LOG_WARNING, "[Aitum Multistream] failed to start stream '%s' because main was not started",
				     obs_data_get_string(settings, "name"));
				QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputNotActive")),
						     QString::fromUtf8(obs_module_text("MainOutputNotActive")));
				return false;
			}
			auto aei = (int)obs_data_get_int(settings, "audio_encoder_index");
			aenc = obs_output_get_audio_encoder(main_output, aei);
			obs_output_release(main_output);
			if (!aenc) {
				blog(LOG_WARNING,
				     "[Aitum Multistream] failed to start stream '%s' because encoder index %d was not found",
				     obs_data_get_string(settings, "name"), aei);
				QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputEncoderIndexNotFound")),
						     QString::fromUtf8(obs_module_text("MainOutputEncoderIndexNotFound")));
				return false;
			}
		} else {
			obs_data_t *s = nullptr;
			auto aes = obs_data_get_obj(settings, "audio_encoder_settings");
			if (aes) {
				s = obs_data_create();
				obs_data_apply(s, aes);
				obs_data_release(aes);
			}
			std::string audio_encoder_name = "aitum_multi_audio_encoder_";
			audio_encoder_name += name;
			aenc = obs_audio_encoder_create(aenc_name, audio_encoder_name.c_str(), s,
							obs_data_get_int(settings, "audio_track"), nullptr);
			obs_data_release(s);
			obs_encoder_set_audio(aenc, obs_get_audio());
		}
	} else {
		auto main_output = obs_frontend_get_streaming_output();
		venc = main_output ? obs_output_get_video_encoder(main_output) : nullptr;
		if (!venc || !obs_output_active(main_output)) {
			obs_output_release(main_output);
			blog(LOG_WARNING, "[Aitum Multistream] failed to start stream '%s' because main was not started",
			     obs_data_get_string(settings, "name"));
			QMessageBox::warning(this, QString::fromUtf8(obs_module_text("MainOutputNotActive")),
					     QString::fromUtf8(obs_module_text("MainOutputNotActive")));
			return false;
		}

		aenc = obs_output_get_audio_encoder(main_output, 0);
		obs_output_release(main_output);
	}
	if (!aenc || !venc) {
		return false;
	}
	auto server = obs_data_get_string(settings, "stream_server");
	if (!server || !strlen(server)) {
		server = obs_data_get_string(settings, "server");
		if (server && strlen(server)) {
			obs_data_set_string(settings, "stream_server", server);
		}
	}
	bool whip = strstr(server, "whip") != nullptr;
	auto s = obs_data_create();
	obs_data_set_string(s, "server", server);
	auto key = obs_data_get_string(settings, "stream_key");
	if (!key || !strlen(key)) {
		key = obs_data_get_string(settings, "key");
		if (key && strlen(key)) {
			obs_data_set_string(settings, "stream_key", key);
		}
	}
	if (whip) {
		obs_data_set_string(s, "bearer_token", key);
	} else {
		obs_data_set_string(s, "key", key);
	}
	//use_auth
	//username
	//password
	std::string service_name = "aitum_multi_service_";
	service_name += name;
	auto service = obs_service_create(whip ? "whip_custom" : "rtmp_custom", service_name.c_str(), s, nullptr);
	obs_data_release(s);

	const char *type = obs_service_get_preferred_output_type(service);
	if (!type) {
		type = "rtmp_output";
		if (strncmp(server, "ftl", 3) == 0) {
			type = "ftl_output";
		} else if (strncmp(server, "rtmp", 4) != 0) {
			type = "ffmpeg_mpegts_muxer";
		}
	}
	std::string output_name = "aitum_multi_output_";
	output_name += name;
	auto output = obs_output_create(type, output_name.c_str(), nullptr, nullptr);
	obs_output_set_service(output, service);

	config_t *config = obs_frontend_get_profile_config();
	if (config) {
		obs_data_t *output_settings = obs_data_create();
		obs_data_set_string(output_settings, "bind_ip", config_get_string(config, "Output", "BindIP"));
		obs_data_set_string(output_settings, "ip_family", config_get_string(config, "Output", "IPFamily"));
		obs_output_update(output, output_settings);
		obs_data_release(output_settings);

		bool useDelay = config_get_bool(config, "Output", "DelayEnable");
		auto delaySec = (uint32_t)config_get_int(config, "Output", "DelaySec");
		bool preserveDelay = config_get_bool(config, "Output", "DelayPreserve");
		obs_output_set_delay(output, useDelay ? delaySec : 0, preserveDelay ? OBS_OUTPUT_DELAY_PRESERVE : 0);
	}

	signal_handler_t *signal = obs_output_get_signal_handler(output);
	signal_handler_disconnect(signal, "start", stream_output_start, this);
	signal_handler_disconnect(signal, "stop", stream_output_stop, this);
	signal_handler_connect(signal, "start", stream_output_start, this);
	signal_handler_connect(signal, "stop", stream_output_stop, this);

	//for (size_t i = 0; i < MAX_OUTPUT_VIDEO_ENCODERS; i++) {
	//auto venc = obs_output_get_video_encoder2(main_output, 0);
	//for (size_t i = 0; i < MAX_OUTPUT_AUDIO_ENCODERS; i++) {
	//obs_output_get_audio_encoder(main_output, 0);

	obs_output_set_video_encoder(output, venc);
	obs_output_set_audio_encoder(output, aenc, 0);

	obs_output_start(output);

	outputs.push_back({obs_data_get_string(settings, "name"), output, streamButton});

	return true;
}

void MultistreamDock::stream_output_start(void *data, calldata_t *calldata)
{
	auto md = (MultistreamDock *)data;
	auto output = (obs_output_t *)calldata_ptr(calldata, "output");
	if (md->vendor) {
		auto d = obs_data_create();
		auto name = obs_output_get_name(output);
		if (name) {
			obs_data_set_string(d, "name", name);
		}
		obs_websocket_vendor_emit_event(md->vendor, "output_started", d);
		obs_data_release(d);
	}
	for (auto it = md->outputs.begin(); it != md->outputs.end(); it++) {
		if (std::get<obs_output_t *>(*it) != output) {
			continue;
		}
		auto button = std::get<QPushButton *>(*it);
		if (!button->isChecked()) {
			QMetaObject::invokeMethod(
				button,
				[button, md] {
					button->setChecked(true);
					md->outputButtonStyle(button);
				},
				Qt::QueuedConnection);
		}
	}
}

void MultistreamDock::stream_output_stop(void *data, calldata_t *calldata)
{
	auto md = (MultistreamDock *)data;
	auto *raw_output = (obs_output_t *)calldata_ptr(calldata, "output");
	if (!md || !raw_output)
		return;

	// OBS may emit this signal from an RTMP worker thread. Retain the output
	// immediately, then do all dock/map/UI work on the Qt thread.
	std::shared_ptr<obs_output_t> output_ref;
	if (auto *reference = obs_output_get_ref(raw_output)) {
		output_ref = std::shared_ptr<obs_output_t>(reference, [](obs_output_t *output) {
			obs_output_release(output);
		});
	}
	if (!output_ref)
		return;

	QMetaObject::invokeMethod(md, [md, output_ref] {
		auto *output = output_ref.get();
		if (md->vendor) {
			auto d = obs_data_create();
			auto name = obs_output_get_name(output);
			if (name)
				obs_data_set_string(d, "name", name);
			obs_websocket_vendor_emit_event(md->vendor, "output_stopped", d);
			obs_data_release(d);
		}

		for (auto it = md->outputs.begin(); it != md->outputs.end(); ++it) {
			if (std::get<obs_output_t *>(*it) != output)
				continue;

			auto *button = std::get<QPushButton *>(*it);
			if (button && button->isChecked()) {
				button->setChecked(false);
				md->outputButtonStyle(button);
			}

			const std::string output_settings_name = std::get<std::string>(*it);
			auto group_it = md->enhanced_encoder_groups.find(output_settings_name);
			const bool is_ebc = group_it != md->enhanced_encoder_groups.end();
			if (is_ebc) {
				DeferredEbcResources resources;
				CaptureEbcEncoders(resources, output);
				resources.group = std::move(group_it->second);
				md->enhanced_encoder_groups.erase(group_it);

				auto canvas_it = md->enhanced_encoder_canvases.find(output_settings_name);
				if (canvas_it != md->enhanced_encoder_canvases.end()) {
					resources.canvas = std::move(canvas_it->second);
					md->enhanced_encoder_canvases.erase(canvas_it);
				}

				if (md->exiting) {
					// Transfer the dock-owned output reference to process-lifetime
					// storage; OBS itself is already shutting down.
					resources.output = output;
					shutdown_ebc_resources->push_back(std::move(resources));
				} else {
					// The stop signal normally means the RTMP output is inactive.
					// If it is not, retain it together with its borrowed service.
					if (obs_output_active(output)) {
						resources.output = output;
					} else {
						ReleaseTwitchEnhancedBroadcastingOutput(output);
					}

					if (resources.output || EbcEncodersStillActive(resources)) {
						deferred_ebc_resources->push_back(std::move(resources));
						ScheduleDeferredEbcPoll(md);
					} else {
						TryReleaseEbcResources(resources);
					}
				}
			} else if (md->exiting) {
				shutdown_output_resources->emplace_back(output, obs_output_get_service(output));
			} else if (obs_output_active(output)) {
				// Unexpected for a stop callback, but never release an active output.
				deferred_output_resources->emplace_back(output, obs_output_get_service(output));
				ScheduleDeferredEbcPoll(md);
			} else {
				auto *service = obs_output_get_service(output);
				obs_output_release(output);
				if (service)
					obs_service_release(service);
			}

			md->outputs.erase(it);
			break;
		}
	}, Qt::QueuedConnection);
}
void MultistreamDock::ApiInfo(QString info)
{
	auto d = obs_data_create_from_json(info.toUtf8().constData());
	if (!d) {
		return;
	}
	auto data_obj = obs_data_get_obj(d, "data");
	obs_data_release(d);
	if (!data_obj) {
		return;
	}
	auto version = obs_data_get_string(data_obj, "version");
	int major;
	int minor;
	int patch;
	if (sscanf(version, "%d.%d.%d", &major, &minor, &patch) == 3) {
		auto sv = MAKE_SEMANTIC_VERSION(major, minor, patch);
		if (sv > MAKE_SEMANTIC_VERSION(PROJECT_VERSION_MAJOR, PROJECT_VERSION_MINOR, PROJECT_VERSION_PATCH)) {
			newer_version_available = QString::fromUtf8(version);
			configButton->setStyleSheet(QString::fromUtf8("background: rgb(192,128,0);"));
			if (finished_loading) {
				AskUpdate();
			}
		}
	}
	time_t current_time = time(nullptr);
	if (current_time < partnerBlockTime || current_time - partnerBlockTime > 1209600) {
		obs_data_array_t *blocks = obs_data_get_array(data_obj, "partnerBlocks");
		size_t count = obs_data_array_count(blocks);
		size_t added_count = 0;
		for (size_t i = count; i > 0; i--) {
			obs_data_t *block = obs_data_array_item(blocks, i - 1);
			auto block_type = obs_data_get_string(block, "type");
			QBoxLayout *layout = nullptr;
			if (strcmp(block_type, "LINK") == 0) {
				auto button = new QPushButton(QString::fromUtf8(obs_data_get_string(block, "label")));
				button->setStyleSheet(QString::fromUtf8(obs_data_get_string(block, "qss")));
				auto url = QString::fromUtf8(obs_data_get_string(block, "data"));
				connect(button, &QPushButton::clicked, [url] { QDesktopServices::openUrl(QUrl(url)); });
				auto buttonRow = new QHBoxLayout;
				buttonRow->setContentsMargins(8, 0, 8, 0);
				buttonRow->setSpacing(8);
				buttonRow->addWidget(button);
				layout = buttonRow;
			} else if (strcmp(block_type, "IMAGE") == 0) {
				auto image_data = QString::fromUtf8(obs_data_get_string(block, "data"));
				if (image_data.startsWith("data:image/")) {
					auto pos = image_data.indexOf(";");
					auto format = image_data.mid(11, pos - 11);
					QImage image;
					if (image.loadFromData(QByteArray::fromBase64(image_data.mid(pos + 7).toUtf8().constData()),
							       format.toUtf8().constData())) {
						auto label = new AspectRatioPixmapLabel;
						label->setPixmap(QPixmap::fromImage(image));
						label->setAlignment(Qt::AlignCenter);
						label->setStyleSheet(QString::fromUtf8(obs_data_get_string(block, "qss")));
						auto labelRow = new QHBoxLayout;
						labelRow->addWidget(label, 1, Qt::AlignCenter);
						layout = labelRow;
					}
				}
			}
			if (layout) {
				added_count++;
				if (i == 1) {
					auto closeButton = new QPushButton("🞫");
					connect(closeButton, &QPushButton::clicked, [this, added_count] {
						for (size_t j = 0; j < added_count; j++) {
							auto item = mainLayout->takeAt(1);
							RemoveLayoutItem(item);
						}
						partnerBlockTime = time(nullptr);
						SaveSettings();
					});
					layout->addWidget(closeButton);
				}
				mainLayout->insertLayout(1, layout, 0);
			}
			obs_data_release(block);
		}
		obs_data_array_release(blocks);
	}
	obs_data_release(data_obj);
}

void MultistreamDock::LoadVerticalOutputs(bool firstLoad)
{
	auto ph = obs_get_proc_handler();
	struct calldata cd;
	calldata_init(&cd);
	if (!proc_handler_call(ph, "aitum_vertical_get_stream_settings", &cd)) {
		if (firstLoad) {                                         // only display warning on first load
			showVerticalWarning(verticalCanvasOutputLayout); // show warning
		}
		calldata_free(&cd);
		return;
	}

	if (vertical_outputs) {
		obs_data_array_release(vertical_outputs);
	}
	vertical_outputs = (obs_data_array_t *)calldata_ptr(&cd, "outputs");

	calldata_free(&cd);
	int idx = 0;
	while (auto item = verticalCanvasOutputLayout->itemAt(idx)) {
		auto streamGroup = item->widget();
		verticalCanvasOutputLayout->removeWidget(streamGroup);
		RemoveWidget(streamGroup);
	}

	obs_data_array_enum(
		vertical_outputs,
		[](obs_data_t *data2, void *param) {
			auto d = (MultistreamDock *)param;
			d->LoadOutput(data2, true);
		},
		this);
}

void MultistreamDock::storeMainStreamEncoders()
{
	if (!current_config) {
		return;
	}
	struct obs_video_info ovi = {0};
	obs_get_video_info(&ovi);
	double fps = ovi.fps_den > 0 ? (double)ovi.fps_num / (double)ovi.fps_den : 0.0;
	auto output = obs_frontend_get_streaming_output();
	bool found = false;
	for (auto i = 0; i < MAX_OUTPUT_VIDEO_ENCODERS; i++) {
		auto encoder = obs_output_get_video_encoder2(output, i);
		QString settingName = QString::fromUtf8("video_encoder_description") + QString::number(i);
		if (encoder) {
			found = true;
			auto mainEncoderDescription = QString::number(obs_encoder_get_width(encoder)) + "x" +
						      QString::number(obs_encoder_get_height(encoder));
			auto divisor = obs_encoder_get_frame_rate_divisor(encoder);
			if (divisor > 0) {
				mainEncoderDescription +=
					QString::fromUtf8(" ") + QString::number(fps / divisor, 'g', 4) + QString::fromUtf8("fps");
			}

			auto settings = obs_encoder_get_settings(encoder);
			auto bitrate = settings ? obs_data_get_int(settings, "bitrate") : 0;
			if (bitrate > 0) {
				mainEncoderDescription +=
					QString::fromUtf8(" ") + QString::number(bitrate) + QString::fromUtf8("Kbps");
			}
			obs_data_release(settings);

			obs_data_set_string(current_config, settingName.toUtf8().constData(),
					    mainEncoderDescription.toUtf8().constData());

		} else if (found && obs_data_has_user_value(current_config, settingName.toUtf8().constData())) {
			obs_data_unset_user_value(current_config, settingName.toUtf8().constData());
		}
	}
	obs_output_release(output);
}

void MultistreamDock::AskUpdate()
{
	auto parts = newer_version_available.split(".");
	if (parts.count() < 3) {
		return;
	}
	int major = parts.value(0).toInt();
	int minor = parts.value(1).toInt();
	int patch = parts.value(2).toInt();
	auto sv = MAKE_SEMANTIC_VERSION(major, minor, patch);

	char *path = obs_module_config_path("config.json");
	if (!path) {
		return;
	}

	obs_data_t *config = obs_data_create_from_json_file_safe(path, "bak");

	auto skip_version = config ? obs_data_get_int(config, "skip_version") : 0;
	if (sv == skip_version) {
		obs_data_release(config);
		bfree(path);
		return;
	}

	auto main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());

	QMessageBox mb(QMessageBox::Question, QString::fromUtf8(obs_frontend_get_locale_string("Updater.Title")),
		       QString::fromUtf8(obs_frontend_get_locale_string("Updater.Text")) + " " +
			       QString::fromUtf8(obs_module_text("AitumMultistream")) + " " + newer_version_available,
		       QMessageBox::StandardButtons(), main_window);
	auto update = mb.addButton(QString::fromUtf8(obs_frontend_get_locale_string("Updater.UpdateNow")), QMessageBox::YesRole);
	auto remind =
		mb.addButton(QString::fromUtf8(obs_frontend_get_locale_string("Updater.RemindMeLater")), QMessageBox::RejectRole);
	auto skip = mb.addButton(QString::fromUtf8(obs_frontend_get_locale_string("Updater.Skip")), QMessageBox::NoRole);
	mb.setDefaultButton(remind);
	mb.exec();
	if (mb.clickedButton() == update) {
		QDesktopServices::openUrl(QUrl(QString::fromUtf8("https://aitum.tv/download/multi")));
	} else if (mb.clickedButton() == skip) {
		if (!config) {
			config = obs_data_create();
		}
		obs_data_set_int(config, "skip_version", sv);
		if (obs_data_save_json_safe(config, path, "tmp", "bak")) {
			blog(LOG_INFO, "[Aitum Multistream] Saved settings");
		} else {
			blog(LOG_ERROR, "[Aitum Multistream] Failed saving settings");
		}
	}
	obs_data_release(config);
	bfree(path);
}

void MultistreamDock::LoadWebsocket()
{
	if (vendor) {
		return;
	}
	vendor = obs_websocket_register_vendor("aitum-multistream");
	if (!vendor) {
		blog(LOG_ERROR, "[Aitum Multistream] Failed to register websocket vendor");
		return;
	}
	obs_websocket_vendor_register_request(vendor, "version", vendor_request_version, this);
	obs_websocket_vendor_register_request(vendor, "get_outputs", vendor_request_get_outputs, this);
	obs_websocket_vendor_register_request(vendor, "start_output", vendor_request_start_output, this);
	obs_websocket_vendor_register_request(vendor, "stop_output", vendor_request_stop_output, this);
}

void MultistreamDock::vendor_request_version(obs_data_t *request_data, obs_data_t *response_data, void *self)
{
	UNUSED_PARAMETER(request_data);
	UNUSED_PARAMETER(self);
	obs_data_set_string(response_data, "version", PROJECT_VERSION);
	obs_data_set_bool(response_data, "success", true);
}

void MultistreamDock::vendor_request_get_outputs(obs_data_t *request_data, obs_data_t *response_data, void *self)
{
	UNUSED_PARAMETER(request_data);
	auto md = (MultistreamDock *)self;
	auto outputs3 = obs_data_array_create();
	auto outputs2 = obs_data_get_array(md->current_config, "outputs");
	obs_data_array_enum(
		outputs2,
		[](obs_data_t *o, void *data) {
			auto outputs3 = (obs_data_array_t *)data;
			auto o2 = obs_data_create();
			obs_data_set_string(o2, "name", obs_data_get_string(o, "name"));
			obs_data_set_bool(o2, "vertical", false);
			obs_data_array_push_back(outputs3, o2);
			obs_data_release(o2);
		},
		outputs3);
	obs_data_array_release(outputs2);
	if (md->vertical_outputs) {
		obs_data_array_enum(
			md->vertical_outputs,
			[](obs_data_t *o, void *data) {
				auto outputs3 = (obs_data_array_t *)data;
				auto o2 = obs_data_create();
				obs_data_set_string(o2, "name", obs_data_get_string(o, "name"));
				obs_data_set_bool(o2, "vertical", true);
				obs_data_array_push_back(outputs3, o2);
				obs_data_release(o2);
			},
			outputs3);
	}
	obs_data_set_array(response_data, "outputs", outputs3);
	obs_data_array_release(outputs3);
	obs_data_set_bool(response_data, "success", true);
}

void MultistreamDock::vendor_request_start_output(obs_data_t *request_data, obs_data_t *response_data, void *self)
{
	auto md = (MultistreamDock *)self;
	auto name = obs_data_get_string(request_data, "name");
	if (!name || !strlen(name)) {
		obs_data_set_bool(response_data, "success", false);
		obs_data_set_string(response_data, "error", "Missing name");
		return;
	}
	auto success = false;
	auto sb = &success;
	QMetaObject::invokeMethod(
		md,
		[md, sb, name] {
			for (int i = 1; i < md->mainCanvasOutputLayout->count(); i++) {
				auto item = md->mainCanvasOutputLayout->itemAt(i);
				auto w = item->widget();
				if (!w) {
					continue;
				}
				auto oName = w->objectName().toStdString();
				if (oName == name) {
					auto button = w->findChild<QPushButton *>(QStringLiteral("canvasStream"));
					if (button && !button->isChecked()) {
						QMetaObject::invokeMethod(
							button, [button] { button->click(); }, Qt::QueuedConnection);
					}
					*sb = true;
					return;
				}
			}
			for (int i = 0; i < md->verticalCanvasOutputLayout->count(); i++) {
				auto item = md->verticalCanvasOutputLayout->itemAt(i);
				auto w = item->widget();
				if (!w) {
					continue;
				}
				auto oName = w->objectName().toStdString();
				if (oName == name) {
					auto button = w->findChild<QPushButton *>(QStringLiteral("canvasStream"));
					if (button && !button->isChecked()) {
						QMetaObject::invokeMethod(
							button, [button] { button->click(); }, Qt::QueuedConnection);
					}
					*sb = true;
					return;
				}
			}
		},
		Qt::BlockingQueuedConnection);
	if (success) {
		obs_data_set_bool(response_data, "success", true);
	} else {
		obs_data_set_string(response_data, "error", "Output not found");
		obs_data_set_bool(response_data, "success", false);
	}
}

void MultistreamDock::vendor_request_stop_output(obs_data_t *request_data, obs_data_t *response_data, void *self)
{
	auto md = (MultistreamDock *)self;
	auto name = obs_data_get_string(request_data, "name");
	if (!name || !strlen(name)) {
		obs_data_set_bool(response_data, "success", false);
		obs_data_set_string(response_data, "error", "Missing name");
		return;
	}
	auto success = false;
	auto sb = &success;
	QMetaObject::invokeMethod(
		md,
		[md, sb, name] {
			for (int i = 1; i < md->mainCanvasOutputLayout->count(); i++) {
				auto item = md->mainCanvasOutputLayout->itemAt(i);
				auto w = item->widget();
				if (!w) {
					continue;
				}
				auto oName = w->objectName().toStdString();
				if (oName == name) {
					auto button = w->findChild<QPushButton *>(QStringLiteral("canvasStream"));
					if (button && button->isChecked()) {
						QMetaObject::invokeMethod(
							button, [button] { button->click(); }, Qt::QueuedConnection);
					}
					*sb = true;
					return;
				}
			}
			for (int i = 0; i < md->verticalCanvasOutputLayout->count(); i++) {
				auto item = md->verticalCanvasOutputLayout->itemAt(i);
				auto w = item->widget();
				if (!w) {
					continue;
				}
				auto oName = w->objectName().toStdString();
				if (oName == name) {
					auto button = w->findChild<QPushButton *>(QStringLiteral("canvasStream"));
					if (button && button->isChecked()) {
						QMetaObject::invokeMethod(
							button, [button] { button->click(); }, Qt::QueuedConnection);
					}
					*sb = true;
					return;
				}
			}
		},
		Qt::BlockingQueuedConnection);
	if (success) {
		obs_data_set_bool(response_data, "success", true);
	} else {
		obs_data_set_string(response_data, "error", "Output not found");
		obs_data_set_bool(response_data, "success", false);
	}
}

AspectRatioPixmapLabel::AspectRatioPixmapLabel(QWidget *parent) : QLabel(parent)
{
	setMinimumSize(1, 1);
	setScaledContents(false);
}

void AspectRatioPixmapLabel::setPixmap(const QPixmap &p)
{
	pix = p;
	QLabel::setPixmap(scaledPixmap());
}

int AspectRatioPixmapLabel::heightForWidth(int width) const
{
	return pix.isNull() ? height() : (pix.height() * width) / pix.width();
}

QSize AspectRatioPixmapLabel::sizeHint() const
{
	int w = width();
	return QSize(w, heightForWidth(w));
}

QPixmap AspectRatioPixmapLabel::scaledPixmap() const
{
	return pix.scaled(size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

void AspectRatioPixmapLabel::resizeEvent(QResizeEvent *e)
{
	UNUSED_PARAMETER(e);
	if (!pix.isNull()) {
		QLabel::setPixmap(scaledPixmap());
	}
}

