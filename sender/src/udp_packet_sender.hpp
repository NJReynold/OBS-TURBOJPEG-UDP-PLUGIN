#pragma once

#include "stream_frame_types.hpp"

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

private:
	bool SendSliceData(uint32_t frame_id, uint16_t slice_index,
			   const std::vector<uint8_t> &jpeg, std::string &error);

	SOCKET socket_ = INVALID_SOCKET;
	std::vector<uint8_t> packet_buffer_;
};
