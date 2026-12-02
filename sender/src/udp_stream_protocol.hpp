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
static constexpr uint8_t UDPJPEG_PACKET_TYPE_FEEDBACK = 3;
static constexpr uint8_t UDPH264_PACKET_TYPE_META = 4;
static constexpr uint8_t UDPH264_PACKET_TYPE_DATA = 5;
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

struct UdpJpegFeedbackPacket {
	uint32_t magic;
	uint16_t version;
	uint16_t header_size;
	uint8_t packet_type;
	uint8_t reserved0;
	uint32_t frame_id;
	uint16_t decoded_fps;
	uint16_t decode_time_ms;
	uint32_t dropped_frames;
};

struct UdpH264MetaPacketHeader {
	uint32_t magic;
	uint16_t version;
	uint16_t header_size;
	uint8_t packet_type;
	uint8_t keyframe;
	uint32_t frame_id;
	uint16_t width;
	uint16_t height;
	uint32_t payload_size;
	uint32_t extra_data_size;
	uint16_t packet_count;
	uint16_t reserved0;
};
#pragma pack(pop)

static_assert(sizeof(UdpJpegFeedbackPacket) == 22, "Unexpected feedback packet layout");
static_assert(sizeof(UdpH264MetaPacketHeader) == 30, "Unexpected H.264 metadata packet layout");
