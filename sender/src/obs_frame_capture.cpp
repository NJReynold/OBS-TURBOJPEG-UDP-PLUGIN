#include "obs_frame_capture.hpp"

#include <Windows.h>

extern "C" {
#include <obs-module.h>
}

#include <cstring>
#include <algorithm>

bool ObsFrameCapture::Start(uint32_t requested_width, int target_fps, std::string &error)
{
	Stop();

	struct obs_video_info video_info = {};
	if (!obs_get_video_info(&video_info)) {
		error = "OBS video output info is not available";
		return false;
	}

	struct video_scale_info conversion = {};
	conversion.format = VIDEO_FORMAT_I420;
	uint32_t capture_width = video_info.output_width;
	uint32_t capture_height = video_info.output_height;
	if (requested_width > 0 && requested_width < capture_width) {
		capture_width = std::max(2U, requested_width & ~1U);
		capture_height = std::max(2U, static_cast<uint32_t>(
			(video_info.output_height * static_cast<uint64_t>(capture_width) / video_info.output_width) & ~1ULL));
	}
	conversion.width = capture_width;
	conversion.height = capture_height;
	conversion.colorspace = video_info.colorspace;
	conversion.range = video_info.range;

	{
		std::lock_guard<std::mutex> lock(mutex_);
		output_width_ = capture_width;
		output_height_ = capture_height;
		fps_num_ = video_info.fps_num;
		fps_den_ = video_info.fps_den ? video_info.fps_den : 1;
		target_fps_.store(target_fps);
		next_capture_allowed_ = {};
		colorspace_ = static_cast<int>(video_info.colorspace);
		range_ = static_cast<int>(video_info.range);
		frame_buffer_size_ = static_cast<size_t>(output_width_) * output_height_ * 3 / 2;
		scratch_frame_ = {};
		scratch_frame_.i420.resize(frame_buffer_size_);
		free_frames_.clear();
		ready_frames_.clear();
		for (size_t i = 0; i < 3; ++i) {
			StreamFrame frame = {};
			frame.i420.resize(frame_buffer_size_);
			free_frames_.push_back(std::move(frame));
		}
		captured_frames_window_.store(0);
		capture_fps_ = 0.0;
		capture_fps_window_start_ = std::chrono::steady_clock::now();
		logged_plane_info_ = false;
		callback_faulted_ = false;
		callback_fault_text_.clear();
		running_ = true;
	}

	obs_add_raw_video_callback(&conversion, RawVideoCallback, this);
	video_connected_ = true;
	return true;
}

void ObsFrameCapture::Stop()
{
	if (video_connected_) {
		obs_remove_raw_video_callback(RawVideoCallback, this);
		video_connected_ = false;
	}

	{
		std::lock_guard<std::mutex> lock(mutex_);
		running_ = false;
		ready_frames_.clear();
	}
	frame_ready_cv_.notify_all();
}

bool ObsFrameCapture::AcquireLatestFrame(StreamFrame &frame)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (ready_frames_.empty())
		return false;

	std::swap(frame, ready_frames_.back());
	ready_frames_.pop_back();
	return true;
}

bool ObsFrameCapture::WaitAndAcquireFrame(StreamFrame &frame, unsigned timeout_ms)
{
	std::unique_lock<std::mutex> lock(mutex_);
	if (ready_frames_.empty()) {
		frame_ready_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
					 [this] { return !ready_frames_.empty() || !running_; });
	}
	if (ready_frames_.empty())
		return false;

	std::swap(frame, ready_frames_.back());
	ready_frames_.pop_back();
	return true;
}

void ObsFrameCapture::RecycleFrame(StreamFrame &frame)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!frame.i420.empty())
		free_frames_.push_back(std::move(frame));
}

double ObsFrameCapture::GetCaptureFps() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return capture_fps_;
}

bool ObsFrameCapture::HasCallbackFault() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return callback_faulted_;
}

std::string ObsFrameCapture::GetCallbackFaultText() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return callback_fault_text_;
}

void ObsFrameCapture::RawVideoCallback(void *param, struct video_data *frame)
{
	static_cast<ObsFrameCapture *>(param)->HandleRawVideoFrame(frame);
}

void ObsFrameCapture::HandleRawVideoFrame(struct video_data *frame)
{
	if (!frame)
		return;

	uint32_t width, height;
	int target_fps;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!running_ || callback_faulted_)
			return;
		width = output_width_;
		height = output_height_;
		target_fps = target_fps_.load();

		captured_frames_window_.fetch_add(1);
		const auto now = std::chrono::steady_clock::now();
		const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
			now - capture_fps_window_start_).count();
		if (elapsed_ms >= 1000) {
			capture_fps_ = (captured_frames_window_.load() * 1000.0) / static_cast<double>(elapsed_ms);
			captured_frames_window_.store(0);
			capture_fps_window_start_ = now;
		}
	}

	const auto now = std::chrono::steady_clock::now();
	if (target_fps > 0) {
		if (next_capture_allowed_ != std::chrono::steady_clock::time_point{} && now < next_capture_allowed_)
			return;
		next_capture_allowed_ = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
			std::chrono::duration<double>(1.0 / target_fps));
	}

	const size_t y_plane_size = static_cast<size_t>(width) * height;
	const size_t uv_plane_size = y_plane_size / 4;
	const size_t required_size = y_plane_size + uv_plane_size + uv_plane_size;

	if (scratch_frame_.i420.size() < required_size) {
		std::lock_guard<std::mutex> lock(mutex_);
		DisableCaptureFromCallback("I420 scratch buffer is smaller than frame size");
		return;
	}

	const uint8_t *src_y = frame->data[0];
	const uint8_t *src_u = frame->data[1];
	const uint8_t *src_v = frame->data[2];
	const size_t src_y_stride = frame->linesize[0];
	const size_t src_u_stride = frame->linesize[1];
	const size_t src_v_stride = frame->linesize[2];

	if (!src_y || !src_u || !src_v) {
		std::lock_guard<std::mutex> lock(mutex_);
		DisableCaptureFromCallback("I420 callback returned null plane pointer");
		return;
	}
	if (src_y_stride < width || src_u_stride < (width / 2) || src_v_stride < (width / 2)) {
		std::lock_guard<std::mutex> lock(mutex_);
		DisableCaptureFromCallback("I420 callback returned undersized plane stride");
		return;
	}

	if (!logged_plane_info_) {
		blog(LOG_INFO,
		     "organized sender I420 callback frame: %ux%u linesize=[%zu,%zu,%zu] data=[%p,%p,%p]",
		     width, height, src_y_stride, src_u_stride, src_v_stride, src_y, src_u, src_v);
		logged_plane_info_ = true;
	}

	// I420 memcpy — no lock needed, scratch_frame_ is callback-thread-only.
	scratch_frame_.width = width;
	scratch_frame_.height = height;
	uint8_t *dst_y = scratch_frame_.i420.data();
	uint8_t *dst_u = dst_y + y_plane_size;
	uint8_t *dst_v = dst_u + uv_plane_size;

	for (uint32_t y = 0; y < height; ++y)
		memcpy(dst_y + static_cast<size_t>(y) * width, src_y + src_y_stride * y, width);
	for (uint32_t y = 0; y < height / 2; ++y) {
		memcpy(dst_u + static_cast<size_t>(y) * (width / 2), src_u + src_u_stride * y,
		       width / 2);
		memcpy(dst_v + static_cast<size_t>(y) * (width / 2), src_v + src_v_stride * y,
		       width / 2);
	}

	// Now lock briefly for queue management only.
	std::lock_guard<std::mutex> lock(mutex_);

	if (free_frames_.empty() && !ready_frames_.empty()) {
		free_frames_.push_back(std::move(ready_frames_.front()));
		ready_frames_.pop_front();
	}
	if (free_frames_.empty())
		return;

	StreamFrame queued_frame = std::move(free_frames_.front());
	free_frames_.pop_front();
	std::swap(queued_frame, scratch_frame_);

	if (ready_frames_.size() >= max_ready_frames_) {
		free_frames_.push_back(std::move(ready_frames_.front()));
		ready_frames_.pop_front();
	}

	ready_frames_.push_back(std::move(queued_frame));
	frame_ready_cv_.notify_one();
}

void ObsFrameCapture::DisableCaptureFromCallback(const char *reason)
{
	running_ = false;
	callback_faulted_ = true;
	callback_fault_text_ = reason;
	blog(LOG_ERROR, "organized sender capture stopped: %s", reason);
}
