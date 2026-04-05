#pragma once

#include "stream_frame_types.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>

extern "C" {
#include <obs-module.h>
}

// OBS-facing code lives here.
// This file subscribes to the raw video callback, copies I420 planes, and
// exposes a latest-frame queue to the sender worker.

class ObsFrameCapture {
public:
	bool Start(std::string &error);
	void Stop();

	bool AcquireLatestFrame(StreamFrame &frame);
	void RecycleFrame(StreamFrame &frame);

	double GetCaptureFps() const;
	bool HasCallbackFault() const;
	std::string GetCallbackFaultText() const;

private:
	static void RawVideoCallback(void *param, struct video_data *frame);
	void HandleRawVideoFrame(struct video_data *frame);
	void DisableCaptureFromCallback(const char *reason);

	std::atomic<uint32_t> captured_frames_window_{0};
	mutable std::mutex mutex_;
	std::deque<StreamFrame> free_frames_;
	std::deque<StreamFrame> ready_frames_;
	StreamFrame scratch_frame_;
	struct obs_video_info video_info_ = {};
	size_t frame_buffer_size_ = 0;
	size_t max_ready_frames_ = 1;
	bool running_ = false;
	bool video_connected_ = false;
	bool logged_plane_info_ = false;
	bool callback_faulted_ = false;
	double capture_fps_ = 0.0;
	std::chrono::steady_clock::time_point capture_fps_window_start_{};
	std::string callback_fault_text_;
};
