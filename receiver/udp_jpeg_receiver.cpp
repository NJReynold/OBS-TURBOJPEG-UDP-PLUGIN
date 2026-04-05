#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <turbojpeg.h>

#include "../src/udp_stream_protocol.hpp"

using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT WM_APP_STATUS = WM_APP + 1;
constexpr UINT WM_APP_FRAME = WM_APP + 2;

const char *kVertexShaderSrc = R"(
struct VSOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID)
{
    float2 pos[3] = {
        float2(-1.0, -1.0),
        float2(-1.0,  3.0),
        float2( 3.0, -1.0)
    };
    float2 uv[3] = {
        float2(0.0, 1.0),
        float2(0.0, -1.0),
        float2(2.0, 1.0)
    };

    VSOut output;
    output.position = float4(pos[id], 0.0, 1.0);
    output.uv = uv[id];
    return output;
}
)";

const char *kPixelShaderSrc = R"(
Texture2D texY : register(t0);
Texture2D texU : register(t1);
Texture2D texV : register(t2);
SamplerState samp0 : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float y = texY.Sample(samp0, uv).r;
    float u = texU.Sample(samp0, uv).r - 0.5;
    float v = texV.Sample(samp0, uv).r - 0.5;

    float r = y + 1.4020 * v;
    float g = y - 0.344136 * u - 0.714136 * v;
    float b = y + 1.7720 * u;
    return float4(saturate(r), saturate(g), saturate(b), 1.0);
}
)";

struct PartialSlice {
	uint16_t slice_index = 0;
	uint16_t slice_y = 0;
	uint16_t slice_height = 0;
	uint32_t jpeg_size = 0;
	uint16_t packet_count = 0;
	uint16_t received_count = 0;
	std::vector<uint8_t> jpeg;
	std::vector<uint8_t> received;
};

struct FrameAssembly {
	uint32_t frame_id = 0;
	uint16_t width = 0;
	uint16_t height = 0;
	uint16_t slice_count = 1;
	std::vector<PartialSlice> partial_slices;
	std::vector<uint8_t> completed_slices;
};

struct CompletedSlice {
	uint16_t slice_index = 0;
	uint16_t slice_y = 0;
	uint16_t slice_height = 0;
	std::vector<uint8_t> jpeg;
};

struct CompletedFrame {
	uint32_t frame_id = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<CompletedSlice> slices;
};

struct DecodedFrame {
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<uint8_t> i420;
};
}

class ReceiverApp {
public:
	bool Init(HINSTANCE instance);
	int Run();

private:
	static constexpr size_t kTurboSliceWorkers = 2;

	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

	void StartListening();
	void StopListening();
	void ReceiveLoop(uint16_t port);
	void DecodeLoop();
	void EnsureTurboSliceWorkers();
	void StopTurboSliceWorkers();
	void SliceDecodeWorkerMain(size_t slice_index);

	bool EnsureDevice();
	bool EnsureSwapChain();
	bool EnsureShaders();
	bool EnsureFrameTextures(uint32_t width, uint32_t height);
	void ReleaseRenderTarget();
	void ResizeSwapChain();
	void Render();
	void PresentStatus();
	void PresentFrame();
	RECT GetRenderRect() const;
	void UpdateRenderWindowTitleLocked() const;

	HINSTANCE instance_ = nullptr;
	HWND launcher_window_ = nullptr;
	HWND render_window_ = nullptr;
	HWND port_edit_ = nullptr;
	HWND button_ = nullptr;

	std::atomic<bool> listening_{false};
	std::thread recv_thread_;
	std::thread decode_thread_;
	std::vector<std::thread> slice_decode_threads_;
	SOCKET socket_ = INVALID_SOCKET;

	std::mutex frame_mutex_;
	std::unordered_map<uint32_t, FrameAssembly> partial_frames_;
	DecodedFrame pending_frame_;
	DecodedFrame displayed_frame_;
	DecodedFrame decode_frame_;
	uint32_t latest_frame_id_seen_ = 0;
	uint32_t latest_frame_id_completed_ = 0;
	std::mutex completed_mutex_;
	std::condition_variable completed_cv_;
	std::deque<CompletedFrame> completed_frames_;
	bool stop_decode_ = false;
	std::mutex slice_decode_mutex_;
	std::condition_variable slice_decode_ready_;
	std::condition_variable slice_decode_done_;
	bool stop_slice_decode_workers_ = false;
	bool slice_decode_active_ = false;
	uint64_t slice_decode_generation_ = 0;
	size_t slice_decode_completed_ = 0;
	bool slice_decode_failed_ = false;
	const CompletedFrame *slice_decode_frame_ = nullptr;
	DecodedFrame *slice_decode_target_ = nullptr;

	std::mutex status_mutex_;
	std::chrono::steady_clock::time_point receive_fps_window_start_{};
	std::chrono::steady_clock::time_point decode_fps_window_start_{};
	std::chrono::steady_clock::time_point status_update_clock_{};
	uint32_t receive_frames_this_second_ = 0;
	uint32_t decode_frames_this_second_ = 0;
	double receive_fps_ = 0.0;
	double decode_fps_ = 0.0;
	std::atomic<bool> status_message_pending_{false};
	std::atomic<bool> frame_message_pending_{false};

	ComPtr<ID3D11Device> device_;
	ComPtr<ID3D11DeviceContext> context_;
	ComPtr<IDXGISwapChain> swap_chain_;
	ComPtr<ID3D11RenderTargetView> rtv_;
	ComPtr<ID3D11VertexShader> vertex_shader_;
	ComPtr<ID3D11PixelShader> pixel_shader_;
	ComPtr<ID3D11SamplerState> sampler_;
	ComPtr<ID3D11Texture2D> tex_y_;
	ComPtr<ID3D11Texture2D> tex_u_;
	ComPtr<ID3D11Texture2D> tex_v_;
	ComPtr<ID3D11ShaderResourceView> srv_y_;
	ComPtr<ID3D11ShaderResourceView> srv_u_;
	ComPtr<ID3D11ShaderResourceView> srv_v_;
	uint32_t texture_width_ = 0;
	uint32_t texture_height_ = 0;
};

bool ReceiverApp::Init(HINSTANCE instance)
{
	instance_ = instance;
	WSADATA data = {};
	if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
		return false;

	WNDCLASSA wc = {};
	wc.lpfnWndProc = WndProc;
	wc.hInstance = instance_;
	wc.lpszClassName = "UdpJpegReceiverWindow";
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
	RegisterClassA(&wc);

	launcher_window_ =
		CreateWindowExA(0, wc.lpszClassName, "Receiver",
			       WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
			       CW_USEDEFAULT, CW_USEDEFAULT, 340, 120, nullptr, nullptr,
			       instance_, this);
	if (!launcher_window_)
		return false;

	CreateWindowA("STATIC", "Port:", WS_CHILD | WS_VISIBLE, 16, 16, 40, 24, launcher_window_, nullptr,
		      instance_, nullptr);
	port_edit_ = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "5000",
				     WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 60, 12, 120, 26,
				     launcher_window_, nullptr, instance_, nullptr);
	button_ = CreateWindowA("BUTTON", "Start", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 200, 12,
				100, 26, launcher_window_, reinterpret_cast<HMENU>(1), instance_, nullptr);
	return port_edit_ && button_;
}

int ReceiverApp::Run()
{
	ShowWindow(launcher_window_, SW_SHOW);
	UpdateWindow(launcher_window_);

	MSG msg = {};
	while (GetMessage(&msg, nullptr, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	StopListening();
	WSACleanup();
	return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK ReceiverApp::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	ReceiverApp *app = nullptr;
	if (msg == WM_NCCREATE) {
		auto *create = reinterpret_cast<CREATESTRUCT *>(lparam);
		app = static_cast<ReceiverApp *>(create->lpCreateParams);
		SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
	} else {
		app = reinterpret_cast<ReceiverApp *>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
	}

	return app ? app->HandleMessage(hwnd, msg, wparam, lparam)
		   : DefWindowProc(hwnd, msg, wparam, lparam);
}

LRESULT ReceiverApp::HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_COMMAND:
		if (LOWORD(wparam) == 1) {
			if (listening_.load())
				StopListening();
			else
				StartListening();
			return 0;
		}
		break;
	case WM_CLOSE:
		if (hwnd == render_window_ && listening_.load()) {
			StopListening();
			return 0;
		}
		break;
	case WM_SIZE:
		if (hwnd == render_window_ && device_)
			ResizeSwapChain();
		return 0;
	case WM_PAINT: {
		PAINTSTRUCT ps = {};
		BeginPaint(hwnd, &ps);
		if (hwnd == render_window_)
			Render();
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_APP_STATUS:
		PresentStatus();
		return 0;
	case WM_APP_FRAME:
		PresentFrame();
		return 0;
	case WM_DESTROY:
		if (hwnd == launcher_window_) {
			StopListening();
			if (render_window_)
				DestroyWindow(render_window_);
			PostQuitMessage(0);
		} else if (hwnd == render_window_) {
			render_window_ = nullptr;
		}
		return 0;
	}

	return DefWindowProc(hwnd, msg, wparam, lparam);
}

void ReceiverApp::StartListening()
{
	char port_text[16] = {};
	GetWindowTextA(port_edit_, port_text, sizeof(port_text));
	const uint16_t port = static_cast<uint16_t>(strtoul(port_text, nullptr, 10));
	if (!port)
		return;

	if (!render_window_) {
		render_window_ =
			CreateWindowExA(0, "UdpJpegReceiverWindow", "Receiver",
				       WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1100, 800,
				       nullptr, nullptr, instance_, this);
		if (!render_window_)
			return;
	}

	listening_.store(true);
	SetWindowTextA(button_, "Stop");
	{
		std::lock_guard<std::mutex> lock(status_mutex_);
		receive_frames_this_second_ = 0;
		decode_frames_this_second_ = 0;
		receive_fps_ = 0.0;
		decode_fps_ = 0.0;
		receive_fps_window_start_ = std::chrono::steady_clock::now();
		decode_fps_window_start_ = receive_fps_window_start_;
		status_update_clock_ = receive_fps_window_start_;
	}
	status_message_pending_.store(false);
	frame_message_pending_.store(false);
	PresentStatus();
	ShowWindow(launcher_window_, SW_HIDE);
	ShowWindow(render_window_, SW_SHOW);
	UpdateWindow(render_window_);
	{
		std::lock_guard<std::mutex> lock(completed_mutex_);
		stop_decode_ = false;
		completed_frames_.clear();
	}
	{
		std::lock_guard<std::mutex> lock(slice_decode_mutex_);
		stop_slice_decode_workers_ = false;
		slice_decode_active_ = false;
		slice_decode_generation_ = 0;
		slice_decode_completed_ = 0;
		slice_decode_failed_ = false;
		slice_decode_frame_ = nullptr;
		slice_decode_target_ = nullptr;
	}
	{
		std::lock_guard<std::mutex> lock(frame_mutex_);
		partial_frames_.clear();
		latest_frame_id_seen_ = 0;
		latest_frame_id_completed_ = 0;
		pending_frame_ = {};
		displayed_frame_ = {};
		decode_frame_ = {};
	}
	recv_thread_ = std::thread(&ReceiverApp::ReceiveLoop, this, port);
	decode_thread_ = std::thread(&ReceiverApp::DecodeLoop, this);
}

void ReceiverApp::StopListening()
{
	listening_.store(false);
	if (socket_ != INVALID_SOCKET) {
		closesocket(socket_);
		socket_ = INVALID_SOCKET;
	}

	if (recv_thread_.joinable())
		recv_thread_.join();
	{
		std::lock_guard<std::mutex> lock(completed_mutex_);
		stop_decode_ = true;
	}
	completed_cv_.notify_all();
	if (decode_thread_.joinable())
		decode_thread_.join();
	StopTurboSliceWorkers();

	if (button_)
		SetWindowTextA(button_, "Start");
	{
		std::lock_guard<std::mutex> lock(status_mutex_);
		receive_fps_ = 0.0;
		decode_fps_ = 0.0;
	}
	if (render_window_) {
		ShowWindow(render_window_, SW_HIDE);
		device_.Reset();
		context_.Reset();
		swap_chain_.Reset();
		rtv_.Reset();
		vertex_shader_.Reset();
		pixel_shader_.Reset();
		sampler_.Reset();
		tex_y_.Reset();
		tex_u_.Reset();
		tex_v_.Reset();
		srv_y_.Reset();
		srv_u_.Reset();
		srv_v_.Reset();
		texture_width_ = 0;
		texture_height_ = 0;
	}
	status_message_pending_.store(false);
	frame_message_pending_.store(false);
	if (launcher_window_) {
		ShowWindow(launcher_window_, SW_SHOW);
		SetForegroundWindow(launcher_window_);
	}
	PresentStatus();
}

bool ReceiverApp::EnsureDevice()
{
	if (device_)
		return true;

	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
	D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
					       &level, 1, D3D11_SDK_VERSION, &device_, nullptr,
					       &context_));
}

bool ReceiverApp::EnsureSwapChain()
{
	if (swap_chain_)
		return true;
	if (!EnsureDevice())
		return false;

	ComPtr<IDXGIDevice> dxgi_device;
	ComPtr<IDXGIAdapter> adapter;
	ComPtr<IDXGIFactory> factory;
	if (FAILED(device_.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) ||
	    FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
		return false;

	RECT rc = {};
	GetClientRect(render_window_, &rc);

	DXGI_SWAP_CHAIN_DESC desc = {};
	desc.BufferDesc.Width = rc.right - rc.left;
	desc.BufferDesc.Height = rc.bottom - rc.top;
	desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = 2;
	desc.OutputWindow = render_window_;
	desc.Windowed = TRUE;
	desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	if (FAILED(factory->CreateSwapChain(device_.Get(), &desc, &swap_chain_)))
		return false;

	ResizeSwapChain();
	return EnsureShaders();
}

bool ReceiverApp::EnsureShaders()
{
	if (vertex_shader_ && pixel_shader_)
		return true;

	ComPtr<ID3DBlob> vs_blob;
	ComPtr<ID3DBlob> ps_blob;
	ComPtr<ID3DBlob> error_blob;
	if (FAILED(D3DCompile(kVertexShaderSrc, strlen(kVertexShaderSrc), nullptr, nullptr, nullptr,
			      "main", "vs_4_0", 0, 0, &vs_blob, &error_blob)))
		return false;
	if (FAILED(D3DCompile(kPixelShaderSrc, strlen(kPixelShaderSrc), nullptr, nullptr, nullptr,
			      "main", "ps_4_0", 0, 0, &ps_blob, &error_blob)))
		return false;

	if (FAILED(device_->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
					       nullptr, &vertex_shader_)))
		return false;
	if (FAILED(device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
					      nullptr, &pixel_shader_)))
		return false;

	D3D11_SAMPLER_DESC samp = {};
	samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	return SUCCEEDED(device_->CreateSamplerState(&samp, &sampler_));
}

bool ReceiverApp::EnsureFrameTextures(uint32_t width, uint32_t height)
{
	if (tex_y_ && width == texture_width_ && height == texture_height_)
		return true;

	texture_width_ = width;
	texture_height_ = height;
	tex_y_.Reset();
	tex_u_.Reset();
	tex_v_.Reset();
	srv_y_.Reset();
	srv_u_.Reset();
	srv_v_.Reset();

	D3D11_TEXTURE2D_DESC y_desc = {};
	y_desc.Width = width;
	y_desc.Height = height;
	y_desc.MipLevels = 1;
	y_desc.ArraySize = 1;
	y_desc.Format = DXGI_FORMAT_R8_UNORM;
	y_desc.SampleDesc.Count = 1;
	y_desc.Usage = D3D11_USAGE_DEFAULT;
	y_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	D3D11_TEXTURE2D_DESC uv_desc = y_desc;
	uv_desc.Width = width / 2;
	uv_desc.Height = height / 2;
	uv_desc.Format = DXGI_FORMAT_R8_UNORM;

	if (FAILED(device_->CreateTexture2D(&y_desc, nullptr, &tex_y_)) ||
	    FAILED(device_->CreateTexture2D(&uv_desc, nullptr, &tex_u_)) ||
	    FAILED(device_->CreateTexture2D(&uv_desc, nullptr, &tex_v_)))
		return false;

	D3D11_SHADER_RESOURCE_VIEW_DESC y_srv = {};
	y_srv.Format = y_desc.Format;
	y_srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	y_srv.Texture2D.MipLevels = 1;

	D3D11_SHADER_RESOURCE_VIEW_DESC uv_srv = y_srv;
	uv_srv.Format = uv_desc.Format;

	return SUCCEEDED(device_->CreateShaderResourceView(tex_y_.Get(), &y_srv, &srv_y_)) &&
	       SUCCEEDED(device_->CreateShaderResourceView(tex_u_.Get(), &uv_srv, &srv_u_)) &&
	       SUCCEEDED(device_->CreateShaderResourceView(tex_v_.Get(), &uv_srv, &srv_v_));
}

void ReceiverApp::ReleaseRenderTarget()
{
	rtv_.Reset();
}

void ReceiverApp::ResizeSwapChain()
{
	if (!swap_chain_)
		return;

	context_->OMSetRenderTargets(0, nullptr, nullptr);
	ReleaseRenderTarget();

	RECT rc = {};
	GetClientRect(render_window_, &rc);
	const UINT width = rc.right - rc.left;
	const UINT height = rc.bottom - rc.top;
	if (!width || !height)
		return;

	swap_chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
	ComPtr<ID3D11Texture2D> back_buffer;
	if (SUCCEEDED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
		device_->CreateRenderTargetView(back_buffer.Get(), nullptr, &rtv_);
}

void ReceiverApp::Render()
{
	if (!EnsureSwapChain() || !rtv_)
		return;

	const float clear[4] = {0.08f, 0.08f, 0.08f, 1.0f};
	context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
	context_->ClearRenderTargetView(rtv_.Get(), clear);

	if (srv_y_ && srv_u_ && srv_v_) {
		RECT client = {};
		GetClientRect(render_window_, &client);
		D3D11_VIEWPORT vp = {};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = static_cast<float>(std::max(1L, client.right));
		vp.Height = static_cast<float>(std::max(1L, client.bottom));
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		context_->RSSetViewports(1, &vp);
		context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
		context_->PSSetShader(pixel_shader_.Get(), nullptr, 0);
		ID3D11ShaderResourceView *srvs[3] = {srv_y_.Get(), srv_u_.Get(), srv_v_.Get()};
		context_->PSSetShaderResources(0, 3, srvs);
		context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
		context_->Draw(3, 0);
		ID3D11ShaderResourceView *null_srvs[3] = {nullptr, nullptr, nullptr};
		context_->PSSetShaderResources(0, 3, null_srvs);
	}

	swap_chain_->Present(0, 0);
}

void ReceiverApp::PresentStatus()
{
	status_message_pending_.store(false);
	std::lock_guard<std::mutex> lock(status_mutex_);
	UpdateRenderWindowTitleLocked();
	if (launcher_window_)
		SetWindowTextA(launcher_window_, "Receiver");
}

void ReceiverApp::PresentFrame()
{
	frame_message_pending_.store(false);
	{
		std::lock_guard<std::mutex> lock(frame_mutex_);
		if (!pending_frame_.width || !pending_frame_.height || pending_frame_.i420.empty())
			return;
		std::swap(displayed_frame_, pending_frame_);
	}

	if (!EnsureSwapChain() || !EnsureFrameTextures(displayed_frame_.width, displayed_frame_.height))
		return;

	const uint8_t *y_plane = displayed_frame_.i420.data();
	const uint8_t *u_plane =
		y_plane + static_cast<size_t>(displayed_frame_.width) * displayed_frame_.height;
	const uint8_t *v_plane =
		u_plane + (static_cast<size_t>(displayed_frame_.width) * displayed_frame_.height) / 4;

	context_->UpdateSubresource(tex_y_.Get(), 0, nullptr, y_plane, displayed_frame_.width, 0);
	context_->UpdateSubresource(tex_u_.Get(), 0, nullptr, u_plane, displayed_frame_.width / 2, 0);
	context_->UpdateSubresource(tex_v_.Get(), 0, nullptr, v_plane, displayed_frame_.width / 2, 0);
	const RECT render_rect = GetRenderRect();
	InvalidateRect(render_window_, &render_rect, FALSE);
}

RECT ReceiverApp::GetRenderRect() const
{
	RECT client = {};
	GetClientRect(render_window_, &client);
	RECT render_rect = {0, 0, client.right, client.bottom};
	return render_rect;
}

void ReceiverApp::UpdateRenderWindowTitleLocked() const
{
	if (!render_window_)
		return;

	std::string title = "Receiver";
	if (listening_.load()) {
		title += " - Receive " + std::to_string(receive_fps_) + " fps | Decode " +
			 std::to_string(decode_fps_) + " fps";
	}
	SetWindowTextA(render_window_, title.c_str());
}

void ReceiverApp::ReceiveLoop(uint16_t port)
{
	socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (socket_ == INVALID_SOCKET) {
		MessageBoxA(launcher_window_, "Failed to create UDP socket.", "Receiver", MB_OK | MB_ICONERROR);
		if (!status_message_pending_.exchange(true))
			PostMessage(launcher_window_, WM_APP_STATUS, 0, 0);
		return;
	}

	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(port);
	if (bind(socket_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR) {
		MessageBoxA(launcher_window_, "Failed to bind UDP socket to the requested port.", "Receiver",
			    MB_OK | MB_ICONERROR);
		if (!status_message_pending_.exchange(true))
			PostMessage(launcher_window_, WM_APP_STATUS, 0, 0);
		return;
	}

	int recv_buffer = 16 * 1024 * 1024;
	setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&recv_buffer),
		   sizeof(recv_buffer));

	std::vector<uint8_t> packet(1600);

	while (listening_.load()) {
		const int bytes = recv(socket_, reinterpret_cast<char *>(packet.data()),
				       static_cast<int>(packet.size()), 0);
		if (bytes == SOCKET_ERROR) {
			if (listening_.load() && !status_message_pending_.exchange(true))
				PostMessage(launcher_window_, WM_APP_STATUS, 0, 0);
			break;
		}
		if (bytes < static_cast<int>(offsetof(UdpJpegDataPacketHeader, frame_id)))
			continue;
		const uint32_t magic = *reinterpret_cast<const uint32_t *>(packet.data());
		const uint16_t version =
			*reinterpret_cast<const uint16_t *>(packet.data() + sizeof(uint32_t));
		const uint16_t header_size = *reinterpret_cast<const uint16_t *>(
			packet.data() + sizeof(uint32_t) + sizeof(uint16_t));
		const uint8_t packet_type = *(packet.data() + sizeof(uint32_t) + sizeof(uint16_t) +
					 sizeof(uint16_t));

		if (magic != UDPJPEG_MAGIC || version != UDPJPEG_VERSION)
			continue;
		if (header_size > static_cast<uint16_t>(bytes))
			continue;

		if (packet_type == UDPJPEG_PACKET_TYPE_META) {
			if (bytes < static_cast<int>(sizeof(UdpJpegMetaPacketHeader)))
				continue;

			UdpJpegMetaPacketHeader meta = {};
			memcpy(&meta, packet.data(), sizeof(meta));
			if (meta.header_size != sizeof(UdpJpegMetaPacketHeader))
				continue;
			if (meta.slice_count == 0 || meta.slice_count > UDPJPEG_MAX_SLICES)
				continue;

			std::lock_guard<std::mutex> lock(frame_mutex_);
			latest_frame_id_seen_ = std::max(latest_frame_id_seen_, meta.frame_id);

			for (auto it = partial_frames_.begin(); it != partial_frames_.end();) {
				if (it->first < latest_frame_id_seen_) {
					it = partial_frames_.erase(it);
				} else {
					++it;
				}
			}

			FrameAssembly assembly = {};
			assembly.frame_id = meta.frame_id;
			assembly.width = meta.width;
			assembly.height = meta.height;
			assembly.slice_count = meta.slice_count;
			assembly.partial_slices.resize(meta.slice_count);
			assembly.completed_slices.assign(meta.slice_count, 0);
			for (uint16_t i = 0; i < meta.slice_count; ++i) {
				auto &partial = assembly.partial_slices[i];
				partial.slice_index = i;
				partial.slice_y = meta.slice_y[i];
				partial.slice_height =
					meta.slice_height[i] ? meta.slice_height[i] : meta.height;
				partial.jpeg_size = meta.slice_jpeg_size[i];
				partial.packet_count = meta.slice_packet_count[i];
				partial.received_count = 0;
				partial.jpeg.resize(partial.jpeg_size);
				partial.received.assign(partial.packet_count, 0);
			}

			partial_frames_[meta.frame_id] = std::move(assembly);
			continue;
		}

		if (packet_type != UDPJPEG_PACKET_TYPE_DATA ||
		    bytes < static_cast<int>(sizeof(UdpJpegDataPacketHeader)))
			continue;

		UdpJpegDataPacketHeader header = {};
		memcpy(&header, packet.data(), sizeof(header));
		if (header.header_size != sizeof(UdpJpegDataPacketHeader))
			continue;

		const size_t payload_size = static_cast<size_t>(bytes) - sizeof(header);
		const size_t payload_offset =
			static_cast<size_t>(header.packet_index) * UDPJPEG_MAX_PAYLOAD;

		bool frame_ready = false;
		CompletedFrame complete;
		{
			std::lock_guard<std::mutex> lock(frame_mutex_);
			auto assembly_it = partial_frames_.find(header.frame_id);
			if (assembly_it == partial_frames_.end())
				continue;
			auto &assembly = assembly_it->second;
			if (header.slice_index >= assembly.partial_slices.size())
				continue;

			auto &partial = assembly.partial_slices[header.slice_index];
			if (payload_offset + payload_size > partial.jpeg.size() ||
			    header.packet_index >= partial.received.size())
				continue;

			memcpy(partial.jpeg.data() + payload_offset,
			       packet.data() + sizeof(header), payload_size);
			if (!partial.received[header.packet_index]) {
				partial.received[header.packet_index] = 1;
				partial.received_count++;
			}

			if (partial.received_count == partial.packet_count) {
				assembly.completed_slices[header.slice_index] = 1;

				bool all_slices_complete = true;
				for (uint8_t complete_slice : assembly.completed_slices) {
					if (!complete_slice) {
						all_slices_complete = false;
						break;
					}
				}

				if (all_slices_complete) {
					latest_frame_id_completed_ =
						std::max(latest_frame_id_completed_, header.frame_id);
					complete.width = assembly.width;
					complete.height = assembly.height;
					complete.frame_id = assembly.frame_id;
					complete.slices.reserve(assembly.partial_slices.size());
					for (auto &slice : assembly.partial_slices) {
						CompletedSlice out_slice = {};
						out_slice.slice_index = slice.slice_index;
						out_slice.slice_y = slice.slice_y;
						out_slice.slice_height = slice.slice_height;
						out_slice.jpeg = std::move(slice.jpeg);
						complete.slices.push_back(std::move(out_slice));
					}
					partial_frames_.erase(assembly_it);
					for (auto it = partial_frames_.begin(); it != partial_frames_.end();) {
						if (it->first < latest_frame_id_completed_) {
							it = partial_frames_.erase(it);
						} else {
							++it;
						}
					}
					frame_ready = true;
				}
			}
		}

		if (!frame_ready)
			continue;

		{
			std::lock_guard<std::mutex> lock(status_mutex_);
			receive_frames_this_second_++;
			const auto now = std::chrono::steady_clock::now();
			const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
				now - receive_fps_window_start_)
				.count();
			if (elapsed_ms >= 1000) {
				receive_fps_ = (receive_frames_this_second_ * 1000.0) / (double)elapsed_ms;
				receive_frames_this_second_ = 0;
				receive_fps_window_start_ = now;
			}
		}
		const auto now = std::chrono::steady_clock::now();
		if (now - status_update_clock_ >= std::chrono::milliseconds(250)) {
			status_update_clock_ = now;
			if (!status_message_pending_.exchange(true))
				PostMessage(launcher_window_, WM_APP_STATUS, 0, 0);
		}

		{
			std::lock_guard<std::mutex> lock(completed_mutex_);
			completed_frames_.clear();
			completed_frames_.push_back(std::move(complete));
		}
		completed_cv_.notify_one();
	}
}

void ReceiverApp::DecodeLoop()
{
	tjhandle decompressor = tjInitDecompress();
	if (!decompressor)
		return;

	while (true) {
		CompletedFrame complete;
		{
			std::unique_lock<std::mutex> lock(completed_mutex_);
			completed_cv_.wait(lock, [this] { return stop_decode_ || !completed_frames_.empty(); });
			if (stop_decode_ && completed_frames_.empty())
				break;
			complete = std::move(completed_frames_.back());
			completed_frames_.clear();
		}

		decode_frame_.width = complete.width;
		decode_frame_.height = complete.height;
		const size_t frame_size =
			static_cast<size_t>(decode_frame_.width) * decode_frame_.height * 3 / 2;
		if (decode_frame_.i420.size() != frame_size)
			decode_frame_.i420.resize(frame_size);
		memset(decode_frame_.i420.data(), 0, decode_frame_.i420.size());
		bool decode_failed = false;
		if (complete.slices.size() > 1) {
			EnsureTurboSliceWorkers();
			{
				std::lock_guard<std::mutex> lock(slice_decode_mutex_);
				slice_decode_frame_ = &complete;
				slice_decode_target_ = &decode_frame_;
				slice_decode_active_ = true;
				slice_decode_failed_ = false;
				slice_decode_completed_ = 0;
				++slice_decode_generation_;
			}
			slice_decode_ready_.notify_all();

			{
				std::unique_lock<std::mutex> lock(slice_decode_mutex_);
				slice_decode_done_.wait(lock, [this, &complete] {
					return stop_slice_decode_workers_ || slice_decode_failed_ ||
					       slice_decode_completed_ >= complete.slices.size();
				});
				decode_failed = slice_decode_failed_;
				slice_decode_active_ = false;
				slice_decode_frame_ = nullptr;
				slice_decode_target_ = nullptr;
			}
		} else {
			for (const auto &slice : complete.slices) {
				unsigned char *planes[3] = {
					decode_frame_.i420.data() +
						static_cast<size_t>(slice.slice_y) * decode_frame_.width,
					decode_frame_.i420.data() +
						static_cast<size_t>(decode_frame_.width) * decode_frame_.height +
						static_cast<size_t>(slice.slice_y / 2) * (decode_frame_.width / 2),
					decode_frame_.i420.data() +
						static_cast<size_t>(decode_frame_.width) * decode_frame_.height +
						(static_cast<size_t>(decode_frame_.width) * decode_frame_.height) / 4 +
						static_cast<size_t>(slice.slice_y / 2) * (decode_frame_.width / 2),
				};
				int strides[3] = {
					static_cast<int>(decode_frame_.width),
					static_cast<int>(decode_frame_.width / 2),
					static_cast<int>(decode_frame_.width / 2),
				};

				if (tjDecompressToYUVPlanes(
					    decompressor, slice.jpeg.data(),
					    static_cast<unsigned long>(slice.jpeg.size()), planes,
					    static_cast<int>(decode_frame_.width), strides,
					    static_cast<int>(slice.slice_height), TJFLAG_FASTDCT) != 0) {
					decode_failed = true;
					break;
				}
			}
		}

		if (decode_failed) {
			continue;
		}

		{
			std::lock_guard<std::mutex> lock(frame_mutex_);
			std::swap(pending_frame_, decode_frame_);
		}

		{
			std::lock_guard<std::mutex> lock(status_mutex_);
			const auto now = std::chrono::steady_clock::now();
			decode_frames_this_second_++;
			const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
				now - decode_fps_window_start_)
				.count();
			if (elapsed_ms >= 1000) {
				decode_fps_ = (decode_frames_this_second_ * 1000.0) / (double)elapsed_ms;
				decode_frames_this_second_ = 0;
				decode_fps_window_start_ = now;
			}
		}

		if (!frame_message_pending_.exchange(true))
			PostMessage(launcher_window_, WM_APP_FRAME, 0, 0);
		const auto now = std::chrono::steady_clock::now();
		if (now - status_update_clock_ >= std::chrono::milliseconds(250)) {
			status_update_clock_ = now;
			if (!status_message_pending_.exchange(true))
				PostMessage(launcher_window_, WM_APP_STATUS, 0, 0);
		}
	}

	tjDestroy(decompressor);
}

void ReceiverApp::EnsureTurboSliceWorkers()
{
	if (!slice_decode_threads_.empty())
		return;

	for (size_t i = 0; i < kTurboSliceWorkers; ++i)
		slice_decode_threads_.emplace_back(&ReceiverApp::SliceDecodeWorkerMain, this, i);
}

void ReceiverApp::StopTurboSliceWorkers()
{
	if (slice_decode_threads_.empty())
		return;

	{
		std::lock_guard<std::mutex> lock(slice_decode_mutex_);
		stop_slice_decode_workers_ = true;
		slice_decode_active_ = false;
	}
	slice_decode_ready_.notify_all();
	slice_decode_done_.notify_all();

	for (auto &thread : slice_decode_threads_) {
		if (thread.joinable())
			thread.join();
	}
	slice_decode_threads_.clear();
}

void ReceiverApp::SliceDecodeWorkerMain(size_t slice_index)
{
	tjhandle decompressor = tjInitDecompress();
	if (!decompressor)
		return;

	uint64_t seen_generation = 0;
	while (true) {
		const CompletedFrame *frame = nullptr;
		DecodedFrame *target = nullptr;
		{
			std::unique_lock<std::mutex> lock(slice_decode_mutex_);
			slice_decode_ready_.wait(lock, [this, seen_generation] {
				return stop_slice_decode_workers_ ||
				       (slice_decode_active_ &&
					slice_decode_generation_ != seen_generation);
			});
			if (stop_slice_decode_workers_)
				break;
			seen_generation = slice_decode_generation_;
			frame = slice_decode_frame_;
			target = slice_decode_target_;
		}

		bool decode_failed = false;
		if (!frame || !target || slice_index >= frame->slices.size()) {
			decode_failed = true;
		} else {
			const auto &slice = frame->slices[slice_index];
			unsigned char *planes[3] = {
				target->i420.data() +
					static_cast<size_t>(slice.slice_y) * target->width,
				target->i420.data() +
					static_cast<size_t>(target->width) * target->height +
					static_cast<size_t>(slice.slice_y / 2) * (target->width / 2),
				target->i420.data() +
					static_cast<size_t>(target->width) * target->height +
					(static_cast<size_t>(target->width) * target->height) / 4 +
					static_cast<size_t>(slice.slice_y / 2) * (target->width / 2),
			};
			int strides[3] = {
				static_cast<int>(target->width),
				static_cast<int>(target->width / 2),
				static_cast<int>(target->width / 2),
			};

			if (tjDecompressToYUVPlanes(
				    decompressor, slice.jpeg.data(),
				    static_cast<unsigned long>(slice.jpeg.size()), planes,
				    static_cast<int>(target->width), strides,
				    static_cast<int>(slice.slice_height), TJFLAG_FASTDCT) != 0) {
				decode_failed = true;
			}
		}

		std::lock_guard<std::mutex> lock(slice_decode_mutex_);
		if (stop_slice_decode_workers_ || seen_generation != slice_decode_generation_)
			continue;

		if (decode_failed) {
			slice_decode_failed_ = true;
			slice_decode_done_.notify_one();
			continue;
		}

		++slice_decode_completed_;
		if (slice_decode_completed_ >= frame->slices.size())
			slice_decode_done_.notify_one();
	}

	tjDestroy(decompressor);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int)
{
	ReceiverApp app;
	if (!app.Init(instance))
		return 1;
	return app.Run();
}
