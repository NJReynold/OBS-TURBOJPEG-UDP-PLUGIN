#include "udp_packet_sender.hpp"

#include "udp_stream_protocol.hpp"

#include <WS2tcpip.h>

#include <algorithm>
#include <cstring>

bool UdpPacketSender::Open(const std::string &ip, uint16_t port, std::string &error)
{
	Close();

	socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (socket_ == INVALID_SOCKET) {
		error = "Failed to create UDP socket";
		return false;
	}

	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	if (InetPtonA(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
		error = "Invalid destination IPv4 address";
		Close();
		return false;
	}

	if (connect(socket_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR) {
		error = "Failed to connect UDP socket";
		Close();
		return false;
	}

	int send_buffer = 4 * 1024 * 1024;
	setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&send_buffer),
		   sizeof(send_buffer));

	packet_buffer_.resize(sizeof(UdpJpegMetaPacketHeader) + UDPJPEG_MAX_PAYLOAD);
	return true;
}

void UdpPacketSender::Close()
{
	if (socket_ != INVALID_SOCKET) {
		closesocket(socket_);
		socket_ = INVALID_SOCKET;
	}
	packet_buffer_.clear();
}

bool UdpPacketSender::SendFrame(uint32_t frame_id, const StreamFrame &frame,
				const std::vector<EncodedSlice> &slices, std::string &error)
{
	if (socket_ == INVALID_SOCKET) {
		error = "UDP socket is not open";
		return false;
	}

	UdpJpegMetaPacketHeader meta = {};
	meta.magic = UDPJPEG_MAGIC;
	meta.version = UDPJPEG_VERSION;
	meta.header_size = sizeof(UdpJpegMetaPacketHeader);
	meta.packet_type = UDPJPEG_PACKET_TYPE_META;
	meta.frame_id = frame_id;
	meta.width = static_cast<uint16_t>(frame.width);
	meta.height = static_cast<uint16_t>(frame.height);
	meta.slice_count = static_cast<uint16_t>(slices.size());

	for (size_t i = 0; i < slices.size() && i < UDPJPEG_MAX_SLICES; ++i) {
		meta.slice_y[i] = slices[i].slice_y;
		meta.slice_height[i] = slices[i].slice_height;
		meta.slice_jpeg_size[i] = static_cast<uint32_t>(slices[i].jpeg.size());
		meta.slice_packet_count[i] = static_cast<uint16_t>(
			(slices[i].jpeg.size() + UDPJPEG_MAX_PAYLOAD - 1) / UDPJPEG_MAX_PAYLOAD);
	}

	if (send(socket_, reinterpret_cast<const char *>(&meta), sizeof(meta), 0) == SOCKET_ERROR) {
		error = "Failed to send frame metadata";
		return false;
	}

	for (uint16_t i = 0; i < meta.slice_count; ++i) {
		if (!SendSliceData(frame_id, i, slices[i].jpeg, error))
			return false;
	}

	return true;
}

bool UdpPacketSender::SendSliceData(uint32_t frame_id, uint16_t slice_index,
				    const std::vector<uint8_t> &jpeg, std::string &error)
{
	const uint16_t packet_count = static_cast<uint16_t>(
		(jpeg.size() + UDPJPEG_MAX_PAYLOAD - 1) / UDPJPEG_MAX_PAYLOAD);

	for (uint16_t packet_index = 0; packet_index < packet_count; ++packet_index) {
		const size_t offset = static_cast<size_t>(packet_index) * UDPJPEG_MAX_PAYLOAD;
		const size_t payload_size =
			(std::min)(jpeg.size() - offset, static_cast<size_t>(UDPJPEG_MAX_PAYLOAD));

		UdpJpegDataPacketHeader header = {};
		header.magic = UDPJPEG_MAGIC;
		header.version = UDPJPEG_VERSION;
		header.header_size = sizeof(UdpJpegDataPacketHeader);
		header.packet_type = UDPJPEG_PACKET_TYPE_DATA;
		header.slice_index = static_cast<uint8_t>(slice_index);
		header.frame_id = frame_id;
		header.packet_index = packet_index;

		memcpy(packet_buffer_.data(), &header, sizeof(header));
		memcpy(packet_buffer_.data() + sizeof(header), jpeg.data() + offset, payload_size);

		if (send(socket_, reinterpret_cast<const char *>(packet_buffer_.data()),
			 static_cast<int>(sizeof(header) + payload_size), 0) == SOCKET_ERROR) {
			error = "Failed to send slice data";
			return false;
		}
	}

	return true;
}
