#include "h264_udp_output.hpp"

#include "udp_packet_sender.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace
{
	constexpr const char *kOutputId = "obs_udph264_output";

	struct SentFrame
	{
		uint32_t id = 0;
		std::chrono::steady_clock::time_point sentAt{};
	};

	struct EncodedAccessUnit
	{
		uint32_t id = 0;
		uint16_t width = 0;
		uint16_t height = 0;
		bool keyframe = false;
		size_t extraDataSize = 0;
		std::vector<uint8_t> payload;
		obs_encoder_t *encoder = nullptr;
	};

	struct H264UdpOutputData
	{
		obs_output_t *output = nullptr;
		UdpPacketSender sender;
		std::string ip;
		uint16_t port = 0;
		bool adaptive = true;
		std::atomic<int> bitrateKbps{6000};
		int maximumBitrateKbps = 6000;
		std::atomic<uint32_t> frameId{0};
		uint64_t encodedFrames = 0;
		uint64_t sentFrames = 0;
		uint64_t bytesSent = 0;
		uint64_t bytesSentWindow = 0;
		uint64_t errors = 0;
		uint64_t droppedFrames = 0;
		double sendTimeMs = 0.0;
		double baselineRttMs = -1.0;
		uint32_t badSamples = 0;
		uint32_t goodSamples = 0;
		uint32_t lastReceiverDroppedFrames = 0;
		std::atomic<uint16_t> receiverDecodedFps{0};
		std::atomic<uint16_t> receiverDecodeTimeMs{0};
		std::atomic<uint32_t> receiverDroppedFrames{0};
		std::chrono::steady_clock::time_point lastAdaptation = std::chrono::steady_clock::now();
		std::chrono::steady_clock::time_point statusWindowStart = std::chrono::steady_clock::now();
		std::deque<SentFrame> recentSentFrames;
		std::condition_variable packetReady;
		std::thread senderThread;
		std::optional<EncodedAccessUnit> pendingPacket;
		bool stopSender = false;
		bool awaitingKeyframe = false;
		std::string lastError;
		std::mutex mutex;
	};

	// OBS type_data belongs to the registered output type, not an output instance.
	std::mutex g_output_data_mutex;
	std::unordered_map<obs_output_t *, H264UdpOutputData *> g_output_data;

	const char *GetName(void *)
	{
		return "OBS UDP H.264";
	}

	void *Create(obs_data_t *settings, obs_output_t *output)
	{
		auto data = std::make_unique<H264UdpOutputData>();
		data->output = output;
		const char *ip = obs_data_get_string(settings, "ip");
		data->ip = ip ? ip : "";
		const long long port = obs_data_get_int(settings, "port");
		data->port = static_cast<uint16_t>(std::clamp<long long>(port, 0, 65535));
		data->adaptive = obs_data_get_bool(settings, "adaptive");
		data->bitrateKbps.store(static_cast<int>(std::clamp<long long>(
				obs_data_get_int(settings, "bitrate_kbps"), 500, 50000)));
		data->maximumBitrateKbps = data->bitrateKbps.load();
		{
			std::lock_guard<std::mutex> lock(g_output_data_mutex);
			g_output_data.emplace(output, data.get());
		}
		return data.release();
	}

	void Destroy(void *opaque)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		{
			std::lock_guard<std::mutex> lock(g_output_data_mutex);
			g_output_data.erase(data->output);
		}
		{
			std::lock_guard<std::mutex> lock(data->mutex);
			data->stopSender = true;
			if (data->pendingPacket && data->pendingPacket->encoder)
				obs_encoder_release(data->pendingPacket->encoder);
			data->pendingPacket.reset();
		}
		data->packetReady.notify_all();
		if (data->senderThread.joinable())
			data->senderThread.join();
		data->sender.Close();
		delete data;
	}

	void StopSendWorker(H264UdpOutputData *data)
	{
		{
			std::lock_guard<std::mutex> lock(data->mutex);
			data->stopSender = true;
			if (data->pendingPacket && data->pendingPacket->encoder)
				obs_encoder_release(data->pendingPacket->encoder);
			data->pendingPacket.reset();
		}
		data->packetReady.notify_all();
		if (data->senderThread.joinable())
			data->senderThread.join();
	}

	void ProcessFeedback(H264UdpOutputData *data, obs_encoder_t *encoder);

	bool Start(void *opaque)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		std::string error;
		if (!data->sender.Open(data->ip, data->port, error))
		{
			data->lastError = error;
			obs_output_set_last_error(data->output, error.c_str());
			return false;
		}
		{
			std::lock_guard<std::mutex> lock(data->mutex);
			data->stopSender = false;
			data->awaitingKeyframe = false;
		}
		data->senderThread = std::thread([data]
																		 {
		while (true) {
			EncodedAccessUnit packet;
			{
				std::unique_lock<std::mutex> lock(data->mutex);
				data->packetReady.wait(lock, [data] { return data->stopSender || data->pendingPacket.has_value(); });
				if (data->stopSender && !data->pendingPacket)
					return;
				packet = std::move(*data->pendingPacket);
				data->pendingPacket.reset();
			}

			const uint8_t *extraData = packet.extraDataSize > 0 ? packet.payload.data() : nullptr;
			const uint8_t *encodedData = packet.payload.data() + packet.extraDataSize;
			const size_t encodedSize = packet.payload.size() - packet.extraDataSize;
			const auto started = std::chrono::steady_clock::now();
			std::string sendError;
			const bool sent = data->sender.SendH264Frame(
				packet.id, packet.width, packet.height, packet.keyframe,
				extraData, packet.extraDataSize, encodedData, encodedSize, sendError);
			const auto sentAt = std::chrono::steady_clock::now();

			{
				std::lock_guard<std::mutex> lock(data->mutex);
				data->sendTimeMs += std::chrono::duration<double, std::milli>(sentAt - started).count();
				if (sent) {
					++data->sentFrames;
					data->bytesSent += packet.payload.size();
					data->bytesSentWindow += packet.payload.size();
					data->recentSentFrames.push_back({packet.id, sentAt});
					while (data->recentSentFrames.size() > 120)
						data->recentSentFrames.pop_front();
				} else {
					++data->errors;
					data->lastError = sendError;
					obs_output_set_last_error(data->output, sendError.c_str());
				}
			}
			if (sent)
				ProcessFeedback(data, packet.encoder);
			obs_encoder_release(packet.encoder);
		} });
		if (!obs_output_can_begin_data_capture(data->output, 0) ||
				!obs_output_initialize_encoders(data->output, 0) ||
				!obs_output_begin_data_capture(data->output, 0))
		{
			StopSendWorker(data);
			data->sender.Close();
			data->lastError = "OBS could not start the H.264 video encoder";
			obs_output_set_last_error(data->output, data->lastError.c_str());
			return false;
		}
		return true;
	}

	void Stop(void *opaque, uint64_t)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		obs_output_end_data_capture(data->output);
		StopSendWorker(data);
		data->sender.Close();
	}

	void SetBitrate(H264UdpOutputData *data, obs_encoder_t *encoder, int bitrateKbps)
	{
		if (!encoder || (obs_encoder_get_caps(encoder) & OBS_ENCODER_CAP_DYN_BITRATE) == 0)
			return;
		obs_data_t *settings = obs_encoder_get_settings(encoder);
		if (!settings)
			return;
		obs_data_set_int(settings, "bitrate", bitrateKbps);
		obs_encoder_update(encoder, settings);
		obs_data_release(settings);
		data->bitrateKbps.store(bitrateKbps);
	}

	void ProcessFeedback(H264UdpOutputData *data, obs_encoder_t *encoder)
	{
		UdpJpegFeedbackPacket feedback = {};
		while (data->sender.ReceiveFeedback(feedback))
		{
			if (!data->adaptive)
				continue;
			const auto sent = std::find_if(data->recentSentFrames.begin(), data->recentSentFrames.end(),
																		 [&](const SentFrame &frame)
																		 { return frame.id == feedback.frame_id; });
			if (sent == data->recentSentFrames.end())
				continue;

			const auto now = std::chrono::steady_clock::now();
			const double rttMs = std::chrono::duration<double, std::milli>(now - sent->sentAt).count();
			data->recentSentFrames.erase(data->recentSentFrames.begin(), std::next(sent));
			if (data->baselineRttMs < 0.0 || rttMs < data->baselineRttMs)
				data->baselineRttMs = rttMs;
			const double excessMs = std::max(0.0, rttMs - data->baselineRttMs);
			const uint32_t divisor = std::max(1U, obs_encoder_get_frame_rate_divisor(encoder));
			const uint32_t sourceFps = static_cast<uint32_t>(obs_get_active_fps());
			const uint32_t outputFps = std::max(1U, sourceFps / divisor);
			const uint32_t decodedFps = feedback.decoded_fps;
			data->receiverDecodedFps.store(feedback.decoded_fps);
			data->receiverDecodeTimeMs.store(feedback.decode_time_ms);
			data->receiverDroppedFrames.store(feedback.dropped_frames);
			const bool slowDecode = decodedFps > 0 && decodedFps * 10U < outputFps * 8U;
			const bool slowFrame = feedback.decode_time_ms > 0 && feedback.decode_time_ms * outputFps > 800;
			const bool receiverDroppedFrames = feedback.dropped_frames != data->lastReceiverDroppedFrames;
			data->lastReceiverDroppedFrames = feedback.dropped_frames;
			const bool congested = excessMs >= 100.0 || slowDecode || slowFrame || receiverDroppedFrames;
			if (congested)
			{
				++data->badSamples;
				data->goodSamples = 0;
			}
			else if (excessMs < 50.0 &&
							 (decodedFps == 0 || decodedFps * 10U >= outputFps * 9U))
			{
				++data->goodSamples;
				data->badSamples = 0;
			}
			else
			{
				data->badSamples = 0;
				data->goodSamples = 0;
			}

			if (now - data->lastAdaptation < std::chrono::seconds(1))
				continue;
			if (data->badSamples >= 2)
			{
				SetBitrate(data, encoder, std::max(500, data->bitrateKbps.load() * 4 / 5));
				data->badSamples = 0;
				data->lastAdaptation = now;
			}
			else if (data->goodSamples >= 15)
			{
				const int currentBitrate = data->bitrateKbps.load();
				SetBitrate(data, encoder, std::min(data->maximumBitrateKbps, currentBitrate + std::max(250, currentBitrate / 10)));
				data->goodSamples = 0;
				data->lastAdaptation = now;
			}
		}
		if (!data->adaptive)
			return;

		const auto now = std::chrono::steady_clock::now();
		if (!data->recentSentFrames.empty() &&
				now - data->recentSentFrames.front().sentAt >= std::chrono::milliseconds(500) &&
				now - data->lastAdaptation >= std::chrono::seconds(1))
		{
			SetBitrate(data, encoder, std::max(500, data->bitrateKbps * 4 / 5));
			data->badSamples = 0;
			data->lastAdaptation = now;
		}
	}

	void EncodedPacket(void *opaque, encoder_packet *packet)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		if (!packet || packet->type != OBS_ENCODER_VIDEO || !packet->encoder || !packet->data || packet->size == 0)
			return;

		uint8_t *extraData = nullptr;
		size_t extraDataSize = 0;
		obs_encoder_get_extra_data(packet->encoder, &extraData, &extraDataSize);
		EncodedAccessUnit accessUnit;
		accessUnit.id = ++data->frameId;
		accessUnit.width = static_cast<uint16_t>(obs_encoder_get_width(packet->encoder));
		accessUnit.height = static_cast<uint16_t>(obs_encoder_get_height(packet->encoder));
		accessUnit.keyframe = packet->keyframe;
		accessUnit.extraDataSize = extraDataSize;
		accessUnit.encoder = obs_encoder_get_ref(packet->encoder);
		accessUnit.payload.resize(extraDataSize + packet->size);
		if (extraDataSize > 0 && extraData)
			memcpy(accessUnit.payload.data(), extraData, extraDataSize);
		memcpy(accessUnit.payload.data() + extraDataSize, packet->data, packet->size);
		{
			std::lock_guard<std::mutex> lock(data->mutex);
			++data->encodedFrames;
			if (data->stopSender)
			{
				obs_encoder_release(accessUnit.encoder);
				return;
			}
			if ((data->awaitingKeyframe || data->pendingPacket.has_value()) && !accessUnit.keyframe)
			{
				data->awaitingKeyframe = true;
				++data->droppedFrames;
				obs_encoder_release(accessUnit.encoder);
				return;
			}
			if (data->pendingPacket)
			{
				if (data->pendingPacket->encoder)
					obs_encoder_release(data->pendingPacket->encoder);
				++data->droppedFrames;
				data->awaitingKeyframe = false;
			}
			data->pendingPacket = std::move(accessUnit);
		}
		data->packetReady.notify_one();
	}

	uint64_t GetTotalBytes(void *opaque)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		std::lock_guard<std::mutex> lock(data->mutex);
		return data->bytesSent;
	}

	int GetDroppedFrames(void *opaque)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		std::lock_guard<std::mutex> lock(data->mutex);
		return static_cast<int>(std::min<uint64_t>(data->errors + data->droppedFrames, INT_MAX));
	}

	float GetCongestion(void *opaque)
	{
		auto *data = static_cast<H264UdpOutputData *>(opaque);
		std::lock_guard<std::mutex> lock(data->mutex);
		const uint64_t elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
																	 std::chrono::steady_clock::now() - data->statusWindowStart)
																	 .count();
		if (elapsedMs == 0 || data->sentFrames == 0)
			return 0.0f;
		return static_cast<float>(std::min(1.0, data->sendTimeMs / elapsedMs));
	}

	obs_output_info MakeOutputInfo()
	{
		obs_output_info info = {};
		info.id = kOutputId;
		info.flags = OBS_OUTPUT_VIDEO | OBS_OUTPUT_ENCODED;
		info.get_name = GetName;
		info.create = Create;
		info.destroy = Destroy;
		info.start = Start;
		info.stop = Stop;
		info.encoded_packet = EncodedPacket;
		info.get_total_bytes = GetTotalBytes;
		info.get_dropped_frames = GetDroppedFrames;
		info.get_congestion = GetCongestion;
		info.encoded_video_codecs = "h264";
		return info;
	}

	const obs_output_info kOutputInfo = MakeOutputInfo();
}

void RegisterH264UdpOutput()
{
	obs_register_output(&kOutputInfo);
}

H264UdpOutput::~H264UdpOutput()
{
	Stop();
}

bool H264UdpOutput::Start(const H264UdpOutputSettings &settings, std::string &error)
{
	Stop();
	if (settings.ip.empty() || settings.port == 0 || settings.encoderId.empty())
	{
		error = "H.264 output settings are incomplete";
		return false;
	}

	obs_data_t *outputSettings = obs_data_create();
	obs_data_set_string(outputSettings, "ip", settings.ip.c_str());
	obs_data_set_int(outputSettings, "port", settings.port);
	obs_data_set_int(outputSettings, "bitrate_kbps", settings.bitrateKbps);
	obs_data_set_bool(outputSettings, "adaptive", settings.adaptive);
	output_ = obs_output_create(kOutputId, "OBS UDP H.264", outputSettings, nullptr);
	obs_data_release(outputSettings);
	if (!output_)
	{
		error = "Could not create OBS H.264 output";
		return false;
	}

	obs_data_t *encoderSettings = obs_encoder_defaults(settings.encoderId.c_str());
	if (!encoderSettings)
	{
		error = "OBS H.264 encoder settings are unavailable";
		Stop();
		return false;
	}
	obs_data_set_int(encoderSettings, "bitrate", settings.bitrateKbps);
	if (settings.encoderId == "obs_x264")
	{
		obs_data_set_string(encoderSettings, "preset", "ultrafast");
		obs_data_set_string(encoderSettings, "tune", "zerolatency");
		obs_data_set_int(encoderSettings, "keyint_sec", 1);
	}
	encoder_ = obs_video_encoder_create(settings.encoderId.c_str(), "OBS UDP H.264 Encoder",
																			encoderSettings, nullptr);
	obs_data_release(encoderSettings);
	if (!encoder_)
	{
		error = "Could not create the selected OBS H.264 encoder";
		Stop();
		return false;
	}

	obs_encoder_set_video(encoder_, obs_get_video());
	obs_output_set_video_encoder(output_, encoder_);
	if (settings.outputWidth > 0)
	{
		obs_video_info videoInfo = {};
		if (!obs_get_video_info(&videoInfo) || videoInfo.output_width == 0)
		{
			error = "OBS video output info is not available";
			Stop();
			return false;
		}
		const uint32_t width = std::max(2U, std::min(settings.outputWidth, videoInfo.output_width) & ~1U);
		const uint32_t height = std::max(2U, static_cast<uint32_t>(
																						 (videoInfo.output_height * static_cast<uint64_t>(width) / videoInfo.output_width) & ~1ULL));
		obs_encoder_set_scaled_size(encoder_, width, height);
	}

	obs_video_info videoInfo = {};
	const uint32_t sourceFps = obs_get_video_info(&videoInfo) && videoInfo.fps_den != 0
																 ? (videoInfo.fps_num + videoInfo.fps_den / 2) / videoInfo.fps_den
																 : 60;
	const uint32_t targetFps = static_cast<uint32_t>(std::max(1, settings.targetFps));
	const uint32_t divisor = std::max(1U, (sourceFps + targetFps - 1) / targetFps);
	if (!obs_encoder_set_frame_rate_divisor(encoder_, divisor))
	{
		error = "OBS could not apply the requested H.264 frame rate";
		Stop();
		return false;
	}
	if (!obs_output_start(output_))
	{
		const char *lastError = obs_output_get_last_error(output_);
		error = lastError ? lastError : "OBS H.264 output failed to start";
		Stop();
		return false;
	}
	return true;
}

void H264UdpOutput::Stop()
{
	if (output_)
	{
		if (obs_output_active(output_))
			obs_output_stop(output_);
		obs_output_release(output_);
		output_ = nullptr;
	}
	if (encoder_)
	{
		obs_encoder_release(encoder_);
		encoder_ = nullptr;
	}
}

bool H264UdpOutput::IsRunning() const
{
	return output_ && obs_output_active(output_);
}

std::string H264UdpOutput::GetStatusText() const
{
	if (!output_)
		return "Idle";
	std::lock_guard<std::mutex> registryLock(g_output_data_mutex);
	const auto outputData = g_output_data.find(output_);
	if (outputData == g_output_data.end())
		return "H.264 output initializing";
	auto *data = outputData->second;
	std::lock_guard<std::mutex> lock(data->mutex);
	const auto now = std::chrono::steady_clock::now();
	const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
														 now - data->statusWindowStart)
														 .count();
	if (elapsedMs >= 1000)
	{
		const double encodeFps = data->encodedFrames * 1000.0 / elapsedMs;
		const double sendFps = data->sentFrames * 1000.0 / elapsedMs;
		const double averageSendMs = data->sentFrames ? data->sendTimeMs / data->sentFrames : 0.0;
		const double sendMbps = (data->bytesSentWindow * 8.0) / elapsedMs / 1000.0;
		char status[224];
		std::snprintf(status, sizeof(status), "Capture %.1f fps | H.264 Encode %.1f fps | UDP %.1f fps, %.1f ms, %.1f Mbps | Rx %.1f fps, %u ms, %u drops | bitrate %d kbps | errors %llu",
									obs_get_active_fps(), encodeFps, sendFps, averageSendMs, sendMbps,
									static_cast<double>(data->receiverDecodedFps.load()),
									static_cast<unsigned int>(data->receiverDecodeTimeMs.load()),
									static_cast<unsigned int>(data->receiverDroppedFrames.load()),
									data->bitrateKbps.load(),
									static_cast<unsigned long long>(data->errors));
		data->encodedFrames = 0;
		data->sentFrames = 0;
		data->sendTimeMs = 0.0;
		data->bytesSentWindow = 0;
		data->errors = 0;
		data->statusWindowStart = now;
		return data->lastError.empty() ? std::string(status) : std::string(status) + " | " + data->lastError;
	}
	return data->lastError.empty() ? "H.264 stream active" : "H.264 stream error: " + data->lastError;
}