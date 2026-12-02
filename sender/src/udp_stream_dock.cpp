#include "udp_stream_dock.hpp"

#include "udp_stream_sender.hpp"

extern "C"
{
#include <obs-data.h>
}

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace
{
	constexpr const char *kSettingsKey = "obs_udpjpeg_stream";
	constexpr const char *kIpKey = "ip";
	constexpr const char *kPortKey = "port";
	constexpr const char *kCodecKey = "codec";
	constexpr const char *kH264EncoderKey = "h264_encoder";
	constexpr const char *kTurboKey = "turbo";
	constexpr const char *kOutputWidthKey = "output_width";
	constexpr const char *kTargetFpsKey = "target_fps";
	constexpr const char *kJpegQualityKey = "jpeg_quality";
	constexpr const char *kAdaptiveKey = "adaptive";
	constexpr const char *kH264BitrateKey = "h264_bitrate_kbps";
}

UdpStreamDock::UdpStreamDock(QWidget *parent) : QWidget(parent), sender_(new UdpStreamSender())
{
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(12, 12, 12, 12);
	layout->setSpacing(10);

	auto *form = new QFormLayout();
	form->setVerticalSpacing(10);
	form->setHorizontalSpacing(10);
	setMinimumHeight(450);

	ip_edit_ = new QLineEdit(this);
	ip_edit_->setText("127.0.0.1");
	form->addRow("UDP IP", ip_edit_);

	port_edit_ = new QLineEdit(this);
	port_edit_->setText("5000");
	form->addRow("UDP Port", port_edit_);

	codec_combo_ = new QComboBox(this);
	codec_combo_->addItem("JPEG", "jpeg");
	codec_combo_->addItem("H.264", "h264");
	form->addRow("Codec", codec_combo_);

	h264_encoder_combo_ = new QComboBox(this);
	RefreshH264Encoders();
	form->addRow("H.264 encoder", h264_encoder_combo_);

	output_width_spin_ = new QSpinBox(this);
	output_width_spin_->setRange(0, 7680);
	output_width_spin_->setSingleStep(160);
	output_width_spin_->setSpecialValueText("OBS output");
	output_width_spin_->setSuffix(" px");
	form->addRow("Maximum width", output_width_spin_);

	target_fps_spin_ = new QSpinBox(this);
	target_fps_spin_->setRange(1, 240);
	target_fps_spin_->setSuffix(" fps");
	target_fps_spin_->setValue(60);
	form->addRow("Maximum frame rate", target_fps_spin_);

	jpeg_quality_spin_ = new QSpinBox(this);
	jpeg_quality_spin_->setRange(40, 100);
	jpeg_quality_spin_->setSingleStep(5);
	jpeg_quality_spin_->setValue(90);
	form->addRow("JPEG quality", jpeg_quality_spin_);

	h264_bitrate_spin_ = new QSpinBox(this);
	h264_bitrate_spin_->setRange(500, 50000);
	h264_bitrate_spin_->setSingleStep(500);
	h264_bitrate_spin_->setSuffix(" kbps");
	h264_bitrate_spin_->setValue(6000);
	form->addRow("H.264 bitrate", h264_bitrate_spin_);

	layout->addLayout(form);

	toggle_button_ = new QPushButton("Start", this);
	connect(toggle_button_, &QPushButton::clicked, this, &UdpStreamDock::ToggleStreaming);
	layout->addWidget(toggle_button_);

	turbo_checkbox_ = new QCheckBox("Turbo", this);
	layout->addWidget(turbo_checkbox_);

	adaptive_checkbox_ = new QCheckBox("Adapt stream to receiver feedback", this);
	adaptive_checkbox_->setChecked(true);
	layout->addWidget(adaptive_checkbox_);
	connect(codec_combo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
					[this]
					{ UpdateUi(); });

	status_label_ = new QLabel("Idle", this);
	status_label_->setWordWrap(true);
	status_label_->setMinimumHeight(88);
	status_label_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	layout->addWidget(status_label_);
	layout->addStretch();

	status_timer_ = new QTimer(this);
	connect(status_timer_, &QTimer::timeout, this, &UdpStreamDock::RefreshStatus);
	status_timer_->start(500);
}

UdpStreamDock::~UdpStreamDock()
{
	delete sender_;
}

void UdpStreamDock::Save(obs_data_t *save_data) const
{
	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, kIpKey, ip_edit_->text().toUtf8().constData());
	obs_data_set_string(settings, kPortKey, port_edit_->text().toUtf8().constData());
	obs_data_set_string(settings, kCodecKey, codec_combo_->currentData().toString().toUtf8().constData());
	obs_data_set_string(settings, kH264EncoderKey, h264_encoder_combo_->currentData().toString().toUtf8().constData());
	obs_data_set_bool(settings, kTurboKey, turbo_checkbox_->isChecked());
	obs_data_set_int(settings, kOutputWidthKey, output_width_spin_->value());
	obs_data_set_int(settings, kTargetFpsKey, target_fps_spin_->value());
	obs_data_set_int(settings, kJpegQualityKey, jpeg_quality_spin_->value());
	obs_data_set_int(settings, kH264BitrateKey, h264_bitrate_spin_->value());
	obs_data_set_bool(settings, kAdaptiveKey, adaptive_checkbox_->isChecked());
	obs_data_set_obj(save_data, kSettingsKey, settings);
	obs_data_release(settings);
}

void UdpStreamDock::Load(obs_data_t *save_data)
{
	obs_data_t *settings = obs_data_get_obj(save_data, kSettingsKey);
	if (!settings)
		return;

	const char *ip = obs_data_get_string(settings, kIpKey);
	const char *port = obs_data_get_string(settings, kPortKey);
	const char *codec = obs_data_get_string(settings, kCodecKey);
	const char *h264Encoder = obs_data_get_string(settings, kH264EncoderKey);
	const bool turbo = obs_data_get_bool(settings, kTurboKey);
	const int outputWidth = static_cast<int>(obs_data_get_int(settings, kOutputWidthKey));
	const int targetFps = static_cast<int>(obs_data_get_int(settings, kTargetFpsKey));
	const int jpegQuality = static_cast<int>(obs_data_get_int(settings, kJpegQualityKey));
	const int h264Bitrate = static_cast<int>(obs_data_get_int(settings, kH264BitrateKey));
	const bool adaptive = !obs_data_has_user_value(settings, kAdaptiveKey) ||
												obs_data_get_bool(settings, kAdaptiveKey);
	if (ip && *ip)
		ip_edit_->setText(ip);
	if (port && *port)
		port_edit_->setText(port);
	if (codec && *codec)
	{
		const int codecIndex = codec_combo_->findData(codec);
		if (codecIndex >= 0)
			codec_combo_->setCurrentIndex(codecIndex);
	}
	if (h264Encoder && *h264Encoder)
		RefreshH264Encoders(h264Encoder);
	turbo_checkbox_->setChecked(turbo);
	output_width_spin_->setValue(std::clamp(outputWidth, 0, 7680));
	if (targetFps > 0)
		target_fps_spin_->setValue(std::clamp(targetFps, 1, 240));
	if (jpegQuality > 0)
		jpeg_quality_spin_->setValue(std::clamp(jpegQuality, 40, 100));
	if (h264Bitrate > 0)
		h264_bitrate_spin_->setValue(std::clamp(h264Bitrate, 500, 50000));
	adaptive_checkbox_->setChecked(adaptive);
	obs_data_release(settings);
}

void UdpStreamDock::ToggleStreaming()
{
	if (sender_->IsRunning())
	{
		sender_->Stop();
		UpdateUi();
		return;
	}

	bool ok = false;
	const uint16_t port = port_edit_->text().toUShort(&ok);
	if (!ok || port == 0)
	{
		QMessageBox::warning(this, "UDP Video Stream", "Enter a valid UDP port.");
		return;
	}

	std::string error;
	UdpStreamSettings settings;
	settings.turboMode = turbo_checkbox_->isChecked();
	settings.h264Mode = codec_combo_->currentData().toString() == "h264";
	settings.h264EncoderId = h264_encoder_combo_->currentData().toString().toStdString();
	settings.outputWidth = static_cast<uint32_t>(output_width_spin_->value());
	settings.targetFps = target_fps_spin_->value();
	settings.jpegQuality = jpeg_quality_spin_->value();
	settings.h264BitrateKbps = h264_bitrate_spin_->value();
	settings.adaptive = adaptive_checkbox_->isChecked();
	if (!sender_->Start(ip_edit_->text().toStdString(), port, settings, error))
	{
		QMessageBox::critical(this, "UDP Video Stream", QString::fromStdString(error));
	}

	UpdateUi();
}

void UdpStreamDock::RefreshStatus()
{
	status_label_->setText(QString::fromStdString(sender_->GetStatusText()));
	UpdateUi();
}

void UdpStreamDock::UpdateUi()
{
	const bool running = sender_->IsRunning();
	const bool h264Mode = codec_combo_->currentData().toString() == "h264";
	ip_edit_->setEnabled(!running);
	port_edit_->setEnabled(!running);
	codec_combo_->setEnabled(!running);
	h264_encoder_combo_->setEnabled(!running && h264Mode && h264_encoder_combo_->count() > 0 &&
																	!h264_encoder_combo_->currentData().toString().isEmpty());
	output_width_spin_->setEnabled(!running);
	target_fps_spin_->setEnabled(!running);
	jpeg_quality_spin_->setEnabled(!running && !h264Mode);
	h264_bitrate_spin_->setEnabled(!running && h264Mode);
	adaptive_checkbox_->setEnabled(!running);
	turbo_checkbox_->setEnabled(!running && !h264Mode);
	toggle_button_->setText(running ? "Stop" : "Start");
}

void UdpStreamDock::RefreshH264Encoders(const std::string &preferredEncoder)
{
	const std::string current = preferredEncoder.empty()
																	? h264_encoder_combo_->currentData().toString().toStdString()
																	: preferredEncoder;
	h264_encoder_combo_->clear();
	for (size_t index = 0;; ++index)
	{
		const char *id = nullptr;
		if (!obs_enum_encoder_types(index, &id))
			break;
		if (!id || obs_get_encoder_type(id) != OBS_ENCODER_VIDEO)
			continue;
		const char *codec = obs_get_encoder_codec(id);
		if (!codec || std::strcmp(codec, "h264") != 0)
			continue;
		const char *name = obs_encoder_get_display_name(id);
		h264_encoder_combo_->addItem(name ? name : id, id);
	}
	if (h264_encoder_combo_->count() == 0)
	{
		h264_encoder_combo_->addItem("No H.264 encoder available", "");
		return;
	}
	const int preferredIndex = h264_encoder_combo_->findData(QString::fromStdString(current));
	if (preferredIndex >= 0)
		h264_encoder_combo_->setCurrentIndex(preferredIndex);
}
