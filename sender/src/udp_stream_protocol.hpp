#pragma once

#include <stddef.h>
#include <stdint.h>

// Packet protocol for the organized source layout.
// Normal mode sends one slice.
// Turbo mode sends two slices for the same frame.

static constexpr uint32_t UDPJPEG_MAGIC = 0x314A5055; /* "UJP1" */
static constexpr uint16_t UDPJPEG_VERSION = 4;
static constexpr size_t UDPJPEG_MAX_PAYLOAD = 1300;
static constexpr int UDPJPEG_QUALITY = 90;
static constexpr uint8_t UDPJPEG_PACKET_TYPE_META = 1;
static constexpr uint8_t UDPJPEG_PACKET_TYPE_DATA = 2;
static constexpr uint16_t UDPJPEG_MAX_SLICES = 2;

#pragma pack(push, 1)
struct UdpJpegMetaPacketHeader {
	uint32_t magic;
	uint16_t version;
	uint16_t header_size;
	uint8_t packet_type;
	uint8_t reserved0;
	uint32_t frame_id;
	uint16_t width;
	uint16_t height;
	uint16_t slice_count;
	uint16_t slice_y[UDPJPEG_MAX_SLICES];
	uint16_t slice_height[UDPJPEG_MAX_SLICES];
	uint16_t slice_packet_count[UDPJPEG_MAX_SLICES];
	uint32_t slice_jpeg_size[UDPJPEG_MAX_SLICES];
};

struct UdpJpegDataPacketHeader {
	uint32_t magic;
	uint16_t version;
	uint16_t header_size;
	uint8_t packet_type;
	uint8_t slice_index;
	uint16_t reserved0;
	uint32_t frame_id;
	uint16_t packet_index;
};
#pragma pack(pop)
