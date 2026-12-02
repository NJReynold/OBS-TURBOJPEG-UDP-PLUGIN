#pragma once

#include <obs.h>

#include <cstdint>
#include <string>

struct H264UdpOutputSettings
{
	std::string ip;
	uint16_t port = 0;
	std::string encoderId;
	uint32_t outputWidth = 0;
	int targetFps = 60;
	int bitrateKbps = 6000;
	bool adaptive = true;
};

void RegisterH264UdpOutput();

class H264UdpOutput
{
public:
	H264UdpOutput() = default;
	~H264UdpOutput();

	H264UdpOutput(const H264UdpOutput &) = delete;
	H264UdpOutput &operator=(const H264UdpOutput &) = delete;

	bool Start(const H264UdpOutputSettings &settings, std::string &error);
	void Stop();
	bool IsRunning() const;
	std::string GetStatusText() const;

private:
	obs_output_t *output_ = nullptr;
	obs_encoder_t *encoder_ = nullptr;
};