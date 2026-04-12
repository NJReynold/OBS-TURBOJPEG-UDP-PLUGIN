#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>

// Shared frame and slice types used by the organized sender code.

struct StreamFrame {
	std::vector<uint8_t> i420;
	uint32_t width = 0;
	uint32_t height = 0;
};

struct EncodedSlice {
	const uint8_t *jpeg_data = nullptr;
	size_t jpeg_size = 0;
	uint16_t slice_y = 0;
	uint16_t slice_height = 0;
};
