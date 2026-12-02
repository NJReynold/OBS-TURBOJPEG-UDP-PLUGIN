#include "turbojpeg_encoder.hpp"

#include "udp_stream_protocol.hpp"

#include <turbojpeg.h>

#include <algorithm>

namespace {
uint16_t GetSliceStart(uint32_t height, size_t slice_index, size_t slice_count)
{
	const uint32_t base = static_cast<uint32_t>((height * slice_index) / slice_count);
	return static_cast<uint16_t>(base & ~1U);
}

uint16_t GetSliceEnd(uint32_t height, size_t slice_index, size_t slice_count)
{
	if (slice_index + 1 >= slice_count)
		return static_cast<uint16_t>(height);

	const uint32_t base = static_cast<uint32_t>((height * (slice_index + 1)) / slice_count);
	return static_cast<uint16_t>(base & ~1U);
}
}

TurboJpegEncoder::TurboJpegEncoder() {}

TurboJpegEncoder::~TurboJpegEncoder()
{
	Shutdown();
}

bool TurboJpegEncoder::Init(std::string &error)
{
	if (compressor_)
		return true;

	compressor_ = tjInitCompress();
	if (!compressor_) {
		error = "TurboJPEG compressor init failed";
		return false;
	}

	return true;
}

void TurboJpegEncoder::Shutdown()
{
	if (reuse_buf_) {
		tjFree(reuse_buf_);
		reuse_buf_ = nullptr;
		reuse_buf_size_ = 0;
	}
	if (compressor_) {
		tjDestroy(static_cast<tjhandle>(compressor_));
		compressor_ = nullptr;
	}
}

bool TurboJpegEncoder::EncodeFullFrame(const StreamFrame &frame, int quality,
				       EncodedSlice &slice, std::string &error)
{
	if (!compressor_ && !Init(error))
		return false;

	const unsigned long max_size = tjBufSize(frame.width, frame.height, TJSAMP_420);
	if (reuse_buf_size_ < max_size) {
		if (reuse_buf_)
			tjFree(reuse_buf_);
		reuse_buf_ = static_cast<unsigned char *>(tjAlloc(static_cast<int>(max_size)));
		reuse_buf_size_ = max_size;
	}

	unsigned long jpeg_size = reuse_buf_size_;
	const unsigned char *planes[3] = {
		frame.i420.data(),
		frame.i420.data() + (static_cast<size_t>(frame.width) * frame.height),
		frame.i420.data() + (static_cast<size_t>(frame.width) * frame.height) +
			(static_cast<size_t>(frame.width) * frame.height) / 4,
	};
	const int strides[3] = {
		static_cast<int>(frame.width),
		static_cast<int>(frame.width / 2),
		static_cast<int>(frame.width / 2),
	};

	const int result = tjCompressFromYUVPlanes(static_cast<tjhandle>(compressor_), planes,
						   static_cast<int>(frame.width), strides,
						   static_cast<int>(frame.height), TJSAMP_420,
						   &reuse_buf_, &jpeg_size, std::clamp(quality, 1, 100),
						   TJFLAG_FASTDCT);
	if (result != 0) {
		error = std::string("TurboJPEG encode failed: ") + tjGetErrorStr();
		return false;
	}

	slice.slice_y = 0;
	slice.slice_height = static_cast<uint16_t>(frame.height);
	slice.jpeg_data = reuse_buf_;
	slice.jpeg_size = jpeg_size;
	return true;
}

bool TurboJpegEncoder::EncodeFrameSlice(const StreamFrame &frame, size_t slice_index,
					size_t slice_count, int quality,
					EncodedSlice &slice, std::string &error)
{
	if (!compressor_ && !Init(error))
		return false;

	const uint16_t slice_y = GetSliceStart(frame.height, slice_index, slice_count);
	const uint16_t slice_end = GetSliceEnd(frame.height, slice_index, slice_count);
	const uint16_t slice_height = slice_end - slice_y;

	const size_t y_plane_size = static_cast<size_t>(frame.width) * frame.height;
	const size_t uv_plane_stride = frame.width / 2;
	const size_t uv_plane_offset = y_plane_size;
	const size_t v_plane_offset = y_plane_size + y_plane_size / 4;
	const unsigned char *planes[3] = {
		frame.i420.data() + static_cast<size_t>(slice_y) * frame.width,
		frame.i420.data() + uv_plane_offset + static_cast<size_t>(slice_y / 2) * uv_plane_stride,
		frame.i420.data() + v_plane_offset + static_cast<size_t>(slice_y / 2) * uv_plane_stride,
	};
	const int strides[3] = {
		static_cast<int>(frame.width),
		static_cast<int>(frame.width / 2),
		static_cast<int>(frame.width / 2),
	};

	const unsigned long max_size = tjBufSize(frame.width, slice_height, TJSAMP_420);
	if (reuse_buf_size_ < max_size) {
		if (reuse_buf_)
			tjFree(reuse_buf_);
		reuse_buf_ = static_cast<unsigned char *>(tjAlloc(static_cast<int>(max_size)));
		reuse_buf_size_ = max_size;
	}

	unsigned long jpeg_size = reuse_buf_size_;
	const int result = tjCompressFromYUVPlanes(static_cast<tjhandle>(compressor_), planes,
						   static_cast<int>(frame.width), strides,
						   static_cast<int>(slice_height), TJSAMP_420,
						   &reuse_buf_, &jpeg_size, std::clamp(quality, 1, 100),
						   TJFLAG_FASTDCT);
	if (result != 0) {
		error = std::string("TurboJPEG slice encode failed: ") + tjGetErrorStr();
		return false;
	}

	slice.slice_y = slice_y;
	slice.slice_height = slice_height;
	slice.jpeg_data = reuse_buf_;
	slice.jpeg_size = jpeg_size;
	return true;
}
