#include "udp_stream_dock.hpp"

#include "udp_stream_sender.hpp"

extern "C" {
#include <obs-data.h>
}

#include <QCheckBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace {
constexpr const char *kSettingsKey = "obs_udpjpeg_stream";
constexpr const char *kIpKey = "ip";
constexpr const char *kPortKey = "port";
constexpr const char *kTurboKey = "turbo";
}

UdpStreamDock::UdpStreamDock(QWidget *parent) : QWidget(parent), sender_(new UdpStreamSender())
{
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(12, 12, 12, 12);
	layout->setSpacing(10);

	auto *form = new QFormLayout();
	form->setVerticalSpacing(10);
	form->setHorizontalSpacing(10);
	setMinimumHeight(230);

	ip_edit_ = new QLineEdit(this);
	ip_edit_->setText("127.0.0.1");
	form->addRow("UDP IP", ip_edit_);

	port_edit_ = new QLineEdit(this);
	port_edit_->setText("5000");
	form->addRow("UDP Port", port_edit_);

	layout->addLayout(form);

	toggle_button_ = new QPushButton("Start", this);
	connect(toggle_button_, &QPushButton::clicked, this, &UdpStreamDock::ToggleStreaming);
	layout->addWidget(toggle_button_);

	turbo_checkbox_ = new QCheckBox("Turbo", this);
	layout->addWidget(turbo_checkbox_);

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
	obs_data_set_bool(settings, kTurboKey, turbo_checkbox_->isChecked());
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
	const bool turbo = obs_data_get_bool(settings, kTurboKey);
	if (ip && *ip)
		ip_edit_->setText(ip);
	if (port && *port)
		port_edit_->setText(port);
	turbo_checkbox_->setChecked(turbo);
	obs_data_release(settings);
}

void UdpStreamDock::ToggleStreaming()
{
	if (sender_->IsRunning()) {
		sender_->Stop();
		UpdateUi();
		return;
	}

	bool ok = false;
	const uint16_t port = port_edit_->text().toUShort(&ok);
	if (!ok || port == 0) {
		QMessageBox::warning(this, "UDP JPEG Stream", "Enter a valid UDP port.");
		return;
	}

	std::string error;
	if (!sender_->Start(ip_edit_->text().toStdString(), port, turbo_checkbox_->isChecked(),
			    error)) {
		QMessageBox::critical(this, "UDP JPEG Stream", QString::fromStdString(error));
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
	ip_edit_->setEnabled(!running);
	port_edit_->setEnabled(!running);
	turbo_checkbox_->setEnabled(!running);
	toggle_button_->setText(running ? "Stop" : "Start");
}
