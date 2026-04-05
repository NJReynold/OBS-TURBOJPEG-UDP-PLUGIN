#include "udp_stream_sender.hpp"

#include <Windows.h>

#include <WinSock2.h>

#include <iomanip>
#include <mutex>
#include <sstream>

UdpStreamSender::UdpStreamSender() {}

UdpStreamSender::~UdpStreamSender()
{
	Stop();
}

bool UdpStreamSender::Start(const std::string &ip, uint16_t port, bool turbo_mode,
			    std::string &error)
{
	Stop();

	if (ip.empty()) {
		error = "Destination IP is empty";
		return false;
	}
	if (!EnsureWinsock(error))
		return false;
	if (!capture_.Start(error))
		return false;
	if (!packet_sender_.Open(ip, port, error)) {
		capture_.Stop();
		return false;
	}
	if (!turbo_mode && !full_frame_encoder_.Init(error)) {
		packet_sender_.Close();
		capture_.Stop();
		return false;
	}

	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		stop_worker_ = false;
		turbo_mode_ = turbo_mode;
		stop_slice_workers_ = false;
		slice_job_active_ = false;
		slice_job_generation_ = 0;
		completed_slices_ = 0;
		slice_job_failed_ = false;
		slice_error_.clear();
		frame_id_.store(0);
		encoded_frames_window_.store(0);
		encode_fps_ = 0.0;
		fps_window_start_ = std::chrono::steady_clock::now();
		endpoint_ = ip + ":" + std::to_string(port);
		status_text_ = "Streaming to " + endpoint_;
	}

	running_.store(true);
	workers_.emplace_back(&UdpStreamSender::WorkerMain, this);
	if (turbo_mode_) {
		for (size_t i = 0; i < kTurboSliceCount; ++i)
			workers_.emplace_back(&UdpStreamSender::SliceWorkerMain, this, i);
	}
	return true;
}

void UdpStreamSender::Stop()
{
	running_.store(false);
	capture_.Stop();
	packet_sender_.Close();

	if (!workers_.empty()) {
		{
			std::lock_guard<std::mutex> lock(state_mutex_);
			stop_worker_ = true;
		}
		{
			std::lock_guard<std::mutex> lock(slice_mutex_);
			stop_slice_workers_ = true;
			slice_job_active_ = false;
		}
		slice_ready_.notify_all();
		slice_done_.notify_all();
		for (auto &worker : workers_) {
			if (worker.joinable())
				worker.join();
		}
		workers_.clear();
	}

	full_frame_encoder_.Shutdown();

	std::lock_guard<std::mutex> lock(state_mutex_);
	status_text_ = "Idle";
}

bool UdpStreamSender::IsRunning() const
{
	return running_.load();
}

std::string UdpStreamSender::GetStatusText() const
{
	std::lock_guard<std::mutex> lock(state_mutex_);
	return status_text_;
}

void UdpStreamSender::WorkerMain()
{
	while (running_.load()) {
		StreamFrame frame = {};
		if (!capture_.AcquireLatestFrame(frame)) {
			Sleep(1);
			continue;
		}

		if (capture_.HasCallbackFault()) {
			std::lock_guard<std::mutex> lock(state_mutex_);
			status_text_ = "Stopped: " + capture_.GetCallbackFaultText();
			running_.store(false);
			capture_.RecycleFrame(frame);
			break;
		}

		const uint32_t frame_id = frame_id_.fetch_add(1) + 1;
		std::vector<EncodedSlice> slices;
		std::string error;

		if (turbo_mode_) {
			// Turbo-only section:
			// Encode the newest frame as two horizontal slices in parallel.
			{
				std::lock_guard<std::mutex> lock(slice_mutex_);
				std::swap(slice_frame_, frame);
				for (size_t i = 0; i < kTurboSliceCount; ++i) {
					slice_workers_state_[i].ready = false;
					slice_workers_state_[i].result = {};
				}
				slice_job_failed_ = false;
				slice_error_.clear();
				completed_slices_ = 0;
				slice_job_active_ = true;
				++slice_job_generation_;
			}
			slice_ready_.notify_all();

			{
				std::unique_lock<std::mutex> lock(slice_mutex_);
				slice_done_.wait(lock, [this] {
					return stop_slice_workers_ || slice_job_failed_ ||
					       completed_slices_ >= kTurboSliceCount;
				});

				if (slice_job_failed_) {
					error = slice_error_;
				} else {
					slices.resize(kTurboSliceCount);
					for (size_t i = 0; i < kTurboSliceCount; ++i)
						slices[i] = std::move(slice_workers_state_[i].result);
				}

				slice_job_active_ = false;
				std::swap(frame, slice_frame_);
			}
		} else {
			// Normal mode section:
			// Encode the full frame as one JPEG.
			EncodedSlice slice = {};
			if (!full_frame_encoder_.EncodeFullFrame(frame, slice, error)) {
				std::lock_guard<std::mutex> lock(state_mutex_);
				status_text_ = error;
				capture_.RecycleFrame(frame);
				continue;
			}
			slices.push_back(std::move(slice));
		}

		if (!error.empty()) {
			std::lock_guard<std::mutex> lock(state_mutex_);
			status_text_ = error;
			capture_.RecycleFrame(frame);
			continue;
		}

		if (!packet_sender_.SendFrame(frame_id, frame, slices, error)) {
			std::lock_guard<std::mutex> lock(state_mutex_);
			status_text_ = error;
			capture_.RecycleFrame(frame);
			continue;
		}

		encoded_frames_window_.fetch_add(1);
		{
			std::lock_guard<std::mutex> lock(state_mutex_);
			UpdateStatusTextLocked();
		}
		capture_.RecycleFrame(frame);
	}
}

void UdpStreamSender::SliceWorkerMain(size_t slice_index)
{
	std::string error;
	if (!slice_workers_state_[slice_index].encoder.Init(error))
		return;

	uint64_t seen_generation = 0;
	while (true) {
		const StreamFrame *frame = nullptr;
		{
			std::unique_lock<std::mutex> lock(slice_mutex_);
			slice_ready_.wait(lock, [this, seen_generation] {
				return stop_slice_workers_ ||
				       (slice_job_active_ && slice_job_generation_ != seen_generation);
			});
			if (stop_slice_workers_)
				break;

			seen_generation = slice_job_generation_;
			frame = &slice_frame_;
		}

		EncodedSlice slice = {};
		std::string encode_error;
		const bool ok = slice_workers_state_[slice_index].encoder.EncodeFrameSlice(
			*frame, slice_index, kTurboSliceCount, slice, encode_error);

		std::lock_guard<std::mutex> lock(slice_mutex_);
		if (stop_slice_workers_ || seen_generation != slice_job_generation_)
			continue;

		if (!ok) {
			slice_job_failed_ = true;
			slice_error_ = encode_error;
			slice_done_.notify_one();
			continue;
		}

		slice_workers_state_[slice_index].result = std::move(slice);
		slice_workers_state_[slice_index].ready = true;
		++completed_slices_;
		if (completed_slices_ >= kTurboSliceCount)
			slice_done_.notify_one();
	}
}

void UdpStreamSender::UpdateStatusTextLocked()
{
	const auto now = std::chrono::steady_clock::now();
	const auto elapsed_ms =
		std::chrono::duration_cast<std::chrono::milliseconds>(now - fps_window_start_).count();
	if (elapsed_ms >= 1000) {
		encode_fps_ = (encoded_frames_window_.load() * 1000.0) / (double)elapsed_ms;
		encoded_frames_window_.store(0);
		fps_window_start_ = now;
	}

	std::ostringstream status;
	status << "Capture " << std::fixed << std::setprecision(1) << capture_.GetCaptureFps()
	       << " fps | Encode " << std::fixed << std::setprecision(1) << encode_fps_
	       << " fps";
	status_text_ = status.str();
}

bool UdpStreamSender::EnsureWinsock(std::string &error)
{
	static std::once_flag once;
	static bool ok = false;
	static std::string startup_error;

	std::call_once(once, [] {
		WSADATA data = {};
		if (WSAStartup(MAKEWORD(2, 2), &data) == 0)
			ok = true;
		else
			startup_error = "WSAStartup failed";
	});

	if (!ok)
		error = startup_error;
	return ok;
}
