// main.cpp - Native C++17 Xbox Remote Play player (mfgsm-xbox.exe).
// Replaces Microsoft Edge with direct libdatachannel WebRTC + FFmpeg D3D11VA hardware H.264
// decode + D3D11 Video Processor swap chain (ALLOW_TEARING) + libopus/WASAPI low-latency audio
// + native pad.cpp 250 Hz controller & rumble.
//
// Commands:
//   mfgsm-xbox.exe self-test
//   mfgsm-xbox.exe stream <width> <height> <kbps> [name]
//
// Stdin commands (stream mode):
//   status <text>
//   start <width> <height> <kbps>
//   answer <b64_sdp>
//   remote_ice <b64_json_array>
//   front
//   quit
//
// Stdout events (stream mode):
//   @hwnd <uint64>
//   @offer <b64_sdp>
//   @cand <b64_json_obj>
//   @ice_done
//   @ice_state <state>
//   @pc_state <state>
//   @ice_failed
//   @dc_closed
//   @window <uint64>
//   @connected
//   @menu
//   @fps <decoded> <shown>
//   @stats <summary>
//   @error <reason>
//   @log <msg>
//   @ended

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>
#include <opus.h>
#include <rtc/rtc.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <chiaki/controller.h>
}

#include "pad.h"
#include "xbox_protocol.h"

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

static std::mutex g_say_lock;

void Say(const char *format, ...)
{
	std::lock_guard<std::mutex> hold(g_say_lock);
	va_list args;
	va_start(args, format);
	std::vprintf(format, args);
	va_end(args);
	std::putchar('\n');
	std::fflush(stdout);
}

namespace {

template <class T> void Release(T *&p) { if (p) { p->Release(); p = nullptr; } }

const auto kProcessStart = std::chrono::steady_clock::now();

long long NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

double PerfNowMs()
{
	return std::chrono::duration<double, std::milli>(
		std::chrono::steady_clock::now() - kProcessStart).count();
}

std::wstring Wide(const std::string &s)
{
	if (s.empty()) return std::wstring();
	const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
	if (len <= 0) return std::wstring(s.begin(), s.end());
	std::wstring out(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], len);
	return out;
}

std::string PcStateName(rtc::PeerConnection::State s)
{
	using S = rtc::PeerConnection::State;
	switch (s)
	{
	case S::New: return "new";
	case S::Connecting: return "connecting";
	case S::Connected: return "connected";
	case S::Disconnected: return "disconnected";
	case S::Failed: return "failed";
	case S::Closed: return "closed";
	default: return "unknown";
	}
}

std::string IceStateName(rtc::PeerConnection::IceState s)
{
	using S = rtc::PeerConnection::IceState;
	switch (s)
	{
	case S::New: return "new";
	case S::Checking: return "checking";
	case S::Connected: return "connected";
	case S::Completed: return "completed";
	case S::Failed: return "failed";
	case S::Disconnected: return "disconnected";
	case S::Closed: return "closed";
	default: return "unknown";
	}
}

// Forward declarations
struct XboxSession;
void NotifyCorruptKeyframe();
void EmitFrameMetadata(const xbox_proto::FrameMetadataRecord &rec);

struct PlayerState
{
	std::string name = "Xbox";
	int target_w = 1920;
	int target_h = 1080;
	int target_kbps = 25000;

	// Window
	HWND window = nullptr;
	bool fullscreen = false;
	RECT windowed = {};

	// D3D11 + Video Processor + Direct2D
	ID3D11Device *device = nullptr;
	ID3D11DeviceContext *context = nullptr;
	IDXGISwapChain1 *swap = nullptr;
	bool allow_tearing = false;
	ID3D11VideoDevice *vdevice = nullptr;
	ID3D11VideoContext *vcontext = nullptr;
	ID3D11VideoProcessorEnumerator *venum = nullptr;
	ID3D11VideoProcessor *vproc = nullptr;
	UINT vin_w = 0, vin_h = 0, vout_w = 0, vout_h = 0;
	DXGI_FORMAT vin_format = DXGI_FORMAT_UNKNOWN;
	ID3D11Texture2D *last_back = nullptr;
	UINT last_back_w = 0, last_back_h = 0;
	std::atomic<long long> last_back_copy_ms{0};
	ID3D11Texture2D *sw_tex = nullptr;
	UINT sw_w = 0, sw_h = 0;
	DXGI_FORMAT sw_fmt = DXGI_FORMAT_UNKNOWN;
	std::vector<uint8_t> sw_staging;
	std::mutex draw_lock;

	ID2D1Factory1 *d2d = nullptr;
	ID2D1Device *d2d_device = nullptr;
	ID2D1DeviceContext *d2d_context = nullptr;
	IDWriteFactory *dwrite = nullptr;
	IDWriteTextFormat *font = nullptr, *font_big = nullptr;
	std::mutex status_lock;
	std::string status = "Connecting to Xbox...";

	// Video decoder & dedicated decode/present queue
	struct QueuedVideoFrame
	{
		std::vector<uint8_t> data;
		uint32_t rtpTimestamp = 0;
		uint32_t arrivalMs = 0;
		uint64_t sessionGen = 0;
	};
	std::mutex vq_lock;
	std::condition_variable vq_cv;
	std::deque<QueuedVideoFrame> vq;
	std::atomic<bool> video_thread_on{false};
	std::thread video_thread;
	std::atomic<uint64_t> session_gen{0};
	std::atomic<long long> corrupt_kf_reqs{0};
	std::atomic<long long> vq_dropped{0};
	// 1.1.3 (the owner, Wi-Fi: colours smeared like a cloud stream on a weak link): a frame lost (dropped from the
	// queue, or decoded with errors) breaks H.264's chain of frames - every frame after it is drawn from a broken
	// picture until the next keyframe. While the chain is broken the last clean picture stays on the screen (the
	// frames are still decoded, so the decoder keeps up) and a keyframe is asked for; at most kHideMs, then they
	// are shown again whatever they are, so the picture never stands still for long.
	std::atomic<bool> chain_broken{false};
	long long broken_since_ms = 0;
	std::atomic<long long> hidden_frames{0};
	// 1.1.3 (the owner: many drops in the first seconds, then fewer): while the link settles - the console's
	// bitrate climbing, keyframes asked for - a small "Optimizing connection" pill with a spinner at the top. Shown
	// from the first picture until 3 s without trouble (at least 4 s, at most 20 s), then never again this session.
	std::atomic<long long> first_frame_ms{0};
	std::atomic<long long> last_trouble_ms{0};
	std::atomic<bool> settled{false};

	std::mutex decode_lock;
	AVCodecContext *codec = nullptr;
	AVBufferRef *hw = nullptr;
	AVFrame *frame = nullptr;
	bool hw_active = false;
	xbox_proto::AnnexBState annex_b;
	std::atomic<int> decoded{0}, shown_frames{0};
	std::atomic<int> video_w{0}, video_h{0};
	std::atomic<long long> last_frame_ms{0};
	std::atomic<long long> video_frames_rx{0};
	std::atomic<bool> window_told{false};
	std::atomic<bool> session_connected_told{false};

	// Low-latency audio (Opus 48 kHz stereo -> WASAPI shared 50 ms)
	std::mutex audio_lock;
	OpusDecoder *opus = nullptr;
	IAudioClient *audio = nullptr;
	IAudioRenderClient *audio_out = nullptr;
	UINT32 audio_frames = 0;
	bool audio_seq_init = false;
	uint16_t audio_last_seq = 0;
	std::atomic<long long> audio_pkts_rx{0};
	int16_t pcm_buf[5760 * 2] = {};

	// Controller (pad.cpp)
	std::atomic<bool> pad_thread_on{false};
	std::thread pad_thread;
	std::mutex pad_out_lock;
	long long rumble_until_ms = 0;
	bool rumble_active = false;

	// WebRTC session
	std::mutex rtc_lock;
	std::shared_ptr<XboxSession> rtc;

	std::atomic<bool> quitting{false};
};

PlayerState g;

void SetStatus(const std::string &s)
{
	std::lock_guard<std::mutex> hold(g.status_lock);
	g.status = s;
}

std::string GetStatus()
{
	std::lock_guard<std::mutex> hold(g.status_lock);
	return g.status;
}

// ---- Graphics / Window (matches Console\player\stream.cpp for Engine nvngx.dll capture parity) ----

bool MakeDevice()
{
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
	const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2, D3D11_SDK_VERSION, &g.device, nullptr, &g.context)))
		return false;

	ID3D10Multithread *mt = nullptr;
	if (SUCCEEDED(g.device->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void **>(&mt))))
	{
		mt->SetMultithreadProtected(TRUE);
		mt->Release();
	}
	g.device->QueryInterface(__uuidof(ID3D11VideoDevice), reinterpret_cast<void **>(&g.vdevice));
	g.context->QueryInterface(__uuidof(ID3D11VideoContext), reinterpret_cast<void **>(&g.vcontext));
	if (!g.vdevice || !g.vcontext) return false;

	IDXGIDevice *dxgi = nullptr;
	IDXGIAdapter *adapter = nullptr;
	IDXGIFactory2 *factory = nullptr;
	g.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
	if (dxgi)
	{
		IDXGIDevice1 *dxgi1 = nullptr;
		if (SUCCEEDED(dxgi->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void **>(&dxgi1))))
		{
			dxgi1->SetMaximumFrameLatency(1);
			dxgi1->Release();
		}
		dxgi->GetAdapter(&adapter);
	}
	if (adapter) adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory));

	BOOL tearing = FALSE;
	IDXGIFactory5 *factory5 = nullptr;
	if (factory && SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void **>(&factory5))))
	{
		factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
		factory5->Release();
	}
	g.allow_tearing = (tearing == TRUE);

	DXGI_SWAP_CHAIN_DESC1 sd = {};
	sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.SampleDesc.Count = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.BufferCount = 3;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	sd.Flags = g.allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
	const HRESULT made = factory->CreateSwapChainForHwnd(g.device, g.window, &sd, nullptr, nullptr, &g.swap);
	factory->MakeWindowAssociation(g.window, DXGI_MWA_NO_ALT_ENTER);

	D2D1_FACTORY_OPTIONS fo = {};
	D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &fo, reinterpret_cast<void **>(&g.d2d));
	if (g.d2d) g.d2d->CreateDevice(dxgi, &g.d2d_device);
	if (g.d2d_device) g.d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g.d2d_context);
	DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&g.dwrite));
	if (g.dwrite)
	{
		g.dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20.0f, L"", &g.font);
		g.dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 28.0f, L"", &g.font_big);
	}
	Release(factory);
	Release(adapter);
	Release(dxgi);
	return SUCCEEDED(made) && g.d2d_context && g.font;
}

bool EnsureProcessor(UINT in_w, UINT in_h, DXGI_FORMAT in_format, UINT out_w, UINT out_h)
{
	if (g.vproc && in_w == g.vin_w && in_h == g.vin_h && out_w == g.vout_w && out_h == g.vout_h && in_format == g.vin_format)
		return true;
	Release(g.vproc);
	Release(g.venum);
	D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
	cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
	cd.InputWidth = in_w;
	cd.InputHeight = in_h;
	cd.OutputWidth = out_w;
	cd.OutputHeight = out_h;
	cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
	if (FAILED(g.vdevice->CreateVideoProcessorEnumerator(&cd, &g.venum))) return false;
	if (FAILED(g.vdevice->CreateVideoProcessor(g.venum, 0, &g.vproc))) return false;
	g.vin_w = in_w;
	g.vin_h = in_h;
	g.vout_w = out_w;
	g.vout_h = out_h;
	g.vin_format = in_format;

	ID3D11VideoContext1 *vc1 = nullptr;
	if (SUCCEEDED(g.vcontext->QueryInterface(__uuidof(ID3D11VideoContext1), reinterpret_cast<void **>(&vc1))))
	{
		vc1->VideoProcessorSetStreamColorSpace1(g.vproc, 0,
			in_format == DXGI_FORMAT_P010 ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
		vc1->VideoProcessorSetOutputColorSpace1(g.vproc, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		vc1->Release();
	}
	g.vcontext->VideoProcessorSetStreamFrameFormat(g.vproc, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
	g.vcontext->VideoProcessorSetStreamAutoProcessingMode(g.vproc, 0, FALSE);
	return true;
}

bool UploadSoftwareFrame(AVFrame *frame, ID3D11Texture2D *&tex_out, UINT &tex_w_out, UINT &tex_h_out, DXGI_FORMAT &fmt_out)
{
	const int fmt = frame->format;
	const bool is_yuv420 = (fmt == AV_PIX_FMT_YUV420P);
	const bool is_nv12 = (fmt == AV_PIX_FMT_NV12);
	if (!is_yuv420 && !is_nv12) return false;

	const UINT w = static_cast<UINT>(frame->width & ~1);
	const UINT h = static_cast<UINT>(frame->height & ~1);
	if (w == 0 || h == 0) return false;

	if (!g.sw_tex || g.sw_w != w || g.sw_h != h || g.sw_fmt != DXGI_FORMAT_NV12)
	{
		Release(g.sw_tex);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_NV12;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.sw_tex))) return false;
		g.sw_w = w;
		g.sw_h = h;
		g.sw_fmt = DXGI_FORMAT_NV12;
	}

	const size_t y_bytes = static_cast<size_t>(w) * h;
	const size_t uv_bytes = static_cast<size_t>(w) * (h / 2);
	g.sw_staging.resize(y_bytes + uv_bytes);

	uint8_t *dst_y = g.sw_staging.data();
	uint8_t *dst_uv = g.sw_staging.data() + y_bytes;
	for (UINT y = 0; y < h; ++y)
		memcpy(dst_y + y * w, frame->data[0] + y * frame->linesize[0], w);

	if (is_nv12)
	{
		for (UINT y = 0; y < h / 2; ++y)
			memcpy(dst_uv + y * w, frame->data[1] + y * frame->linesize[1], w);
	}
	else
	{
		for (UINT y = 0; y < h / 2; ++y)
		{
			const uint8_t *src_u = frame->data[1] + y * frame->linesize[1];
			const uint8_t *src_v = frame->data[2] + y * frame->linesize[2];
			uint8_t *dst = dst_uv + y * w;
			for (UINT x = 0; x < w / 2; ++x)
			{
				dst[x * 2 + 0] = src_u[x];
				dst[x * 2 + 1] = src_v[x];
			}
		}
	}

	g.context->UpdateSubresource(g.sw_tex, 0, nullptr, g.sw_staging.data(), w, 0);
	tex_out = g.sw_tex;
	tex_w_out = w;
	tex_h_out = h;
	fmt_out = DXGI_FORMAT_NV12;
	return true;
}

void DrawOverlayText(UINT w, UINT h, const std::string &txt)
{
	if (txt.empty() || !g.font_big) return;
	const float fw = static_cast<float>(w), fh = static_cast<float>(h);
	ID2D1SolidColorBrush *brush = nullptr;
	g.d2d_context->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.92f), &brush);
	if (brush)
	{
		g.font_big->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
		g.font_big->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		const std::wstring wide = Wide(txt);
		g.d2d_context->DrawText(wide.c_str(), static_cast<UINT32>(wide.size()), g.font_big,
			D2D1::RectF(24.0f, fh / 2.0f - 40.0f, std::max(30.0f, fw - 24.0f), fh / 2.0f + 40.0f), brush);
		brush->Release();
	}
}

// (1.1.3: see first_frame_ms.)
bool WarmingUp()
{
	if (g.settled) return false;
	const long long first = g.first_frame_ms.load();
	if (first <= 0) return false;
	const long long now = NowMs(), since = now - first;
	const bool warm = since < 20000 && (since < 4000 || now - g.last_trouble_ms.load() < 3000);
	if (!warm) g.settled = true;
	return warm;
}

void DrawWarmBanner(UINT w, UINT)
{
	if (!g.font) return;
	const float scale = std::max(1.0f, static_cast<float>(w) / 1920.0f);
	const float fw = static_cast<float>(w) / scale;
	ID2D1SolidColorBrush *bg = nullptr, *fg = nullptr;
	g.d2d_context->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.62f), &bg);
	g.d2d_context->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.95f), &fg);
	if (bg && fg)
	{
		g.d2d_context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
		const float bw = 290.0f, bh = 42.0f, x = (fw - bw) / 2.0f, y = 22.0f;
		g.d2d_context->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + bw, y + bh), bh / 2.0f, bh / 2.0f), bg);
		const float cx = x + 26.0f, cy = y + bh / 2.0f;
		const int phase = static_cast<int>((NowMs() / 90) % 8);
		for (int i = 0; i < 8; ++i)
		{
			const float a = 6.2831853f * static_cast<float>(i) / 8.0f;
			const int age = (phase - i + 8) % 8;
			fg->SetOpacity(1.0f - 0.11f * static_cast<float>(age));
			g.d2d_context->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 9.0f * std::cos(a), cy + 9.0f * std::sin(a)), 2.3f, 2.3f), fg);
		}
		fg->SetOpacity(0.95f);
		g.font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
		g.font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		const wchar_t text[] = L"Optimizing connection\u2026";
		g.d2d_context->DrawText(text, static_cast<UINT32>(wcslen(text)), g.font, D2D1::RectF(x + 46.0f, y, x + bw - 14.0f, y + bh), fg);
		g.d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
	}
	Release(bg);
	Release(fg);
}

void Present(AVFrame *frame)
{
	std::lock_guard<std::mutex> hold(g.draw_lock);
	if (!g.swap) return;
	DXGI_SWAP_CHAIN_DESC1 sd = {};
	g.swap->GetDesc1(&sd);
	ID3D11Texture2D *back = nullptr;
	if (FAILED(g.swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&back)))) return;

	if (frame)
	{
		ID3D11Texture2D *src_tex = nullptr;
		UINT src_slice = 0;
		UINT tex_w = 0, tex_h = 0;
		DXGI_FORMAT tex_fmt = DXGI_FORMAT_UNKNOWN;
		UINT fw = static_cast<UINT>(frame->width), fh = static_cast<UINT>(frame->height);

		if (frame->format == AV_PIX_FMT_D3D11)
		{
			src_tex = reinterpret_cast<ID3D11Texture2D *>(frame->data[0]);
			src_slice = static_cast<UINT>(reinterpret_cast<intptr_t>(frame->data[1]));
			D3D11_TEXTURE2D_DESC td = {};
			src_tex->GetDesc(&td);
			tex_w = td.Width;
			tex_h = td.Height;
			tex_fmt = td.Format;
		}
		else if (UploadSoftwareFrame(frame, src_tex, tex_w, tex_h, tex_fmt))
		{
			fw = tex_w;
			fh = tex_h;
		}

		if (src_tex && fw > 0 && fh > 0)
		{
			g.video_w = static_cast<int>(fw);
			g.video_h = static_cast<int>(fh);
			const double scale = std::min(static_cast<double>(sd.Width) / fw, static_cast<double>(sd.Height) / fh);
			const LONG dw = static_cast<LONG>(fw * scale), dh = static_cast<LONG>(fh * scale);
			const RECT dest = {
				static_cast<LONG>(sd.Width - dw) / 2,
				static_cast<LONG>(sd.Height - dh) / 2,
				static_cast<LONG>(sd.Width - dw) / 2 + dw,
				static_cast<LONG>(sd.Height - dh) / 2 + dh
			};
			if (dest.left > 0 || dest.top > 0)
			{
				const float clear[4] = { 0, 0, 0, 1 };
				ID3D11RenderTargetView *rtv = nullptr;
				g.device->CreateRenderTargetView(back, nullptr, &rtv);
				if (rtv) { g.context->ClearRenderTargetView(rtv, clear); rtv->Release(); }
			}
			if (EnsureProcessor(tex_w, tex_h, tex_fmt, sd.Width, sd.Height))
			{
				D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
				ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
				ivd.Texture2D.ArraySlice = src_slice;
				D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
				ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
				ID3D11VideoProcessorInputView *in = nullptr;
				ID3D11VideoProcessorOutputView *out = nullptr;
				g.vdevice->CreateVideoProcessorInputView(src_tex, g.venum, &ivd, &in);
				g.vdevice->CreateVideoProcessorOutputView(back, g.venum, &ovd, &out);
				if (in && out)
				{
					const RECT source = { 0, 0, static_cast<LONG>(fw), static_cast<LONG>(fh) };
					g.vcontext->VideoProcessorSetStreamSourceRect(g.vproc, 0, TRUE, &source);
					g.vcontext->VideoProcessorSetStreamDestRect(g.vproc, 0, TRUE, &dest);
					D3D11_VIDEO_PROCESSOR_STREAM stream = {};
					stream.Enable = TRUE;
					stream.pInputSurface = in;
					g.vcontext->VideoProcessorBlt(g.vproc, out, 0, 1, &stream);
				}
				Release(in);
				Release(out);
			}
			const long long nowCopyMs = NowMs();
			if (!g.last_back || g.last_back_w != sd.Width || g.last_back_h != sd.Height)
			{
				Release(g.last_back);
				D3D11_TEXTURE2D_DESC ld = {};
				ld.Width = sd.Width;
				ld.Height = sd.Height;
				ld.MipLevels = 1;
				ld.ArraySize = 1;
				ld.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				ld.SampleDesc.Count = 1;
				ld.Usage = D3D11_USAGE_DEFAULT;
				if (SUCCEEDED(g.device->CreateTexture2D(&ld, nullptr, &g.last_back)))
				{
					g.last_back_w = sd.Width;
					g.last_back_h = sd.Height;
					g.context->CopyResource(g.last_back, back);
					g.last_back_copy_ms = nowCopyMs;
				}
			}
			else if (g.last_back && (nowCopyMs - g.last_back_copy_ms.load() >= 1000))
			{
				g.context->CopyResource(g.last_back, back);
				g.last_back_copy_ms = nowCopyMs;
			}

			if (!g.window_told.exchange(true))
				Say("@window %llu", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g.window)));
			if (!g.session_connected_told.exchange(true))
			{
				SetStatus("");
				Say("@connected");
				g.first_frame_ms = NowMs();
			}
		}
	}
	else if (g.decoded > 0 && g.last_back && g.last_back_w == sd.Width && g.last_back_h == sd.Height)
	{
		g.context->CopyResource(back, g.last_back);
	}
	else
	{
		const float clear[4] = { 0, 0, 0, 1 };
		ID3D11RenderTargetView *rtv = nullptr;
		g.device->CreateRenderTargetView(back, nullptr, &rtv);
		if (rtv) { g.context->ClearRenderTargetView(rtv, clear); rtv->Release(); }
	}

	const bool show_overlay = (g.decoded == 0) || !g.session_connected_told || (NowMs() - g.last_frame_ms > 3500);
	const std::string txt = show_overlay ? GetStatus() : std::string();
	const bool banner = !show_overlay && WarmingUp();
	if (!txt.empty() || banner)
	{
		IDXGISurface *surface = nullptr;
		back->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void **>(&surface));
		ID2D1Bitmap1 *target = nullptr;
		if (surface)
		{
			const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
				D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
				D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
			g.d2d_context->CreateBitmapFromDxgiSurface(surface, &bp, &target);
		}
		if (target)
		{
			g.d2d_context->SetTarget(target);
			g.d2d_context->BeginDraw();
			DrawOverlayText(sd.Width, sd.Height, txt);
			if (banner) DrawWarmBanner(sd.Width, sd.Height);
			g.d2d_context->EndDraw();
			g.d2d_context->SetTarget(nullptr);
		}
		Release(target);
		Release(surface);
	}

	Release(back);
	const UINT present_flags = g.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
	g.swap->Present(0, present_flags);
	++g.shown_frames;
}

// ---- FFmpeg H.264 D3D11VA hardware decoder ----

AVPixelFormat PickFormat(AVCodecContext *, const AVPixelFormat *formats)
{
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; ++f)
	{
		if (*f == AV_PIX_FMT_D3D11)
		{
			g.hw_active = true;
			return *f;
		}
	}
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; ++f)
	{
		if (*f == AV_PIX_FMT_NV12 || *f == AV_PIX_FMT_YUV420P)
		{
			g.hw_active = false;
			return *f;
		}
	}
	return AV_PIX_FMT_NONE;
}

void CloseDecoder()
{
	std::lock_guard<std::mutex> hold(g.decode_lock);
	if (g.codec) avcodec_free_context(&g.codec);
	if (g.hw) av_buffer_unref(&g.hw);
	if (g.frame) av_frame_free(&g.frame);
	g.annex_b.Reset();
	g.hw_active = false;
}

bool OpenDecoder()
{
	CloseDecoder();
	std::lock_guard<std::mutex> hold(g.decode_lock);
	const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_H264);
	if (!c) return false;
	g.codec = avcodec_alloc_context3(c);
	if (!g.codec) return false;
	g.hw = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	if (g.hw)
	{
		AVD3D11VADeviceContext *hwd = reinterpret_cast<AVD3D11VADeviceContext *>(
			reinterpret_cast<AVHWDeviceContext *>(g.hw->data)->hwctx);
		hwd->device = g.device;
		g.device->AddRef();
		hwd->device_context = g.context;
		g.context->AddRef();
		if (av_hwdevice_ctx_init(g.hw) >= 0)
			g.codec->hw_device_ctx = av_buffer_ref(g.hw);
		else
			av_buffer_unref(&g.hw);
	}
	g.codec->get_format = PickFormat;
	g.codec->flags |= AV_CODEC_FLAG_LOW_DELAY;
	g.codec->flags2 |= AV_CODEC_FLAG2_FAST;
	g.codec->thread_count = 1;
	if (avcodec_open2(g.codec, c, nullptr) < 0) return false;
	g.frame = av_frame_alloc();
	return g.frame != nullptr;
}

bool HasIdrNalu(const uint8_t *buf, size_t len)
{
	if (!buf || len < 5) return false;
	for (size_t i = 0; i + 4 < len; ++i)
	{
		if (buf[i] == 0 && buf[i + 1] == 0)
		{
			if (buf[i + 2] == 1 && (buf[i + 3] & 0x1Fu) == 5) return true;
			if (i + 4 < len && buf[i + 2] == 0 && buf[i + 3] == 1 && (buf[i + 4] & 0x1Fu) == 5) return true;
		}
	}
	return false;
}

void DecodeH264Frame(const uint8_t *data, size_t len, uint32_t rtpTimestamp, uint32_t arrivalMs)
{
	const uint32_t submittedMs = static_cast<uint32_t>(std::max(0.0, PerfNowMs()));
	bool requestKf = false;
	std::vector<xbox_proto::FrameMetadataRecord> renderedMeta;
	{
		std::lock_guard<std::mutex> hold(g.decode_lock);
		if (!g.codec || !g.frame) return;

		std::vector<uint8_t> accessUnit;
		if (!g.annex_b.PrepareAccessUnit(data, len, accessUnit))
		{
			requestKf = g.annex_b.sawIdr;
		}
		else
		{
			const size_t payloadSize = accessUnit.size();
			accessUnit.resize(payloadSize + AV_INPUT_BUFFER_PADDING_SIZE, 0);

			AVPacket *pkt = av_packet_alloc();
			if (!pkt || av_new_packet(pkt, static_cast<int>(payloadSize)) < 0)
			{
				av_packet_free(&pkt);
				return;
			}
			memcpy(pkt->data, accessUnit.data(), payloadSize);

			if (avcodec_send_packet(g.codec, pkt) >= 0)
			{
				const bool idr = HasIdrNalu(data, len);
				while (avcodec_receive_frame(g.codec, g.frame) >= 0)
				{
					const bool bad = (g.frame->flags & AV_FRAME_FLAG_CORRUPT) != 0 || g.frame->decode_error_flags != 0;
					if (bad)
						requestKf = true;
					const uint32_t decodedMs = static_cast<uint32_t>(std::max(0.0, PerfNowMs()));
					++g.decoded;
					const long long nowMs = NowMs();
					g.last_frame_ms = nowMs;
					// (1.1.3: see chain_broken - a clean keyframe mends the chain.)
					constexpr long long kHideMs = 1000;
					if (bad && !g.chain_broken.exchange(true)) g.broken_since_ms = nowMs;
					else if (idr && !bad) g.chain_broken = false;
					if (g.chain_broken && g.broken_since_ms == 0) g.broken_since_ms = nowMs;
					if (!g.chain_broken) g.broken_since_ms = 0;
					const bool hide = g.chain_broken && nowMs - g.broken_since_ms < kHideMs;
					if (g.chain_broken) requestKf = true;
					if (hide || bad) g.last_trouble_ms = nowMs;
					if (hide) ++g.hidden_frames;
					else Present(g.frame);
					const uint32_t renderedMs = static_cast<uint32_t>(std::max(0.0, PerfNowMs()));
					renderedMeta.push_back({ rtpTimestamp, arrivalMs, submittedMs, decodedMs, renderedMs });
					av_frame_unref(g.frame);
				}
			}
			else if (g.annex_b.sawIdr)
			{
				requestKf = true;
			}
			av_packet_free(&pkt);
		}
	}
	if (requestKf) NotifyCorruptKeyframe();
	for (const auto &rec : renderedMeta)
		EmitFrameMetadata(rec);
}

void EnqueueVideoFrame(rtc::binary &&frameData, uint32_t rtpTimestamp, uint64_t sessionGen)
{
	PlayerState::QueuedVideoFrame item;
	item.data.resize(frameData.size());
	if (!frameData.empty())
		memcpy(item.data.data(), frameData.data(), frameData.size());
	item.rtpTimestamp = rtpTimestamp;
	item.arrivalMs = static_cast<uint32_t>(std::max(0.0, PerfNowMs()));
	item.sessionGen = sessionGen;

	{
		std::lock_guard<std::mutex> hold(g.vq_lock);
		if (g.vq.size() >= 6)
		{
			auto victim = g.vq.begin();
			for (auto it = g.vq.begin(); it != g.vq.end(); ++it)
			{
				if (!HasIdrNalu(it->data.data(), it->data.size()))
				{
					victim = it;
					break;
				}
			}
			if (!HasIdrNalu(victim->data.data(), victim->data.size())) g.chain_broken = true;   // (1.1.3: see chain_broken)
			g.last_trouble_ms = NowMs();
			g.vq.erase(victim);
			++g.vq_dropped;
		}
		g.vq.push_back(std::move(item));
	}
	g.vq_cv.notify_one();
}

void VideoDecodeLoop()
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	while (true)
	{
		PlayerState::QueuedVideoFrame item;
		{
			std::unique_lock<std::mutex> hold(g.vq_lock);
			g.vq_cv.wait(hold, [] { return !g.vq.empty() || !g.video_thread_on; });
			if (!g.video_thread_on && g.vq.empty()) break;
			if (g.vq.empty()) continue;
			item = std::move(g.vq.front());
			g.vq.pop_front();
		}
		if (item.sessionGen != g.session_gen.load()) continue;
		DecodeH264Frame(item.data.data(), item.data.size(), item.rtpTimestamp, item.arrivalMs);
	}
}

// ---- Low-latency Opus 48 kHz stereo -> WASAPI shared sink ----

void CloseAudio()
{
	std::lock_guard<std::mutex> hold(g.audio_lock);
	if (g.audio) g.audio->Stop();
	Release(g.audio_out);
	Release(g.audio);
	if (g.opus) { opus_decoder_destroy(g.opus); g.opus = nullptr; }
	g.audio_seq_init = false;
	g.audio_frames = 0;
}

bool OpenAudio()
{
	CloseAudio();
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	std::lock_guard<std::mutex> hold(g.audio_lock);

	int err = 0;
	g.opus = opus_decoder_create(48000, 2, &err);
	if (!g.opus || err != OPUS_OK) return false;

	IMMDeviceEnumerator *devices = nullptr;
	IMMDevice *speakers = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
		__uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&devices))))
		return false;

	devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers);
	if (speakers) speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&g.audio));
	if (g.audio)
	{
		WAVEFORMATEX wf = {};
		wf.wFormatTag = WAVE_FORMAT_PCM;
		wf.nChannels = 2;
		wf.nSamplesPerSec = 48000;
		wf.wBitsPerSample = 16;
		wf.nBlockAlign = 4;
		wf.nAvgBytesPerSec = 48000 * 4;
		// 50 ms shared WASAPI buffer (~15-30 ms real latency with clean overrun cap, zero browser NetEQ bloat).
		if (SUCCEEDED(g.audio->Initialize(AUDCLNT_SHAREMODE_SHARED,
			AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
			500000, 0, &wf, nullptr)))
		{
			g.audio->GetBufferSize(&g.audio_frames);
			g.audio->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void **>(&g.audio_out));
			g.audio->Start();
		}
	}
	Release(speakers);
	Release(devices);
	return g.audio && g.audio_out;
}

void WriteAudioPcm(const int16_t *pcm, int samples)
{
	if (!g.audio || !g.audio_out || !pcm || samples <= 0 || g.audio_frames == 0) return;
	UINT32 padding = 0;
	if (FAILED(g.audio->GetCurrentPadding(&padding)) || padding >= g.audio_frames) return;
	const UINT32 max_backlog = (g.audio_frames * 3) / 5; // ~30 ms cap
	if (padding >= max_backlog) return;
	const UINT32 room = g.audio_frames - padding;
	const UINT32 n = static_cast<UINT32>(samples);
	if (n > room) return;

	BYTE *data = nullptr;
	if (SUCCEEDED(g.audio_out->GetBuffer(n, &data)))
	{
		memcpy(data, pcm, static_cast<size_t>(n) * 4);
		g.audio_out->ReleaseBuffer(n, 0);
	}
}

int CurrentAudioBufMs()
{
	std::lock_guard<std::mutex> hold(g.audio_lock);
	if (!g.audio) return 0;
	UINT32 padding = 0;
	if (FAILED(g.audio->GetCurrentPadding(&padding))) return 0;
	return static_cast<int>((padding * 1000u) / 48000u);
}

void DecodeOpusRtpPacket(const uint8_t *rtpBytes, size_t rtpLen)
{
	xbox_proto::ParsedRtp rtp;
	if (!xbox_proto::ParseRtpPacket(rtpBytes, rtpLen, rtp))
		return;

	++g.audio_pkts_rx;
	std::lock_guard<std::mutex> hold(g.audio_lock);
	if (!g.opus) return;

	if (!g.audio_seq_init)
	{
		g.audio_seq_init = true;
		g.audio_last_seq = rtp.seq;
	}
	else
	{
		const uint16_t diff = static_cast<uint16_t>(rtp.seq - g.audio_last_seq);
		if (diff == 0 || diff >= 32768) return; // duplicate or old out-of-order packet
		if (diff == 2)
		{
			const int fecSamples = opus_decode(g.opus, rtp.payload, static_cast<opus_int32>(rtp.payloadLen), g.pcm_buf, 5760, 1);
			if (fecSamples > 0) WriteAudioPcm(g.pcm_buf, fecSamples);
		}
		else if (diff > 2 && diff <= 5)
		{
			for (uint16_t k = 1; k < diff; ++k)
			{
				const int plcSamples = opus_decode(g.opus, nullptr, 0, g.pcm_buf, 960, 0);
				if (plcSamples > 0) WriteAudioPcm(g.pcm_buf, plcSamples);
			}
		}
		g.audio_last_seq = rtp.seq;
	}

	const int decodedSamples = opus_decode(g.opus, rtp.payload, static_cast<opus_int32>(rtp.payloadLen), g.pcm_buf, 5760, 0);
	if (decodedSamples > 0)
		WriteAudioPcm(g.pcm_buf, decodedSamples);
}

// ---- Xbox WebRTC session (libdatachannel + xHome control/message/input) ----

struct XboxSession : public std::enable_shared_from_this<XboxSession>
{
	int width = 1920;
	int height = 1080;
	int kbps = 25000;
	uint64_t session_gen = 0;

	std::shared_ptr<rtc::PeerConnection> pc;
	std::shared_ptr<rtc::Track> audioTrack;
	std::shared_ptr<rtc::Track> videoTrack;
	std::shared_ptr<rtc::RtcpReceivingSession> videoRtcp;
	std::shared_ptr<rtc::DataChannel> dcInput;
	std::shared_ptr<rtc::DataChannel> dcChat;
	std::shared_ptr<rtc::DataChannel> dcControl;
	std::shared_ptr<rtc::DataChannel> dcMessage;

	std::atomic<bool> closed{false};
	std::atomic<bool> handshake_acked{false};
	std::atomic<bool> control_started{false};
	std::atomic<bool> input_started{false};
	std::atomic<bool> gamepad_resync_removed{false};
	std::atomic<bool> gamepad_resync_added{false};
	std::atomic<bool> offer_sent{false};
	std::atomic<bool> ice_failed_reported{false};

	std::atomic<long long> connected_at_ms{0};
	std::atomic<long long> handshake_at_ms{0};
	std::atomic<long long> last_kf_req_ms{0};
	std::atomic<long long> last_remb_req_ms{0};
	std::atomic<int> startup_kf_stage{0};

	std::mutex send_lock;
	uint32_t input_seq = 0;
	ChiakiControllerState last_pad{};
	bool has_last_pad = false;
	long long last_pad_send_ms = 0;
	std::vector<xbox_proto::FrameMetadataRecord> pending_meta;
	long long last_meta_flush_ms = 0;
	std::atomic<long long> meta_frames_sent{0};

	static std::string BuildMessageJson(const std::string &target, const nlohmann::json &content)
	{
		return nlohmann::json{
			{ "type", "Message" },
			{ "content", content.dump() },
			{ "id", "41f93d5a-900f-4d33-b7a1-2d4ca6747072" },
			{ "target", target },
			{ "cv", "" }
		}.dump();
	}

	void SendControlIfOpen(const std::string &jsonText)
	{
		auto ch = dcControl;
		if (!closed && ch && ch->isOpen())
		{
			try { ch->send(jsonText); } catch (...) {}
		}
	}

	void RequestKeyframe(const char *why)
	{
		const long long now = NowMs();
		last_kf_req_ms = now;
		SendControlIfOpen(nlohmann::json{
			{ "message", "videoKeyframeRequested" },
			{ "ifrRequested", true }
		}.dump());
		auto vt = videoTrack;
		if (!closed && vt && vt->isOpen())
		{
			try { vt->requestKeyframe(); } catch (...) {}
		}
		if (why) Say("@log keyframe requested (%s)", why);
		if (why && strcmp(why, "startup") != 0) g.last_trouble_ms = now;
	}

	void RequestKeyframeThrottled(const char *why, long long minIntervalMs)
	{
		if (closed) return;
		const long long now = NowMs();
		long long prev = last_kf_req_ms.load();
		if (now - prev < minIntervalMs) return;
		if (last_kf_req_ms.compare_exchange_strong(prev, now))
		{
			++g.corrupt_kf_reqs;
			RequestKeyframe(why);
		}
	}

	void MaybeStartControlAndInput()
	{
		if (closed || !handshake_acked) return;

		auto ctrl = dcControl;
		if (ctrl && ctrl->isOpen() && !control_started.exchange(true))
		{
			try
			{
				ctrl->send(nlohmann::json{
					{ "message", "authorizationRequest" },
					{ "accessKey", "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E" }
				}.dump());
				ctrl->send(nlohmann::json{
					{ "message", "gamepadChanged" },
					{ "gamepadIndex", 0 },
					{ "wasAdded", true }
				}.dump());
				ctrl->send(nlohmann::json{
					{ "message", "videoKeyframeRequested" },
					{ "ifrRequested", true }
				}.dump());
				Say("@log dc[control] auth + gamepadAdded + keyframe sent");
			}
			catch (...) {}
		}

		auto inp = dcInput;
		if (inp && inp->isOpen() && !input_started.exchange(true))
		{
			std::lock_guard<std::mutex> hold(send_lock);
			auto meta = xbox_proto::BuildClientMetadataPacket(input_seq++, PerfNowMs(), 2);
			try
			{
				inp->send(reinterpret_cast<const rtc::byte *>(meta.data()), meta.size());
				Say("@log dc[input] ClientMetadata sent");
			}
			catch (...) {}
		}
	}

	void QueueFrameMetadata(const xbox_proto::FrameMetadataRecord &rec)
	{
		if (closed || !input_started) return;
		std::lock_guard<std::mutex> hold(send_lock);
		if (pending_meta.size() >= 60)
			pending_meta.erase(pending_meta.begin(), pending_meta.begin() + (pending_meta.size() - 59));
		pending_meta.push_back(rec);
	}

	void SendGamepadState(const ChiakiControllerState &st)
	{
		if (closed || !input_started) return;
		auto inp = dcInput;
		if (!inp || !inp->isOpen()) return;

		const long long now = NowMs();
		bool changed = !has_last_pad ||
			st.buttons != last_pad.buttons ||
			st.l2_state != last_pad.l2_state ||
			st.r2_state != last_pad.r2_state ||
			st.left_x != last_pad.left_x ||
			st.left_y != last_pad.left_y ||
			st.right_x != last_pad.right_x ||
			st.right_y != last_pad.right_y;

		if (!changed && (now - last_pad_send_ms < 16))
			return;

		std::lock_guard<std::mutex> hold(send_lock);
		std::vector<xbox_proto::FrameMetadataRecord> metaBatch;
		if (!pending_meta.empty())
		{
			const size_t n = std::min<size_t>(pending_meta.size(), 29);
			metaBatch.assign(pending_meta.begin(), pending_meta.begin() + n);
			pending_meta.erase(pending_meta.begin(), pending_meta.begin() + n);
		}
		auto pkt = xbox_proto::BuildInputReportPacket(input_seq++, PerfNowMs(), metaBatch, &st, true);
		try
		{
			inp->send(reinterpret_cast<const rtc::byte *>(pkt.data()), pkt.size());
			last_pad = st;
			has_last_pad = true;
			last_pad_send_ms = now;
			if (!metaBatch.empty())
			{
				last_meta_flush_ms = now;
				meta_frames_sent += static_cast<long long>(metaBatch.size());
			}
		}
		catch (...) {}
	}

	void FlushPendingMetadataIfDue()
	{
		if (closed || !input_started) return;
		auto inp = dcInput;
		if (!inp || !inp->isOpen()) return;

		const long long now = NowMs();
		std::lock_guard<std::mutex> hold(send_lock);
		if (pending_meta.empty() || (now - last_meta_flush_ms < 16))
			return;

		const size_t n = std::min<size_t>(pending_meta.size(), 29);
		std::vector<xbox_proto::FrameMetadataRecord> metaBatch(pending_meta.begin(), pending_meta.begin() + n);
		pending_meta.erase(pending_meta.begin(), pending_meta.begin() + n);
		auto pkt = xbox_proto::BuildInputReportPacket(input_seq++, PerfNowMs(), metaBatch, nullptr, true);
		if (pkt.empty()) return;
		try
		{
			inp->send(reinterpret_cast<const rtc::byte *>(pkt.data()), pkt.size());
			last_meta_flush_ms = now;
			meta_frames_sent += static_cast<long long>(metaBatch.size());
		}
		catch (...) {}
	}

	bool Start(int w, int h, int rateKbps, uint64_t sessGen)
	{
		width = w;
		height = h;
		kbps = rateKbps;
		session_gen = sessGen;

		rtc::Configuration cfg;
		cfg.iceServers.emplace_back("stun:stun.l.google.com:19302");
		cfg.iceServers.emplace_back("stun:stun1.l.google.com:19302");
		cfg.disableAutoNegotiation = true;
		cfg.maxMessageSize = 262144;

		pc = std::make_shared<rtc::PeerConnection>(cfg);
		std::weak_ptr<XboxSession> weakSelf = shared_from_this();

		pc->onStateChange([weakSelf](rtc::PeerConnection::State state) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				const std::string name = PcStateName(state);
				Say("@pc_state %s", name.c_str());
				if (state == rtc::PeerConnection::State::Connected)
				{
					self->connected_at_ms = NowMs();
					rtc::Candidate lc, rc;
					if (self->pc && self->pc->getSelectedCandidatePair(&lc, &rc))
					{
						Say("@log pair %s:%u/%d -> %s:%u/%d",
							lc.address().value_or("?").c_str(), lc.port().value_or(0), static_cast<int>(lc.type()),
							rc.address().value_or("?").c_str(), rc.port().value_or(0), static_cast<int>(rc.type()));
					}
				}
				else if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed)
				{
					if (!self->ice_failed_reported.exchange(true))
						Say("@ice_failed");
				}
			}
		});

		pc->onIceStateChange([weakSelf](rtc::PeerConnection::IceState state) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				const std::string name = IceStateName(state);
				Say("@ice_state %s", name.c_str());
				if (state == rtc::PeerConnection::IceState::Failed && !self->ice_failed_reported.exchange(true))
					Say("@ice_failed");
			}
		});

		pc->onLocalDescription([weakSelf](rtc::Description desc) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				if (desc.type() == rtc::Description::Type::Offer && !self->offer_sent.exchange(true))
				{
					const std::string sdp = xbox_proto::PrepareOfferSdp(std::string(desc), self->kbps);
					Say("@offer %s", xbox_proto::Base64Encode(sdp).c_str());
				}
			}
		});

		pc->onLocalCandidate([weakSelf](rtc::Candidate cand) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				const nlohmann::json j = {
					{ "candidate", cand.candidate() },
					{ "sdpMid", cand.mid() },
					{ "sdpMLineIndex", 0 }
				};
				Say("@cand %s", xbox_proto::Base64Encode(j.dump()).c_str());
			}
		});

		pc->onGatheringStateChange([weakSelf](rtc::PeerConnection::GatheringState state) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				if (state == rtc::PeerConnection::GatheringState::Complete)
					Say("@ice_done");
			}
		});

		// Track 0: Audio (mid:0, sendrecv, Opus 48kHz stereo PT 111)
		rtc::Description::Audio audioDesc("0", rtc::Description::Direction::SendRecv);
		audioDesc.addOpusCodec(111, "minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1");
		audioTrack = pc->addTrack(audioDesc);
		auto audioRtcp = std::make_shared<rtc::RtcpReceivingSession>(48000);
		audioTrack->setMediaHandler(audioRtcp);
		audioTrack->onOpen([weakSelf]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
				Say("@log track[audio] open");
		});
		audioTrack->onMessage([weakSelf](rtc::binary msg) {
			if (auto self = weakSelf.lock(); self && !self->closed)
				DecodeOpusRtpPacket(reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
		}, nullptr);

		// Track 1: Video (mid:1, recvonly, H.264 Baseline/Constrained/Main matching Xbox Series S/X)
		rtc::Description::Video videoDesc("1", rtc::Description::Direction::RecvOnly);
		videoDesc.addH264Codec(102, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f");
		videoDesc.addH264Codec(108, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f");
		videoDesc.addH264Codec(116, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f");
		videoDesc.addH264Codec(104, "level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=42001f");
		videoDesc.addH264Codec(114, "level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=42e01f");
		if (kbps > 0) videoDesc.setBitrate(kbps);

		videoTrack = pc->addTrack(videoDesc);
		auto depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(
			rtc::H264RtpDepacketizer::Separator::LongStartSequence);
		videoRtcp = std::make_shared<rtc::RtcpReceivingSession>(90000);
		videoRtcp->enableNack(true);
		// incomingChain recurses into next() FIRST: videoRtcp sees RTP/RTCP packets first, then depacketizer produces Annex-B frames.
		depacketizer->addToChain(videoRtcp);
		videoTrack->setMediaHandler(depacketizer);
		const unsigned int rembBps =
			static_cast<unsigned int>(std::max(kbps > 0 ? kbps : 35000, 10000)) * 1000u;
		try { videoTrack->requestBitrate(rembBps); } catch (...) {}
		videoTrack->onOpen([weakSelf, rembBps]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				Say("@log track[video] open (remb=%u bps)", rembBps);
				try { if (self->videoTrack) self->videoTrack->requestBitrate(rembBps); } catch (...) {}
			}
		});
		videoTrack->onFrame([weakSelf, sessGen](rtc::binary frameData, rtc::FrameInfo info) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				++g.video_frames_rx;
				EnqueueVideoFrame(std::move(frameData), info.timestamp, sessGen);
			}
		});

		// DataChannels created in exact xxp order -> bundled under mid:2
		{
			rtc::DataChannelInit init;
			init.protocol = "1.0";
			dcInput = pc->createDataChannel("input", init);
		}
		{
			rtc::DataChannelInit init;
			init.protocol = "chatV1";
			dcChat = pc->createDataChannel("chat", init);
		}
		{
			rtc::DataChannelInit init;
			init.protocol = "controlV1";
			dcControl = pc->createDataChannel("control", init);
		}
		{
			rtc::DataChannelInit init;
			init.protocol = "messageV1";
			dcMessage = pc->createDataChannel("message", init);
		}

		dcInput->onOpen([weakSelf]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				Say("@log dc[input] open");
				self->MaybeStartControlAndInput();
			}
		});
		dcInput->onMessage([weakSelf](rtc::binary data) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				uint8_t strong = 0, weak = 0;
				uint16_t durMs = 0;
				if (xbox_proto::ParseVibrationReport(reinterpret_cast<const uint8_t *>(data.data()), data.size(), strong, weak, durMs))
				{
					PadSetRumble(strong, weak);
					std::lock_guard<std::mutex> hold(g.pad_out_lock);
					const long long d = std::clamp<long long>(durMs > 0 ? durMs : 250, 60, 4000);
					g.rumble_until_ms = NowMs() + d;
					g.rumble_active = (strong > 0 || weak > 0);
				}
			}
		}, nullptr);

		dcChat->onOpen([weakSelf]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
				Say("@log dc[chat] open");
		});

		dcControl->onOpen([weakSelf]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				Say("@log dc[control] open");
				self->MaybeStartControlAndInput();
			}
		});
		dcControl->onMessage(nullptr, [weakSelf](rtc::string msg) {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				Say("@log control rx: %s", msg.substr(0, 200).c_str());
			}
		});

		dcMessage->onOpen([weakSelf]() {
			if (auto self = weakSelf.lock(); self && !self->closed)
			{
				Say("@log dc[message] open");
				try
				{
					self->dcMessage->send(nlohmann::json{
						{ "type", "Handshake" },
						{ "version", "messageV1" },
						{ "id", "f9c5f412-0e69-4ede-8e62-92c7f5358c56" },
						{ "cv", "" }
					}.dump());
				}
				catch (...) {}
			}
		});

		dcMessage->onMessage(nullptr, [weakSelf](rtc::string msg) {
			auto self = weakSelf.lock();
			if (!self || self->closed) return;
			try
			{
				auto j = nlohmann::json::parse(msg);
				const std::string type = j.value("type", "");
				const std::string target = j.value("target", "");
				Say("@log msg rx: type=%s target=%s", type.c_str(), target.c_str());

				if (type == "HandshakeAck")
				{
					if (!self->handshake_acked.exchange(true))
					{
						self->handshake_at_ms = NowMs();
						SetStatus("Connected - waiting for Xbox video...");
						self->MaybeStartControlAndInput();
						try
						{
							self->dcMessage->send(BuildMessageJson("/streaming/systemUi/configuration", {
								{ "version", nlohmann::json::array({ 0, 1, 0 }) },
								{ "systemUis", nlohmann::json::array() }
							}));
							self->dcMessage->send(BuildMessageJson("/streaming/properties/clientappinstallidchanged", {
								{ "clientAppInstallId", "c11ddb2e-c7e3-4f02-a62b-fd5448e0b851" }
							}));
							self->dcMessage->send(BuildMessageJson("/streaming/characteristics/orientationchanged", {
								{ "orientation", 0 }
							}));
							self->dcMessage->send(BuildMessageJson("/streaming/characteristics/touchinputenabledchanged", {
								{ "touchInputEnabled", false }
							}));
							self->dcMessage->send(BuildMessageJson("/streaming/characteristics/clientdevicecapabilities", nlohmann::json::object()));
							self->dcMessage->send(BuildMessageJson("/streaming/characteristics/dimensionschanged", {
								{ "horizontal", self->width },
								{ "vertical", self->height },
								{ "preferredWidth", self->width },
								{ "preferredHeight", self->height },
								{ "safeAreaLeft", 0 },
								{ "safeAreaTop", 0 },
								{ "safeAreaRight", self->width },
								{ "safeAreaBottom", self->height },
								{ "supportsCustomResolution", true }
							}));
						}
						catch (...) {}
					}
				}
				else if (target == "/streaming/sessionLifetimeManagement/serverInitiatedDisconnect")
				{
					std::string reason;
					try
					{
						auto c = nlohmann::json::parse(j.value("content", "{}"));
						reason = c.value("reason", "");
					}
					catch (...) {}
					SetStatus("The Xbox ended the stream" + (reason.empty() ? std::string() : (" (" + reason + ")")) + ".");
					Say("@error %s", reason.empty() ? "disconnected" : reason.c_str());
				}
			}
			catch (...) {}
		});

		pc->setLocalDescription(rtc::Description::Type::Offer);
		return true;
	}

	void ApplyAnswer(const std::string &sdp)
	{
		if (closed || !pc) return;
		try
		{
			pc->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
		}
		catch (const std::exception &e)
		{
			Say("@error sdp_answer: %s", e.what());
		}
	}

	void ApplyRemoteIce(const std::string &jsonText)
	{
		if (closed || !pc) return;
		try
		{
			auto arr = nlohmann::json::parse(jsonText);
			if (!arr.is_array()) return;
			for (const auto &item : arr)
			{
				if (!item.is_object()) continue;
				const std::string cand = item.value("candidate", "");
				if (cand.empty() || cand.find("end-of-candidates") != std::string::npos) continue;
				std::string mid = item.value("sdpMid", "");
				if (mid.empty()) mid = "0";
				try
				{
					pc->addRemoteCandidate(rtc::Candidate(cand, mid));
				}
				catch (...) {}
			}
		}
		catch (const std::exception &e)
		{
			Say("@log remote_ice parse error: %s", e.what());
		}
	}

	void TickWatchdog(int totalDecodedFrames)
	{
		if (closed) return;
		const long long hsAt = handshake_at_ms.load();
		if (hsAt <= 0) return;

		const long long now = NowMs();
		const long long sinceHs = now - hsAt;

		if (sinceHs >= 200 && !gamepad_resync_removed.exchange(true))
		{
			SendControlIfOpen(nlohmann::json{
				{ "message", "gamepadChanged" },
				{ "gamepadIndex", 0 },
				{ "wasAdded", false }
			}.dump());
		}
		if (sinceHs >= 450 && !gamepad_resync_added.exchange(true))
		{
			SendControlIfOpen(nlohmann::json{
				{ "message", "gamepadChanged" },
				{ "gamepadIndex", 0 },
				{ "wasAdded", true }
			}.dump());
		}

		if (totalDecodedFrames == 0)
		{
			int stage = startup_kf_stage.load();
			static constexpr long long kStageMs[] = { 150, 750, 1700, 3200 };
			if (stage < 4 && sinceHs >= kStageMs[stage])
			{
				if (startup_kf_stage.compare_exchange_strong(stage, stage + 1))
					RequestKeyframe("startup");
			}
		}
		else
		{
			if (g.last_frame_ms > 0 && (now - g.last_frame_ms > 900) && (now - last_kf_req_ms > 900))
				RequestKeyframe("stall");

			long long prevRemb = last_remb_req_ms.load();
			if (now - prevRemb >= 2000 && last_remb_req_ms.compare_exchange_strong(prevRemb, now))
			{
				auto vt = videoTrack;
				if (!closed && vt && vt->isOpen())
				{
					const unsigned int rembBps =
						static_cast<unsigned int>(std::max(kbps > 0 ? kbps : 35000, 10000)) * 1000u;
					try { vt->requestBitrate(rembBps); } catch (...) {}
				}
			}
		}
	}

	void Close()
	{
		if (closed.exchange(true)) return;
		try { if (dcInput) { dcInput->resetCallbacks(); dcInput->close(); } } catch (...) {}
		try { if (dcControl) { dcControl->resetCallbacks(); dcControl->close(); } } catch (...) {}
		try { if (dcMessage) { dcMessage->resetCallbacks(); dcMessage->close(); } } catch (...) {}
		try { if (dcChat) { dcChat->resetCallbacks(); dcChat->close(); } } catch (...) {}
		try { if (audioTrack) { audioTrack->resetCallbacks(); audioTrack->close(); } } catch (...) {}
		try { if (videoTrack) { videoTrack->resetCallbacks(); videoTrack->close(); } } catch (...) {}
		try { if (pc) { pc->resetCallbacks(); pc->close(); } } catch (...) {}
		dcInput.reset();
		dcControl.reset();
		dcMessage.reset();
		dcChat.reset();
		audioTrack.reset();
		videoTrack.reset();
		videoRtcp.reset();
		pc.reset();
	}
};

void NotifyCorruptKeyframe()
{
	std::shared_ptr<XboxSession> cur;
	{
		std::lock_guard<std::mutex> hold(g.rtc_lock);
		cur = g.rtc;
	}
	if (cur) cur->RequestKeyframeThrottled("corrupt", 500);
}

void EmitFrameMetadata(const xbox_proto::FrameMetadataRecord &rec)
{
	std::shared_ptr<XboxSession> cur;
	{
		std::lock_guard<std::mutex> hold(g.rtc_lock);
		cur = g.rtc;
	}
	if (cur) cur->QueueFrameMetadata(rec);
}

void StopActiveRtc()
{
	++g.session_gen;
	{
		std::lock_guard<std::mutex> hold(g.vq_lock);
		g.vq.clear();
	}
	std::shared_ptr<XboxSession> old;
	{
		std::lock_guard<std::mutex> hold(g.rtc_lock);
		old = std::move(g.rtc);
	}
	if (old) old->Close();
}

void StartNewRtcSession(int w, int h, int kbps)
{
	StopActiveRtc();
	{
		std::lock_guard<std::mutex> hold(g.decode_lock);
		g.annex_b.Reset();
		if (g.codec) avcodec_flush_buffers(g.codec);
	}
	g.decoded = 0;
	g.last_frame_ms = 0;
	g.video_frames_rx = 0;
	g.audio_pkts_rx = 0;
	g.corrupt_kf_reqs = 0;
	g.vq_dropped = 0;
	g.chain_broken = false;
	g.broken_since_ms = 0;
	g.hidden_frames = 0;
	g.first_frame_ms = 0;
	g.last_trouble_ms = 0;
	g.settled = false;
	g.session_connected_told = false;

	const uint64_t newGen = ++g.session_gen;
	auto s = std::make_shared<XboxSession>();
	s->Start(w, h, kbps, newGen);
	{
		std::lock_guard<std::mutex> hold(g.rtc_lock);
		g.rtc = std::move(s);
	}
}

// ---- Menu key, fullscreen toggle, Win32 window, controller & stdin loops ----

void MenuKey(int key)
{
	if (key == VK_F1)
	{
		static std::atomic<long long> last_menu_ms{-1000};
		const long long now = NowMs();
		long long prev = last_menu_ms.load();
		if (now - prev >= 400 && last_menu_ms.compare_exchange_strong(prev, now))
			Say("@menu");
	}
}

void ToggleFullscreen()
{
	if (!g.window) return;
	if (!g.fullscreen)
	{
		GetWindowRect(g.window, &g.windowed);
		MONITORINFO mi = { sizeof(mi) };
		GetMonitorInfoW(MonitorFromWindow(g.window, MONITOR_DEFAULTTONEAREST), &mi);
		SetWindowLongW(g.window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
		SetWindowPos(g.window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
			mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
	}
	else
	{
		SetWindowLongW(g.window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
		SetWindowPos(g.window, nullptr, g.windowed.left, g.windowed.top,
			g.windowed.right - g.windowed.left, g.windowed.bottom - g.windowed.top, SWP_FRAMECHANGED | SWP_NOZORDER);
	}
	g.fullscreen = !g.fullscreen;
}

void PadLoop()
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	PadInit();
	while (g.pad_thread_on)
	{
		const long long now = NowMs();
		{
			std::lock_guard<std::mutex> hold(g.pad_out_lock);
			if (g.rumble_active && now >= g.rumble_until_ms)
			{
				g.rumble_active = false;
				PadSetRumble(0, 0);
			}
		}

		std::shared_ptr<XboxSession> cur;
		{
			std::lock_guard<std::mutex> hold(g.rtc_lock);
			cur = g.rtc;
		}

		ChiakiControllerState st = {};
		bool menu_combo = false;
		PadKind active_kind = PadKind::None;
		if (PadPoll(st, menu_combo, active_kind))
		{
			if (menu_combo) MenuKey(VK_F1);
			if (cur) cur->SendGamepadState(st);
		}
		if (cur) cur->FlushPendingMetadataIfDue();
		Sleep(4); // 250 Hz controller polling + <=16 ms video metadata feedback
	}
	PadSetRumble(0, 0);
	PadShutdown();
}

void AppLoop()
{
	std::string line;
	line.reserve(16384);
	int ch = EOF;
	auto readLine = [&]() -> bool {
		line.clear();
		while ((ch = std::getchar()) != EOF)
		{
			if (ch == '\r') continue;
			if (ch == '\n') return true;
			line.push_back(static_cast<char>(ch));
		}
		return !line.empty();
	};

	while (!g.quitting && readLine())
	{
		if (line.rfind("status ", 0) == 0)
		{
			SetStatus(line.substr(7));
		}
		else if (line.rfind("start ", 0) == 0)
		{
			int w = 1920, h = 1080, rate = 25000;
			if (sscanf_s(line.c_str() + 6, "%d %d %d", &w, &h, &rate) >= 2)
			{
				g.target_w = std::clamp(w, 640, 3840);
				g.target_h = std::clamp(h, 360, 2160);
				g.target_kbps = std::max(0, rate);
				StartNewRtcSession(g.target_w, g.target_h, g.target_kbps);
			}
		}
		else if (line.rfind("answer ", 0) == 0)
		{
			std::string sdp;
			if (xbox_proto::Base64DecodeString(line.substr(7), sdp))
			{
				std::shared_ptr<XboxSession> cur;
				{ std::lock_guard<std::mutex> hold(g.rtc_lock); cur = g.rtc; }
				if (cur) cur->ApplyAnswer(sdp);
			}
		}
		else if (line.rfind("remote_ice ", 0) == 0)
		{
			std::string jsonText;
			if (xbox_proto::Base64DecodeString(line.substr(11), jsonText))
			{
				std::shared_ptr<XboxSession> cur;
				{ std::lock_guard<std::mutex> hold(g.rtc_lock); cur = g.rtc; }
				if (cur) cur->ApplyRemoteIce(jsonText);
			}
		}
		else if (line == "front")
		{
			if (g.window) PostMessageW(g.window, WM_APP + 1, 0, 0);
		}
		else if (line == "quit")
		{
			g.quitting = true;
			if (g.window) PostMessageW(g.window, WM_CLOSE, 0, 0);
			break;
		}
	}
	if (!g.quitting.exchange(true) && g.window)
		PostMessageW(g.window, WM_CLOSE, 0, 0);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
	case WM_KEYDOWN:
		if (wp == VK_F11) ToggleFullscreen();
		// (1.1.3: the keyboard's menu key is the app's own, system-wide and chosen by the user - Settings, "Quick menu";
		//  here only the controller's combo opens it, PadLoop.)
		return 0;
	case WM_SYSKEYDOWN:
		if (wp == VK_RETURN && (lp & (1 << 29)))
		{
			ToggleFullscreen();
			return 0;
		}
		break;
	case WM_APP + 1:
		if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
		SetForegroundWindow(hwnd);
		return 0;
	case WM_PAINT:
	{
		PAINTSTRUCT ps;
		BeginPaint(hwnd, &ps);
		EndPaint(hwnd, &ps);
		if (g.decoded == 0 || (NowMs() - g.last_frame_ms >= 250))
			Present(nullptr);
		return 0;
	}
	case WM_SIZE:
		if (g.swap && wp != SIZE_MINIMIZED)
		{
			std::lock_guard<std::mutex> hold(g.draw_lock);
			Release(g.vproc);
			Release(g.venum);
			Release(g.last_back);
			g.last_back_w = g.last_back_h = 0;
			g.vout_w = g.vout_h = 0;
			g.swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN,
				g.allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
		}
		return 0;
	case WM_CLOSE:
		g.quitting = true;
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- Automated deterministic self-test (`mfgsm-xbox.exe self-test`) ----

int RunSelfTest()
{
	auto fail = [](const char *msg) -> int {
		std::fprintf(stderr, "SELF_TEST_FAIL: %s\n", msg);
		return 1;
	};

	// 1. Base64 round-trip
	{
		const std::string raw = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\nb=AS:35000\r\n";
		const std::string b64 = xbox_proto::Base64Encode(raw);
		std::string back;
		if (!xbox_proto::Base64DecodeString(b64, back) || back != raw)
			return fail("Base64 round-trip mismatch");
	}

	// 2. ClientMetadata + Gamepad packet binary serialization
	{
		auto meta = xbox_proto::BuildClientMetadataPacket(7, 123.5, 2);
		if (meta.size() != 15) return fail("ClientMetadata packet size != 15");
		if (xbox_proto::ReadLe16(meta.data()) != 8 || meta[14] != 2)
			return fail("ClientMetadata header/touchpoints mismatch");

		ChiakiControllerState st{};
		chiaki_controller_state_set_idle(&st);
		st.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS | CHIAKI_CONTROLLER_BUTTON_OPTIONS | CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT;
		st.left_x = 12345;
		st.left_y = -32768; // UP in Win32/HID -> should become +32767 in Xbox packet
		st.l2_state = 255;
		st.r2_state = 0;

		auto gp = xbox_proto::BuildGamepadPacket(9, 456.25, st, true);
		if (gp.size() != 38) return fail("Gamepad packet size != 38");
		if (xbox_proto::ReadLe16(gp.data()) != 2 || gp[14] != 1 || gp[15] != 0)
			return fail("Gamepad packet header mismatch");
		const uint16_t mask = xbox_proto::ReadLe16(gp.data() + 16);
		if (mask != (0x0010u | 0x0004u | 0x0800u))
			return fail("Gamepad button mask mismatch");
		const int16_t lx = static_cast<int16_t>(xbox_proto::ReadLe16(gp.data() + 18));
		const int16_t ly = static_cast<int16_t>(xbox_proto::ReadLe16(gp.data() + 20));
		const uint16_t lt = xbox_proto::ReadLe16(gp.data() + 26);
		if (lx != 12345 || ly != 32767 || lt != 65535)
			return fail("Gamepad stick/trigger encoding mismatch");

		// Menu combo (Guide + Start) suppression
		st.buttons |= CHIAKI_CONTROLLER_BUTTON_PS;
		auto gpSup = xbox_proto::BuildGamepadPacket(10, 460.0, st, true);
		const uint16_t maskSup = xbox_proto::ReadLe16(gpSup.data() + 16);
		if ((maskSup & 0x0006u) != 0)
			return fail("Guide+Start menu suppression failed");
	}

	// 3. Vibration report parsing
	{
		uint8_t rep[21] = {};
		xbox_proto::WriteLe16(rep, xbox_proto::kReportVibration | xbox_proto::kReportServerMetadata);
		rep[10 + 2] = 100; // strong
		rep[10 + 3] = 50;  // weak
		rep[10 + 4] = 0;
		rep[10 + 5] = 0;
		xbox_proto::WriteLe16(rep + 10 + 6, 350);
		uint8_t s = 0, w = 0;
		uint16_t d = 0;
		if (!xbox_proto::ParseVibrationReport(rep, sizeof(rep), s, w, d) || s != 255 || w < 127 || w > 128 || d != 350)
			return fail("ParseVibrationReport mismatch");
	}

	// 4. RTP header + extension + padding parser & RTCP rejection
	{
		const uint8_t pkt[] = {
			0xB0, 0xEF, 0x01, 0x02, // V=2, P=1, X=1, CC=0, M=1, PT=111, seq=258
			0x00, 0x00, 0x03, 0xE8, // ts=1000
			0x11, 0x22, 0x33, 0x44, // ssrc
			0xBE, 0xDE, 0x00, 0x01, // 1-word extension header
			0x10, 0x20, 0x30, 0x40, // ext data
			0xAA, 0xBB, 0xCC,       // Opus payload
			0x00, 0x02              // 2 bytes padding
		};
		xbox_proto::ParsedRtp rtp;
		if (!xbox_proto::ParseRtpPacket(pkt, sizeof(pkt), rtp))
			return fail("ParseRtpPacket failed on valid packet");
		if (rtp.payloadType != 111 || rtp.seq != 258 || rtp.payloadLen != 3 ||
			rtp.payload[0] != 0xAA || rtp.payload[2] != 0xCC)
			return fail("ParseRtpPacket payload mismatch");

		const uint8_t rtcp[] = { 0x80, 200, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0 };
		if (xbox_proto::ParseRtpPacket(rtcp, sizeof(rtcp), rtp))
			return fail("ParseRtpPacket failed to reject RTCP SR");
	}

	// 5. Annex-B SPS/PPS cache & IDR gating
	{
		xbox_proto::AnnexBState ab;
		std::vector<uint8_t> out;
		const uint8_t spsOnly[] = { 0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1F, 0, 0, 0, 1, 0x68, 0xCE, 0x3C, 0x80 };
		if (ab.PrepareAccessUnit(spsOnly, sizeof(spsOnly), out))
			return fail("AnnexBState emitted frame before IDR");
		const uint8_t pBeforeIdr[] = { 0, 0, 0, 1, 0x41, 0x9A, 0x01 };
		if (ab.PrepareAccessUnit(pBeforeIdr, sizeof(pBeforeIdr), out))
			return fail("AnnexBState emitted P-frame before IDR");
		const uint8_t idrOnly[] = { 0, 0, 0, 1, 0x65, 0x88, 0x84 };
		if (!ab.PrepareAccessUnit(idrOnly, sizeof(idrOnly), out) || out.size() != sizeof(spsOnly) + sizeof(idrOnly))
			return fail("AnnexBState did not prepend cached SPS+PPS to IDR");
	}

	// 6. Real libdatachannel PeerConnection Offer + ICE candidate gathering + PrepareOfferSdp
	{
		rtc::Configuration cfg;
		cfg.disableAutoNegotiation = true;
		auto pc = std::make_shared<rtc::PeerConnection>(cfg);
		std::promise<std::string> offerPromise;
		auto offerFut = offerPromise.get_future();
		std::atomic<int> localCands{0};

		pc->onLocalDescription([&offerPromise](rtc::Description desc) {
			offerPromise.set_value(std::string(desc));
		});
		pc->onLocalCandidate([&localCands](rtc::Candidate) {
			++localCands;
		});

		rtc::Description::Audio audio("0", rtc::Description::Direction::SendRecv);
		audio.addOpusCodec(111, "minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1");
		auto aTr = pc->addTrack(audio);

		rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
		video.addH264Codec(102, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f");
		video.addH264Codec(108, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f");
		video.addH264Codec(116, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f");
		video.setBitrate(35000);
		auto vTr = pc->addTrack(video);
		auto dep = std::make_shared<rtc::H264RtpDepacketizer>(rtc::H264RtpDepacketizer::Separator::LongStartSequence);
		auto rtcp = std::make_shared<rtc::RtcpReceivingSession>();
		dep->addToChain(rtcp);
		vTr->setMediaHandler(dep);

		rtc::DataChannelInit init;
		init.protocol = "1.0";
		auto dc1 = pc->createDataChannel("input", init);
		init.protocol = "chatV1";
		auto dc2 = pc->createDataChannel("chat", init);
		init.protocol = "controlV1";
		auto dc3 = pc->createDataChannel("control", init);
		init.protocol = "messageV1";
		auto dc4 = pc->createDataChannel("message", init);

		pc->setLocalDescription(rtc::Description::Type::Offer);
		if (offerFut.wait_for(std::chrono::seconds(3)) != std::future_status::ready)
			return fail("PeerConnection local offer timeout");

		const std::string offer = xbox_proto::PrepareOfferSdp(offerFut.get(), 35000);
		if (offer.find("\r\n") == std::string::npos) return fail("Offer missing CRLF");
		if (offer.find("a=group:BUNDLE 0 1 2") == std::string::npos) return fail("Offer missing BUNDLE 0 1 2");
		if (offer.find("b=AS:35000") == std::string::npos) return fail("Offer missing b=AS:35000");
		if (offer.find("profile-level-id=42001f") == std::string::npos) return fail("Offer missing H264 42001f");
		if (offer.find("profile-level-id=42e01f") == std::string::npos) return fail("Offer missing H264 42e01f");
		if (offer.find("profile-level-id=4d001f") == std::string::npos) return fail("Offer missing H264 4d001f");
		if (offer.find("opus/48000/2") == std::string::npos) return fail("Offer missing Opus");

		for (int i = 0; i < 15 && localCands.load() == 0; ++i)
			Sleep(100);
		if (localCands.load() == 0)
			return fail("libjuice gathered 0 local ICE candidates");

		pc->close();
		std::printf("  WebRTC Offer & ICE check OK (localCands=%d)\n", localCands.load());
	}

	// 7. FFmpeg H.264 & Opus decoder creation check
	{
		const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_H264);
		if (!c) return fail("FFmpeg H.264 decoder not found");
		int opusErr = 0;
		OpusDecoder *od = opus_decoder_create(48000, 2, &opusErr);
		if (!od || opusErr != OPUS_OK) return fail("Opus decoder creation failed");
		opus_decoder_destroy(od);
	}

	// 8. InputChannel combined Metadata + Gamepad report serialization (exact Packet.ts layout)
	{
		ChiakiControllerState st{};
		chiaki_controller_state_set_idle(&st);
		st.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
		std::vector<xbox_proto::FrameMetadataRecord> recs = {
			{ 0x11223344u, 100u, 101u, 103u, 104u },
			{ 0x55667788u, 116u, 117u, 119u, 120u }
		};
		auto pkt = xbox_proto::BuildInputReportPacket(42u, 200.0, recs, &st, true);
		if (pkt.size() != 14 + 1 + 28 * 2 + 24)
			return fail("BuildInputReportPacket combined size != 95");
		if (xbox_proto::ReadLe16(pkt.data()) != (xbox_proto::kReportMetadata | xbox_proto::kReportGamepad))
			return fail("BuildInputReportPacket reportType mismatch");
		if (pkt[14] != 2)
			return fail("BuildInputReportPacket meta count mismatch");
		auto readLe32 = [](const uint8_t *p) -> uint32_t {
			return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
			       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
		};
		if (readLe32(pkt.data() + 15) != 0x11223344u || readLe32(pkt.data() + 15 + 16) != 104u ||
		    readLe32(pkt.data() + 15 + 28) != 0x55667788u || pkt[15 + 56] != 1)
			return fail("BuildInputReportPacket field layout mismatch");
	}

	// 9. RtcpReceivingSession wrap-safe cycles, LSR/DLSR, NACK & REMB verification
	{
		rtc::RtcpReceivingSession session(90000);
		session.enableNack(true);
		std::vector<rtc::binary> sent;
		auto sendCb = [&sent](rtc::message_ptr m) {
			if (m) sent.push_back(*m);
		};

		session.requestBitrate(50000000u, sendCb);

		auto makeRtp = [](uint16_t seq, uint32_t ts) -> rtc::message_ptr {
			auto m = rtc::make_message(sizeof(rtc::RtpHeader) + 4, rtc::Message::Binary);
			std::memset(m->data(), 0, m->size());
			auto *h = reinterpret_cast<rtc::RtpHeader *>(m->data());
			h->preparePacket();
			h->setPayloadType(102);
			h->setSeqNumber(seq);
			h->setTimestamp(ts);
			h->setSsrc(0x12345678u);
			return m;
		};

		rtc::message_vector mv;
		mv.push_back(makeRtp(65534, 1000));
		mv.push_back(makeRtp(65535, 4000));
		mv.push_back(makeRtp(0, 7000));
		mv.push_back(makeRtp(2, 10000)); // seq 1 intentionally skipped
		session.incoming(mv, sendCb);

		Sleep(8);
		rtc::message_vector mv2;
		mv2.push_back(makeRtp(3, 13000));
		session.incoming(mv2, sendCb);

		if (session.nackSentCount() < 1)
			return fail("RtcpReceivingSession did not emit NACK for missing seq 1");

		// Inject SR and check RR report block + REMB
		auto srMsg = rtc::make_message(rtc::RtcpSr::Size(0), rtc::Message::Control);
		std::memset(srMsg->data(), 0, srMsg->size());
		auto *sr = reinterpret_cast<rtc::RtcpSr *>(srMsg->data());
		sr->preparePacket(0x12345678u, 0);
		sr->setNtpTimestamp(0x1122334455667788ULL);
		sr->setRtpTimestamp(13000u);
		rtc::message_vector srVec;
		srVec.push_back(srMsg);
		session.incoming(srVec, sendCb);

		if (session.rrSentCount() < 1 || session.rembSentCount() < 1)
			return fail("RtcpReceivingSession did not emit RR/REMB after SR");

		const rtc::RtcpRr *lastRr = nullptr;
		const rtc::RtcpRemb *lastRemb = nullptr;
		bool sawNackPid1 = false;
		for (const auto &pkt : sent)
		{
			if (pkt.size() < sizeof(rtc::RtcpHeader)) continue;
			const auto *hdr = reinterpret_cast<const rtc::RtcpHeader *>(pkt.data());
			if (hdr->payloadType() == 201 && pkt.size() >= rtc::RtcpRr::SizeWithReportBlocks(1))
				lastRr = reinterpret_cast<const rtc::RtcpRr *>(pkt.data());
			else if (hdr->payloadType() == 206 && hdr->reportCount() == 15 && pkt.size() >= sizeof(rtc::RtcpRemb))
				lastRemb = reinterpret_cast<const rtc::RtcpRemb *>(pkt.data());
			else if (hdr->payloadType() == 205 && pkt.size() >= rtc::RtcpNack::Size(1))
			{
				auto *nack = const_cast<rtc::RtcpNack *>(reinterpret_cast<const rtc::RtcpNack *>(pkt.data()));
				if (nack->parts[0].pid() == 1) sawNackPid1 = true;
			}
		}
		if (!sawNackPid1)
			return fail("RTCP NACK missing expected PID 1");
		if (!lastRr)
			return fail("Missing emitted RTCP RR");
		const auto *rb = lastRr->getReportBlock(0);
		if (!rb || rb->getSSRC() != 0x12345678u || rb->highestSeqNo() != 3 || rb->seqNoCycles() != 1)
			return fail("RTCP RR extended_max/cycles wrong across 65535->0 wrap");
		if (rb->getPacketsLostCount() != 1)
			return fail("RTCP RR packets lost count != 1");
		if (rb->getNTPOfSR() != 0x0000334455660000ULL)
			return fail("RTCP RR LSR middle-32-bit NTP mismatch");
		if (!lastRemb || !lastRemb->hasValidId() || lastRemb->getBitrate() < 49000000u)
			return fail("RTCP REMB bitrate mismatch");
		std::printf("  RtcpReceivingSession RR/REMB/NACK wrap check OK\n");
	}

	// 10. H264RtpDepacketizer 65535->0 sequence wrap check
	{
		rtc::H264RtpDepacketizer dep(rtc::H264RtpDepacketizer::Separator::LongStartSequence);
		auto makeFua = [](uint16_t seq, uint32_t ts, bool marker, uint8_t fuHdr, uint8_t b0, uint8_t b1) -> rtc::message_ptr {
			auto m = rtc::make_message(sizeof(rtc::RtpHeader) + 4, rtc::Message::Binary);
			std::memset(m->data(), 0, m->size());
			auto *h = reinterpret_cast<rtc::RtpHeader *>(m->data());
			h->preparePacket();
			h->setPayloadType(102);
			h->setSeqNumber(seq);
			h->setTimestamp(ts);
			h->setSsrc(0x12345678u);
			h->setMarker(marker);
			auto *p = reinterpret_cast<uint8_t *>(h->getBody());
			p[0] = 0x7Cu; // FUA (type 28, nri 3)
			p[1] = fuHdr;
			p[2] = b0;
			p[3] = b1;
			return m;
		};
		auto noopSend = [](rtc::message_ptr) {};

		// Valid FU-A spanning seq 65535 -> 0
		rtc::message_vector wrapMv;
		wrapMv.push_back(makeFua(65535, 90000, false, 0x81u, 0xAAu, 0xBBu));
		wrapMv.push_back(makeFua(0, 90000, true, 0x41u, 0xCCu, 0xDDu));
		dep.incomingChain(wrapMv, noopSend);
		if (wrapMv.size() != 1 || wrapMv[0]->size() != 9 ||
			static_cast<uint8_t>((*wrapMv[0])[4]) != 0x61u ||
			static_cast<uint8_t>((*wrapMv[0])[8]) != 0xDDu)
			return fail("H264RtpDepacketizer failed FU-A reassembly across 65535->0 wrap");

		// Missing packet seq=65535 between seq=65534 and seq=0 must drop broken tail, not break post-wrap single NALU
		rtc::message_vector gapMv;
		gapMv.push_back(makeFua(65534, 93000, false, 0x81u, 0x11u, 0x22u));
		gapMv.push_back(makeFua(0, 93000, true, 0x41u, 0x33u, 0x44u));
		dep.incomingChain(gapMv, noopSend);
		if (gapMv.size() != 1 || gapMv[0]->size() != 7) // only Start fragment (4+1+2=7), End fragment skipped cleanly
			return fail("H264RtpDepacketizer failed gap detection across 65535->0 wrap");
		std::printf("  H264RtpDepacketizer wrap check OK\n");
	}

	std::printf("XBOX_NATIVE_SELF_TEST_PASS\n");
	return 0;
}

int RunStream(int argc, char **argv)
{
	if (argc >= 3)
	{
		g.target_w = std::clamp(atoi(argv[0]), 640, 3840);
		g.target_h = std::clamp(atoi(argv[1]), 360, 2160);
		g.target_kbps = std::max(0, atoi(argv[2]));
	}
	if (argc >= 4 && argv[3] && *argv[3])
		g.name = argv[3];

	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	struct TimerResGuard { TimerResGuard() { timeBeginPeriod(1); } ~TimerResGuard() { timeEndPeriod(1); } } timer_guard;

	WNDCLASSEXW wc = { sizeof(wc) };
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
	wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
	wc.lpszClassName = L"MfgsmXboxNativeWindow";
	wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
	RegisterClassExW(&wc);

	const std::wstring title = L"MFG SUPER MOTION · " + Wide(g.name);
	RECT r = { 0, 0, 1280, 720 };
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	g.window = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
		nullptr, nullptr, wc.hInstance, nullptr);
	if (!g.window)
	{
		Say("@error window creation failed");
		return 3;
	}
	ShowWindow(g.window, SW_SHOW);
	ToggleFullscreen();
	Say("@hwnd %llu", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g.window)));

	if (!MakeDevice())
	{
		Say("@error D3D11 initialization failed");
		return 3;
	}
	if (!OpenDecoder())
	{
		Say("@error H.264 decoder initialization failed");
		return 4;
	}
	if (!OpenAudio())
		Say("@log audio init warning (continuing without audio)");

	SetStatus("Asking Xbox for a session...");
	Present(nullptr);

	g.video_thread_on = true;
	g.video_thread = std::thread(VideoDecodeLoop);
	g.pad_thread_on = true;
	g.pad_thread = std::thread(PadLoop);
	std::thread(AppLoop).detach();

	long long last_tick = NowMs();
	long long last_idle_draw = 0;
	long long last_stats_log = 0;
	int decoded_before = 0, shown_before = 0;
	int fps_now = 0;

	MSG msg = {};
	while (!g.quitting)
	{
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT) g.quitting = true;
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		if (g.quitting) break;

		const long long now = NowMs();
		std::shared_ptr<XboxSession> cur;
		{
			std::lock_guard<std::mutex> hold(g.rtc_lock);
			cur = g.rtc;
		}
		if (cur) cur->TickWatchdog(g.decoded.load());

		if ((!g.session_connected_told || g.decoded == 0) && now - last_idle_draw >= 120)
		{
			Present(nullptr);
			last_idle_draw = now;
		}
		else if (g.session_connected_told && g.decoded > 0 && now - g.last_frame_ms > 3500 && now - last_idle_draw >= 400)
		{
			SetStatus("Waiting for Xbox video...");
			Present(nullptr);
			last_idle_draw = now;
		}

		if (now - last_tick >= 1000)
		{
			fps_now = g.decoded - decoded_before;
			const int shown_delta = g.shown_frames - shown_before;
			Say("@fps %d %d", fps_now, shown_delta);
			decoded_before = g.decoded;
			shown_before = g.shown_frames;
			last_tick = now;

			if (g.decoded > 0 && (last_stats_log == 0 || now - last_stats_log >= 15000))
			{
				last_stats_log = now;
				uint64_t rrSent = 0, rembSent = 0, nackSent = 0;
				uint32_t lostTotal = 0;
				long long metaSent = 0;
				if (cur)
				{
					metaSent = cur->meta_frames_sent.load();
					if (cur->videoRtcp)
					{
						rrSent = cur->videoRtcp->rrSentCount();
						rembSent = cur->videoRtcp->rembSentCount();
						nackSent = cur->videoRtcp->nackSentCount();
						lostTotal = cur->videoRtcp->packetsLostTotal();
					}
				}
				Say("@stats res=%dx%d fps=%d vDec=%d vFrames=%lld aPkts=%lld aBufMs=%d hw=%s remb=%llu rr=%llu nack=%llu lost=%u meta=%lld vqDrop=%lld kf=%lld hid=%lld",
					g.video_w.load(), g.video_h.load(), fps_now, g.decoded.load(),
					g.video_frames_rx.load(), g.audio_pkts_rx.load(), CurrentAudioBufMs(),
					g.hw_active ? "d3d11va" : "cpu",
					static_cast<unsigned long long>(rembSent),
					static_cast<unsigned long long>(rrSent),
					static_cast<unsigned long long>(nackSent),
					lostTotal,
					metaSent,
					g.vq_dropped.load(),
					g.corrupt_kf_reqs.load(),
					g.hidden_frames.load());
			}
		}

		MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
	}

	g.pad_thread_on = false;
	if (g.pad_thread.joinable()) g.pad_thread.join();
	StopActiveRtc();
	{
		std::lock_guard<std::mutex> hold(g.vq_lock);
		g.video_thread_on = false;
		g.vq.clear();
	}
	g.vq_cv.notify_all();
	if (g.video_thread.joinable()) g.video_thread.join();
	CloseAudio();
	CloseDecoder();
	{
		std::lock_guard<std::mutex> hold(g.draw_lock);
		Release(g.sw_tex);
		Release(g.last_back);
		Release(g.vproc);
		Release(g.venum);
		Release(g.vcontext);
		Release(g.vdevice);
		Release(g.font_big);
		Release(g.font);
		Release(g.dwrite);
		Release(g.d2d_context);
		Release(g.d2d_device);
		Release(g.d2d);
		Release(g.swap);
		Release(g.context);
		Release(g.device);
	}
	rtc::Cleanup();
	Say("@ended");
	return 0;
}

} // namespace

int main(int argc, char **argv)
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	rtc::InitLogger(rtc::LogLevel::Warning);
	rtc::Preload();

	if (argc >= 2 && strcmp(argv[1], "self-test") == 0)
		return RunSelfTest();
	if (argc >= 2 && strcmp(argv[1], "stream") == 0)
		return RunStream(argc - 2, argv + 2);

	std::fprintf(stderr, "Usage: mfgsm-xbox <self-test | stream <width> <height> <kbps> [name]>\n");
	return 2;
}
