#pragma once

#include "stream_frame_types.hpp"

#include <string>

// TurboJPEG-only work lives here.
// This file is responsible for turning I420 frames into JPEG payloads.

class TurboJpegEncoder {
public:
	TurboJpegEncoder();
	~TurboJpegEncoder();

	bool Init(std::string &error);
	void Shutdown();

	// Normal mode: encode the entire frame as one JPEG.
	bool EncodeFullFrame(const StreamFrame &frame, int quality, EncodedSlice &slice, std::string &error);

	// Turbo mode: encode one horizontal slice of the frame.
	bool EncodeFrameSlice(const StreamFrame &frame, size_t slice_index, size_t slice_count,
			      int quality, EncodedSlice &slice, std::string &error);

private:
	void *compressor_ = nullptr;
	unsigned char *reuse_buf_ = nullptr;
	unsigned long reuse_buf_size_ = 0;
};
