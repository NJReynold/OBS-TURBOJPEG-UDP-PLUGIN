#include "udp_packet_sender.hpp"

#include "udp_stream_protocol.hpp"

#include <WS2tcpip.h>

#include <algorithm>
#include <cstring>
#include <limits>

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

	int send_buffer = 256 * 1024;
	setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&send_buffer),
		   sizeof(send_buffer));

	packet_buffer_.resize(sizeof(UdpJpegDataPacketHeader) + UDPJPEG_MAX_PAYLOAD);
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
		meta.slice_jpeg_size[i] = static_cast<uint32_t>(slices[i].jpeg_size);
		meta.slice_packet_count[i] = static_cast<uint16_t>(
			(slices[i].jpeg_size + UDPJPEG_MAX_PAYLOAD - 1) / UDPJPEG_MAX_PAYLOAD);
	}

	if (send(socket_, reinterpret_cast<const char *>(&meta), sizeof(meta), 0) == SOCKET_ERROR) {
		error = "UDP metadata send failed: " + std::to_string(WSAGetLastError());
		return false;
	}

	for (uint16_t si = 0; si < meta.slice_count; ++si) {
		const uint8_t *jpeg_data = slices[si].jpeg_data;
		const size_t jpeg_size = slices[si].jpeg_size;
		const uint16_t pkt_count = static_cast<uint16_t>(
			(jpeg_size + UDPJPEG_MAX_PAYLOAD - 1) / UDPJPEG_MAX_PAYLOAD);

		for (uint16_t pi = 0; pi < pkt_count; ++pi) {
			const size_t offset = static_cast<size_t>(pi) * UDPJPEG_MAX_PAYLOAD;
			const size_t payload_size =
				(std::min)(jpeg_size - offset,
					   static_cast<size_t>(UDPJPEG_MAX_PAYLOAD));

			UdpJpegDataPacketHeader header = {};
			header.magic = UDPJPEG_MAGIC;
			header.version = UDPJPEG_VERSION;
			header.header_size = sizeof(UdpJpegDataPacketHeader);
			header.packet_type = UDPJPEG_PACKET_TYPE_DATA;
			header.slice_index = static_cast<uint8_t>(si);
			header.frame_id = frame_id;
			header.packet_index = pi;

			memcpy(packet_buffer_.data(), &header, sizeof(header));
			memcpy(packet_buffer_.data() + sizeof(header), jpeg_data + offset,
			       payload_size);

			if (send(socket_, reinterpret_cast<const char *>(packet_buffer_.data()),
				  static_cast<int>(sizeof(header) + payload_size),
				  0) == SOCKET_ERROR) {
				error = "UDP data send failed: " + std::to_string(WSAGetLastError());
				return false;
			}
		}
	}

	return true;
}

bool UdpPacketSender::SendH264Frame(uint32_t frame_id, uint16_t width, uint16_t height,
				    bool keyframe, const uint8_t *extra_data,
				    size_t extra_data_size, const uint8_t *data,
				    size_t size, std::string &error)
{
	if (socket_ == INVALID_SOCKET || !data || size == 0 ||
	    (extra_data_size > 0 && !extra_data) ||
	    size > std::numeric_limits<uint32_t>::max() ||
	    extra_data_size > std::numeric_limits<uint32_t>::max() - size) {
		error = "Invalid H.264 frame";
		return false;
	}
	const size_t payload_size = extra_data_size + size;
	if (payload_size > 16 * 1024 * 1024) {
		error = "H.264 frame exceeds the UDP protocol limit";
		return false;
	}

	const size_t packet_count = (payload_size + UDPJPEG_MAX_PAYLOAD - 1) / UDPJPEG_MAX_PAYLOAD;
	if (packet_count > std::numeric_limits<uint16_t>::max()) {
		error = "H.264 frame requires too many UDP packets";
		return false;
	}

	UdpH264MetaPacketHeader meta = {};
	meta.magic = UDPJPEG_MAGIC;
	meta.version = UDPJPEG_VERSION;
	meta.header_size = sizeof(meta);
	meta.packet_type = UDPH264_PACKET_TYPE_META;
	meta.keyframe = keyframe ? 1 : 0;
	meta.frame_id = frame_id;
	meta.width = width;
	meta.height = height;
	meta.payload_size = static_cast<uint32_t>(payload_size);
	meta.extra_data_size = static_cast<uint32_t>(extra_data_size);
	meta.packet_count = static_cast<uint16_t>(packet_count);
	if (send(socket_, reinterpret_cast<const char *>(&meta), sizeof(meta), 0) == SOCKET_ERROR) {
		error = "H.264 metadata send failed: " + std::to_string(WSAGetLastError());
		return false;
	}

	for (uint16_t packet_index = 0; packet_index < packet_count; ++packet_index) {
		const size_t offset = static_cast<size_t>(packet_index) * UDPJPEG_MAX_PAYLOAD;
		const size_t payload_bytes = (std::min)(payload_size - offset,
							 static_cast<size_t>(UDPJPEG_MAX_PAYLOAD));
		UdpJpegDataPacketHeader header = {};
		header.magic = UDPJPEG_MAGIC;
		header.version = UDPJPEG_VERSION;
		header.header_size = sizeof(header);
		header.packet_type = UDPH264_PACKET_TYPE_DATA;
		header.frame_id = frame_id;
		header.packet_index = packet_index;
		memcpy(packet_buffer_.data(), &header, sizeof(header));

		const size_t extra_bytes = offset < extra_data_size
					   ? (std::min)(payload_bytes, extra_data_size - offset)
					   : 0;
		if (extra_bytes > 0)
			memcpy(packet_buffer_.data() + sizeof(header), extra_data + offset, extra_bytes);
		if (extra_bytes < payload_bytes) {
			const size_t data_offset = offset + extra_bytes - extra_data_size;
			memcpy(packet_buffer_.data() + sizeof(header) + extra_bytes,
			       data + data_offset, payload_bytes - extra_bytes);
		}

		if (send(socket_, reinterpret_cast<const char *>(packet_buffer_.data()),
			  static_cast<int>(sizeof(header) + payload_bytes), 0) == SOCKET_ERROR) {
			error = "H.264 data send failed: " + std::to_string(WSAGetLastError());
			return false;
		}
	}
	return true;
}

bool UdpPacketSender::ReceiveFeedback(UdpJpegFeedbackPacket &feedback)
{
	if (socket_ == INVALID_SOCKET)
		return false;

	fd_set read_set;
	FD_ZERO(&read_set);
	FD_SET(socket_, &read_set);
	timeval timeout = {};
	if (select(0, &read_set, nullptr, nullptr, &timeout) <= 0)
		return false;

	UdpJpegFeedbackPacket packet = {};
	const int bytes = recv(socket_, reinterpret_cast<char *>(&packet), sizeof(packet), 0);
	if (bytes != sizeof(packet) || packet.magic != UDPJPEG_MAGIC ||
	    packet.version != UDPJPEG_VERSION || packet.header_size != sizeof(packet) ||
	    packet.packet_type != UDPJPEG_PACKET_TYPE_FEEDBACK)
		return false;
	feedback = packet;
	return true;
}
