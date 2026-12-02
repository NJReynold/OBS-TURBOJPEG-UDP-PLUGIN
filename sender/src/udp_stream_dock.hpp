#pragma once

#include <QWidget>

struct obs_data;
using obs_data_t = obs_data;

class QLabel;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTimer;

class UdpStreamSender;

// Dock UI only.
// This file owns the Qt controls and forwards start/stop requests to the sender.

class UdpStreamDock : public QWidget {
	Q_OBJECT

public:
	explicit UdpStreamDock(QWidget *parent = nullptr);
	~UdpStreamDock() override;

	void Save(obs_data_t *save_data) const;
	void Load(obs_data_t *save_data);

private slots:
	void ToggleStreaming();
	void RefreshStatus();

private:
	void UpdateUi();

	QLineEdit *ip_edit_ = nullptr;
	QLineEdit *port_edit_ = nullptr;
	QComboBox *codec_combo_ = nullptr;
	QComboBox *h264_encoder_combo_ = nullptr;
	QSpinBox *output_width_spin_ = nullptr;
	QSpinBox *target_fps_spin_ = nullptr;
	QSpinBox *jpeg_quality_spin_ = nullptr;
	QSpinBox *h264_bitrate_spin_ = nullptr;
	QCheckBox *turbo_checkbox_ = nullptr;
	QCheckBox *adaptive_checkbox_ = nullptr;
	QPushButton *toggle_button_ = nullptr;
	QLabel *status_label_ = nullptr;
	QTimer *status_timer_ = nullptr;
	UdpStreamSender *sender_ = nullptr;

	void RefreshH264Encoders(const std::string &preferredEncoder = {});
};
