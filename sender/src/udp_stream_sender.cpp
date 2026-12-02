#include "udp_stream_sender.hpp"

#include <Windows.h>

#include <WinSock2.h>

#include <algorithm>
#include <avrt.h>
#include <cstdio>
#include <iterator>
#include <mutex>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")

static void BoostCurrentThread()
{
	DWORD task_index = 0;
	HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
	if (task)
		AvSetMmThreadPriority(task, AVRT_PRIORITY_CRITICAL);

	THREAD_POWER_THROTTLING_STATE state = {};
	state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
	state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
	state.StateMask = 0;
	SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling,
			     &state, sizeof(state));
}

UdpStreamSender::UdpStreamSender() {}

UdpStreamSender::~UdpStreamSender()
{
	Stop();
}

bool UdpStreamSender::Start(const std::string &ip, uint16_t port,
			    const UdpStreamSettings &settings, std::string &error)
{
	Stop();

	if (ip.empty()) {
		error = "Destination IP is empty";
		return false;
	}
	if (settings.h264Mode) {
		H264UdpOutputSettings h264Settings;
		h264Settings.ip = ip;
		h264Settings.port = port;
		h264Settings.encoderId = settings.h264EncoderId;
		h264Settings.outputWidth = settings.outputWidth;
		h264Settings.targetFps = settings.targetFps;
		h264Settings.bitrateKbps = settings.h264BitrateKbps;
		h264Settings.adaptive = settings.adaptive;
		if (!h264_output_.Start(h264Settings, error))
			return false;
		h264_mode_ = true;
		running_.store(true);
		return true;
	}
	if (!EnsureWinsock(error))
		return false;
	if (!capture_.Start(settings.outputWidth, settings.targetFps, error))
		return false;
	if (!packet_sender_.Open(ip, port, error)) {
		capture_.Stop();
		return false;
	}
	if (!settings.turboMode && !full_frame_encoder_.Init(error)) {
		packet_sender_.Close();
		capture_.Stop();
		return false;
	}

	{
		std::lock_guard<std::mutex> lock(state_mutex_);
		stop_worker_ = false;
		turbo_mode_ = settings.turboMode;
		target_fps_.store(std::clamp(settings.targetFps, 1, 240));
			maximum_fps_.store(target_fps_.load());
		jpeg_quality_.store(std::clamp(settings.jpegQuality, 1, 100));
			maximum_jpeg_quality_.store(jpeg_quality_.load());
			adaptive_ = settings.adaptive;
			recent_sent_frames_.clear();
			baseline_feedback_rtt_ms_ = -1.0;
			bad_feedback_samples_ = 0;
			good_feedback_samples_ = 0;
			last_receiver_dropped_frames_ = 0;
			last_adaptation_ = std::chrono::steady_clock::now();
		stop_slice_workers_ = false;
		slice_job_active_ = false;
		slice_job_generation_ = 0;
		completed_slices_ = 0;
		slice_job_failed_ = false;
		slice_error_.clear();
		frame_id_.store(0);
		encoded_frames_window_.store(0);
		sent_frames_window_ = 0;
		sent_bytes_window_ = 0;
		send_failures_window_ = 0;
		send_time_ms_window_ = 0.0;
		encode_fps_ = 0.0;
		send_error_.clear();
		fps_window_start_ = std::chrono::steady_clock::now();
		endpoint_ = ip + ":" + std::to_string(port);
		status_text_ = "Streaming to " + endpoint_;
	}

	timeBeginPeriod(1);

	PROCESS_POWER_THROTTLING_STATE throttle = {};
	throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	throttle.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	throttle.StateMask = 0;
	SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
			      &throttle, sizeof(throttle));

	running_.store(true);
	workers_.emplace_back(&UdpStreamSender::WorkerMain, this);
	if (settings.turboMode) {
		for (size_t i = 0; i < kTurboSliceCount; ++i)
			workers_.emplace_back(&UdpStreamSender::SliceWorkerMain, this, i);
	}

	return true;
}

void UdpStreamSender::Stop()
{
	if (h264_mode_) {
		running_.store(false);
		h264_output_.Stop();
		h264_mode_ = false;
		std::lock_guard<std::mutex> lock(state_mutex_);
		status_text_ = "Idle";
		return;
	}
	running_.store(false);
	capture_.Stop();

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

	packet_sender_.Close();
	timeEndPeriod(1);
	full_frame_encoder_.Shutdown();

	std::lock_guard<std::mutex> lock(state_mutex_);
	status_text_ = "Idle";
}

bool UdpStreamSender::IsRunning() const
{
	return h264_mode_ ? h264_output_.IsRunning() : running_.load();
}

std::string UdpStreamSender::GetStatusText() const
{
	if (h264_mode_)
		return h264_output_.GetStatusText();
	std::lock_guard<std::mutex> lock(state_mutex_);
	return status_text_;
}

void UdpStreamSender::WorkerMain()
{
	BoostCurrentThread();

	std::vector<EncodedSlice> slices;
	std::string error;

	while (running_.load()) {
		ProcessFeedback();
		StreamFrame frame = {};
		if (!capture_.WaitAndAcquireFrame(frame, 100))
			continue;

		if (capture_.HasCallbackFault()) {
			std::lock_guard<std::mutex> lock(state_mutex_);
			status_text_ = "Stopped: " + capture_.GetCallbackFaultText();
			running_.store(false);
			capture_.RecycleFrame(frame);
			break;
		}

		const uint32_t frame_id = frame_id_.fetch_add(1) + 1;
		error.clear();

		if (turbo_mode_) {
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
			slices.resize(1);
			if (!full_frame_encoder_.EncodeFullFrame(frame, jpeg_quality_.load(), slices[0], error)) {
				std::lock_guard<std::mutex> lock(state_mutex_);
				status_text_ = error;
				capture_.RecycleFrame(frame);
				continue;
			}
		}

		if (!error.empty()) {
			std::lock_guard<std::mutex> lock(state_mutex_);
			status_text_ = error;
			capture_.RecycleFrame(frame);
			continue;
		}

		encoded_frames_window_.fetch_add(1);

		const auto send_started = std::chrono::steady_clock::now();
		const bool send_succeeded = packet_sender_.SendFrame(frame_id, frame, slices, error);
		const auto send_finished = std::chrono::steady_clock::now();
		const double send_elapsed_ms = std::chrono::duration<double, std::milli>(send_finished - send_started).count();

		{
			std::lock_guard<std::mutex> lock(state_mutex_);
			if (send_succeeded) {
				++sent_frames_window_;
				send_time_ms_window_ += send_elapsed_ms;
				for (const auto &slice : slices)
					sent_bytes_window_ += slice.jpeg_size;
				recent_sent_frames_.push_back({frame_id, send_finished});
				while (recent_sent_frames_.size() > 120)
					recent_sent_frames_.pop_front();
			} else {
				++send_failures_window_;
				send_error_ = error;
			}
			UpdateStatusTextLocked();
		}
		ProcessFeedback();
		capture_.RecycleFrame(frame);
	}
}

void UdpStreamSender::ProcessFeedback()
{
	UdpJpegFeedbackPacket feedback = {};
	while (packet_sender_.ReceiveFeedback(feedback)) {
		if (!adaptive_)
			continue;
		const auto sent = std::find_if(recent_sent_frames_.begin(), recent_sent_frames_.end(),
			[&](const SentFrame &frame) { return frame.id == feedback.frame_id; });
		if (sent == recent_sent_frames_.end())
			continue;

		const auto now = std::chrono::steady_clock::now();
		const double round_trip_ms = std::chrono::duration<double, std::milli>(now - sent->sentAt).count();
		recent_sent_frames_.erase(recent_sent_frames_.begin(), std::next(sent));
		if (baseline_feedback_rtt_ms_ < 0.0 || round_trip_ms < baseline_feedback_rtt_ms_)
			baseline_feedback_rtt_ms_ = round_trip_ms;
		const double excess_ms = std::max(0.0, round_trip_ms - baseline_feedback_rtt_ms_);

		const int current_fps = target_fps_.load();
		const int current_quality = jpeg_quality_.load();
		const bool decode_lag = feedback.decoded_fps > 0 &&
			static_cast<int>(feedback.decoded_fps) * 10 < current_fps * 8;
		const bool decode_slow = feedback.decode_time_ms > 0 &&
			feedback.decode_time_ms * current_fps > 800;
		const bool receiverDroppedFrames = feedback.dropped_frames != last_receiver_dropped_frames_;
		last_receiver_dropped_frames_ = feedback.dropped_frames;
		const bool congested = excess_ms >= 100.0 || decode_lag || decode_slow || receiverDroppedFrames;
		if (congested) {
			++bad_feedback_samples_;
			good_feedback_samples_ = 0;
		} else if (excess_ms < 50.0 &&
			   (feedback.decoded_fps == 0 || static_cast<int>(feedback.decoded_fps) * 10 >= current_fps * 9)) {
			++good_feedback_samples_;
			bad_feedback_samples_ = 0;
		} else {
			bad_feedback_samples_ = 0;
			good_feedback_samples_ = 0;
		}

		if (now - last_adaptation_ < std::chrono::seconds(1))
			continue;
		if (bad_feedback_samples_ >= 2) {
			const int next_fps = std::max(5, current_fps * 4 / 5);
			const int next_quality = std::max(40, current_quality - 5);
			if (next_fps != current_fps) {
				target_fps_.store(next_fps);
				capture_.SetTargetFps(next_fps);
			}
			jpeg_quality_.store(next_quality);
			bad_feedback_samples_ = 0;
			last_adaptation_ = now;
		} else if (good_feedback_samples_ >= 15) {
			const int next_fps = std::min(maximum_fps_.load(), current_fps + 5);
			const int next_quality = std::min(maximum_jpeg_quality_.load(), current_quality + 2);
			if (next_fps != current_fps) {
				target_fps_.store(next_fps);
				capture_.SetTargetFps(next_fps);
			}
			jpeg_quality_.store(next_quality);
			good_feedback_samples_ = 0;
			last_adaptation_ = now;
		}
	}
	if (!adaptive_)
		return;

	const auto now = std::chrono::steady_clock::now();
	if (!recent_sent_frames_.empty() &&
	    now - recent_sent_frames_.front().sentAt >= std::chrono::milliseconds(500) &&
	    now - last_adaptation_ >= std::chrono::seconds(1)) {
		const int current_fps = target_fps_.load();
		const int next_fps = std::max(5, current_fps * 4 / 5);
		const int next_quality = std::max(40, jpeg_quality_.load() - 5);
		if (next_fps != current_fps) {
			target_fps_.store(next_fps);
			capture_.SetTargetFps(next_fps);
		}
		jpeg_quality_.store(next_quality);
		last_adaptation_ = now;
	}
}

void UdpStreamSender::SliceWorkerMain(size_t slice_index)
{
	BoostCurrentThread();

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
			*frame, slice_index, kTurboSliceCount, jpeg_quality_.load(), slice, encode_error);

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
	if (elapsed_ms < 1000)
		return;

	encode_fps_ = (encoded_frames_window_.load() * 1000.0) / (double)elapsed_ms;
	const double send_fps = (sent_frames_window_ * 1000.0) / (double)elapsed_ms;
	const double average_send_ms = sent_frames_window_ ? send_time_ms_window_ / sent_frames_window_ : 0.0;
	const double send_mbps = (sent_bytes_window_ * 8.0) / (double)elapsed_ms / 1000.0;
	encoded_frames_window_.store(0);
	fps_window_start_ = now;

	char buf[160];
	snprintf(buf, sizeof(buf), "Capture %.1f fps | Encode %.1f fps | UDP %.1f fps, %.1f ms, %.1f Mbps | Target %d fps Q%d | errors %u",
		 capture_.GetCaptureFps(), encode_fps_, send_fps, average_send_ms, send_mbps,
		 target_fps_.load(), jpeg_quality_.load(),
		 static_cast<unsigned int>(send_failures_window_));
	status_text_ = buf;
	if (!send_error_.empty()) {
		status_text_ += " | Last error: " + send_error_;
		send_error_.clear();
	}
	sent_frames_window_ = 0;
	sent_bytes_window_ = 0;
	send_failures_window_ = 0;
	send_time_ms_window_ = 0.0;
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
