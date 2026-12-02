#pragma once

#include "stream_frame_types.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>

// OBS-facing code lives here.
// This file subscribes to the raw video callback, copies I420 planes, and
// exposes a latest-frame queue to the sender worker.

struct video_data;

class ObsFrameCapture {
public:
	bool Start(uint32_t output_width, int target_fps, std::string &error);
	void Stop();
	void SetTargetFps(int target_fps) { target_fps_.store(target_fps); }

	bool AcquireLatestFrame(StreamFrame &frame);
	bool WaitAndAcquireFrame(StreamFrame &frame, unsigned timeout_ms);
	void RecycleFrame(StreamFrame &frame);

	double GetCaptureFps() const;
	bool HasCallbackFault() const;
	std::string GetCallbackFaultText() const;

private:
	static void RawVideoCallback(void *param, struct video_data *frame);
	void HandleRawVideoFrame(struct video_data *frame);
	void DisableCaptureFromCallback(const char *reason);

	std::atomic<uint32_t> captured_frames_window_{0};
	std::atomic<int> target_fps_{60};
	mutable std::mutex mutex_;
	std::condition_variable frame_ready_cv_;
	std::deque<StreamFrame> free_frames_;
	std::deque<StreamFrame> ready_frames_;
	StreamFrame scratch_frame_;
	size_t frame_buffer_size_ = 0;
	size_t max_ready_frames_ = 1;
	uint32_t output_width_ = 0;
	uint32_t output_height_ = 0;
	uint32_t fps_num_ = 0;
	uint32_t fps_den_ = 1;
	int colorspace_ = 0;
	int range_ = 0;
	bool running_ = false;
	bool video_connected_ = false;
	bool logged_plane_info_ = false;
	bool callback_faulted_ = false;
	double capture_fps_ = 0.0;
	std::chrono::steady_clock::time_point capture_fps_window_start_{};
	std::chrono::steady_clock::time_point next_capture_allowed_{};
	std::string callback_fault_text_;
};
