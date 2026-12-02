#pragma once

#include "obs_frame_capture.hpp"
#include "h264_udp_output.hpp"
#include "stream_frame_types.hpp"
#include "turbojpeg_encoder.hpp"
#include "udp_packet_sender.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct UdpStreamSettings {
	bool turboMode = false;
	bool h264Mode = false;
	std::string h264EncoderId;
	uint32_t outputWidth = 0;
	int targetFps = 60;
	int jpegQuality = 90;
	int h264BitrateKbps = 6000;
	bool adaptive = true;
};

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

	bool Start(const std::string &ip, uint16_t port, const UdpStreamSettings &settings,
		   std::string &error);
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
	void ProcessFeedback();
	void UpdateStatusTextLocked();
	bool EnsureWinsock(std::string &error);

	std::atomic<bool> running_{false};
	std::atomic<uint32_t> frame_id_{0};
	std::atomic<uint32_t> encoded_frames_window_{0};
	std::atomic<int> target_fps_{60};
	std::atomic<int> maximum_fps_{60};
	std::atomic<int> jpeg_quality_{90};
	std::atomic<int> maximum_jpeg_quality_{90};
	struct SentFrame {
		uint32_t id = 0;
		std::chrono::steady_clock::time_point sentAt{};
	};
	std::deque<SentFrame> recent_sent_frames_;
	double baseline_feedback_rtt_ms_ = -1.0;
	uint32_t bad_feedback_samples_ = 0;
	uint32_t good_feedback_samples_ = 0;
	uint32_t last_receiver_dropped_frames_ = 0;
	std::chrono::steady_clock::time_point last_adaptation_{};
	bool adaptive_ = true;
	uint32_t sent_frames_window_ = 0;
	uint64_t sent_bytes_window_ = 0;
	uint32_t send_failures_window_ = 0;
	double send_time_ms_window_ = 0.0;

	mutable std::mutex state_mutex_;
	std::vector<std::thread> workers_;
	ObsFrameCapture capture_;
	H264UdpOutput h264_output_;
	bool h264_mode_ = false;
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
