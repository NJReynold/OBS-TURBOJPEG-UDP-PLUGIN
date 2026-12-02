#pragma once

#include "obs_frame_capture.hpp"
#include "stream_frame_types.hpp"
#include "turbojpeg_encoder.hpp"
#include "udp_packet_sender.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Sender coordinator.
// This is the top-level class used by the dock UI.
//
// Responsibilities:
// - get latest frames from OBS capture
// - encode with TurboJPEG
// - send UDP packets from the latest-frame capture queue
//
// Turbo-only section:
// - split the latest frame into two slices
// - encode both slices in parallel

class UdpStreamSender {
public:
	UdpStreamSender();
	~UdpStreamSender();

	bool Start(const std::string &ip, uint16_t port, bool turbo_mode, std::string &error);
	void Stop();

	bool IsRunning() const;
	std::string GetStatusText() const;

private:
	static constexpr size_t kTurboSliceCount = 2;

	struct SliceWorkerState {
		TurboJpegEncoder encoder;
		EncodedSlice result;
		bool ready = false;
	};

	void WorkerMain();
	void SliceWorkerMain(size_t slice_index);
	void UpdateStatusTextLocked();
	bool EnsureWinsock(std::string &error);

	std::atomic<bool> running_{false};
	std::atomic<uint32_t> frame_id_{0};
	std::atomic<uint32_t> encoded_frames_window_{0};
	uint32_t sent_frames_window_ = 0;
	uint32_t send_failures_window_ = 0;
	double send_time_ms_window_ = 0.0;

	mutable std::mutex state_mutex_;
	std::vector<std::thread> workers_;
	ObsFrameCapture capture_;
	UdpPacketSender packet_sender_;
	TurboJpegEncoder full_frame_encoder_;
	bool stop_worker_ = false;
	bool turbo_mode_ = false;
	double encode_fps_ = 0.0;
	std::string send_error_;
	std::chrono::steady_clock::time_point fps_window_start_{};
	std::string status_text_ = "Idle";
	std::string endpoint_;

	// Encode slice workers (turbo mode).
	std::mutex slice_mutex_;
	std::condition_variable slice_ready_;
	std::condition_variable slice_done_;
	bool stop_slice_workers_ = false;
	bool slice_job_active_ = false;
	uint64_t slice_job_generation_ = 0;
	size_t completed_slices_ = 0;
	bool slice_job_failed_ = false;
	StreamFrame slice_frame_;
	std::string slice_error_;
	SliceWorkerState slice_workers_state_[kTurboSliceCount];
};
