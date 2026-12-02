#pragma once

#include "stream_frame_types.hpp"
#include "udp_stream_protocol.hpp"

#include <WinSock2.h>

#include <cstdint>
#include <string>
#include <vector>

// UDP-only logic lives here.
// This file knows how to open the socket and write our meta/data packets.

class UdpPacketSender {
public:
	bool Open(const std::string &ip, uint16_t port, std::string &error);
	void Close();

	bool SendFrame(uint32_t frame_id, const StreamFrame &frame,
		       const std::vector<EncodedSlice> &slices, std::string &error);
	bool SendH264Frame(uint32_t frame_id, uint16_t width, uint16_t height, bool keyframe,
			const uint8_t *extra_data, size_t extra_data_size,
			const uint8_t *data, size_t size, std::string &error);
	bool ReceiveFeedback(UdpJpegFeedbackPacket &feedback);

private:
	SOCKET socket_ = INVALID_SOCKET;
	std::vector<uint8_t> packet_buffer_;
};
