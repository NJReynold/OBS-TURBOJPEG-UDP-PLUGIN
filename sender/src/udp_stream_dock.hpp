#pragma once

#include <QWidget>

struct obs_data;
using obs_data_t = obs_data;

class QLabel;
class QCheckBox;
class QLineEdit;
class QPushButton;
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
	QCheckBox *turbo_checkbox_ = nullptr;
	QPushButton *toggle_button_ = nullptr;
	QLabel *status_label_ = nullptr;
	QTimer *status_timer_ = nullptr;
	UdpStreamSender *sender_ = nullptr;
};
