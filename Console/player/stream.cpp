// stream.cpp - Console Link's stream (2026-11-16): a PS5 / PS4's picture, sound and controller over the home network,
// in a window of its own - which the app then hands to the frame-generation engine like any game's.
//   mfgsm-console stream <host> <ps5|ps4> <regist key hex> <morning base64> <width> <height> <fps> <kbit/s>
//                        <codec 0 H.264 | 1 H.265 | 2 H.265 HDR> <frame generation 0..3> [passcode] [name]
// The picture: libchiaki's video samples decoded by FFmpeg on the graphics card (D3D11VA, with software fallback),
// drawn into the window by D3D11's video processor. The sound: libchiaki's Opus decoder into the default speakers (WASAPI).
// The controller: native DualSense / DualSense Edge / DualShock 4 (USB & Bluetooth HID), XInput, or WinMM generic pads.
// The menu (F1, or PS+Options / Guide+Start): resolution, frame rate, bitrate, codec, and frame generation multiplier.
// F11 or Alt+Enter: full screen.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>
#include <deque>
#include <condition_variable>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <chiaki/session.h>
#include <chiaki/opusdecoder.h>
#include <chiaki/controller.h>
#include <chiaki/base64.h>
}

#include "player.h"
#include "pad.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

template <class T> static void Release(T *&p) { if (p) { p->Release(); p = nullptr; } }

namespace {

// ---- what the stream asks for (the app's Console Link settings), and the menu's choices of it

const int kWidths[] = { 1280, 1920 }, kHeights[] = { 720, 1080 };
const char *kCodecNames[] = { "H.264", "H.265", "H.265 HDR" };

struct Wanted
{
	int resolution = 1, fps = 60, bitrate = 0, codec = 1, fg = 1;
	int Bitrate() const { return bitrate > 0 ? bitrate : (resolution == 0 ? 10000 : 25000); }
};

struct Player
{
	// the console
	std::string host, name, passcode;
	bool ps5 = true;
	char regist_key[CHIAKI_SESSION_AUTH_SIZE] = {};
	uint8_t morning[0x10] = {};
	Wanted wanted, shown;           // shown: the menu's; wanted: what the stream runs at
	// window
	HWND window = nullptr;
	bool fullscreen = false;
	RECT windowed = {};
	// the card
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
	ID3D11Texture2D *sw_tex = nullptr;
	UINT sw_w = 0, sw_h = 0;
	DXGI_FORMAT sw_fmt = DXGI_FORMAT_UNKNOWN;
	std::vector<uint8_t> sw_staging;
	std::mutex draw_lock;
	// text on the picture (connecting, stall, quit reason)
	ID2D1Factory1 *d2d = nullptr;
	ID2D1Device *d2d_device = nullptr;
	ID2D1DeviceContext *d2d_context = nullptr;
	IDWriteFactory *dwrite = nullptr;
	IDWriteTextFormat *font = nullptr, *font_big = nullptr;
	std::string status = "Connecting...";
	// decoding
	std::mutex decode_lock;
	AVCodecContext *codec = nullptr;
	AVBufferRef *hw = nullptr;
	AVFrame *frame = nullptr;
	int codec_id = 0;
	std::atomic<int> decoded{0}, shown_frames{0};
	std::atomic<long long> last_frame_ms{0};
	std::atomic<bool> window_told{false};
	// sound & haptics
	IAudioClient *audio = nullptr;
	IAudioRenderClient *audio_out = nullptr;
	UINT32 audio_frames = 0, audio_channels = 2, audio_rate = 48000;
	std::mutex audio_lock;
	int audio_buffer_ms = 60;                // the user's audio buffer (Console Link setting, 20..200)
	std::atomic<bool> audio_reopen{false};   // the default speakers changed, or ours were lost
	std::vector<int16_t> audio_scratch;
	ChiakiOpusDecoder haptics_opus;
	bool haptics_inited = false;
	std::atomic<bool> haptics_up{false};
	std::atomic<uint32_t> haptics_channels{2};
	// the session
	ChiakiLog log;
	ChiakiSession session;
	ChiakiOpusDecoder opus;
	std::mutex session_lock;
	std::atomic<bool> session_up{false};
	std::atomic<bool> connected{false}, quitting{false}, reconnect{false};
	ChiakiControllerState pad_state = {};
	std::atomic<bool> pad_thread_on{false};
	std::thread pad_thread;
};

Player g;

long long NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- the card: device, window's swap chain, video processor

bool MakeDevice()
{
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
	const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2, D3D11_SDK_VERSION, &g.device, nullptr, &g.context))) return false;
	// (FFmpeg's decoder and this player's drawing share the device from two threads: the device keeps them apart.)
	ID3D10Multithread *mt = nullptr;
	if (SUCCEEDED(g.device->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void **>(&mt)))) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
	g.device->QueryInterface(__uuidof(ID3D11VideoDevice), reinterpret_cast<void **>(&g.vdevice));
	g.context->QueryInterface(__uuidof(ID3D11VideoContext), reinterpret_cast<void **>(&g.vcontext));
	if (!g.vdevice || !g.vcontext) return false;
	IDXGIDevice *dxgi = nullptr;
	IDXGIAdapter *adapter = nullptr;
	IDXGIFactory2 *factory = nullptr;
	g.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
	dxgi->GetAdapter(&adapter);
	adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory));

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
	// Direct2D on the same device, for connection / error text when no video frame is active.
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
	Release(factory); Release(adapter); Release(dxgi);
	return SUCCEEDED(made) && g.d2d_context && g.font;
}

bool EnsureProcessor(UINT in_w, UINT in_h, DXGI_FORMAT in_format, UINT out_w, UINT out_h)
{
	if (g.vproc && in_w == g.vin_w && in_h == g.vin_h && out_w == g.vout_w && out_h == g.vout_h && in_format == g.vin_format) return true;
	Release(g.vproc); Release(g.venum);
	D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
	cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
	cd.InputWidth = in_w; cd.InputHeight = in_h; cd.OutputWidth = out_w; cd.OutputHeight = out_h;
	cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
	if (FAILED(g.vdevice->CreateVideoProcessorEnumerator(&cd, &g.venum))) return false;
	if (FAILED(g.vdevice->CreateVideoProcessor(g.venum, 0, &g.vproc))) return false;
	g.vin_w = in_w; g.vin_h = in_h; g.vout_w = out_w; g.vout_h = out_h; g.vin_format = in_format;
	// (HDR10 from the PS5: its colours told as such; the window's picture stays 8-bit sRGB - the processor maps it.)
	ID3D11VideoContext1 *vc1 = nullptr;
	if (SUCCEEDED(g.vcontext->QueryInterface(__uuidof(ID3D11VideoContext1), reinterpret_cast<void **>(&vc1))))
	{
		vc1->VideoProcessorSetStreamColorSpace1(g.vproc, 0, in_format == DXGI_FORMAT_P010 ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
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
	const bool is_10bit = (fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P10LE);
	const bool is_yuv420 = (fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUV420P10LE);
	const bool is_nv12_or_p010 = (fmt == AV_PIX_FMT_NV12 || fmt == AV_PIX_FMT_P010LE);
	if (!is_yuv420 && !is_nv12_or_p010) return false;

	const UINT w = static_cast<UINT>(frame->width & ~1);
	const UINT h = static_cast<UINT>(frame->height & ~1);
	if (w == 0 || h == 0) return false;

	const DXGI_FORMAT dxgi_fmt = is_10bit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
	if (!g.sw_tex || g.sw_w != w || g.sw_h != h || g.sw_fmt != dxgi_fmt)
	{
		Release(g.sw_tex);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = w;
		td.Height = h;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = dxgi_fmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.sw_tex))) return false;
		g.sw_w = w; g.sw_h = h; g.sw_fmt = dxgi_fmt;
	}

	const UINT row_stride = is_10bit ? (w * 2) : w;
	const size_t y_bytes = static_cast<size_t>(row_stride) * h;
	const size_t uv_bytes = static_cast<size_t>(row_stride) * (h / 2);
	g.sw_staging.resize(y_bytes + uv_bytes);

	if (is_10bit)
	{
		uint16_t *dst_y = reinterpret_cast<uint16_t *>(g.sw_staging.data());
		uint16_t *dst_uv = reinterpret_cast<uint16_t *>(g.sw_staging.data() + y_bytes);
		if (fmt == AV_PIX_FMT_P010LE)
		{
			for (UINT y = 0; y < h; ++y)
				memcpy(dst_y + y * w, frame->data[0] + y * frame->linesize[0], row_stride);
			for (UINT y = 0; y < h / 2; ++y)
				memcpy(dst_uv + y * w, frame->data[1] + y * frame->linesize[1], row_stride);
		}
		else
		{
			for (UINT y = 0; y < h; ++y)
			{
				const uint16_t *src = reinterpret_cast<const uint16_t *>(frame->data[0] + y * frame->linesize[0]);
				uint16_t *dst = dst_y + y * w;
				for (UINT x = 0; x < w; ++x) dst[x] = static_cast<uint16_t>(src[x] << 6);
			}
			for (UINT y = 0; y < h / 2; ++y)
			{
				const uint16_t *src_u = reinterpret_cast<const uint16_t *>(frame->data[1] + y * frame->linesize[1]);
				const uint16_t *src_v = reinterpret_cast<const uint16_t *>(frame->data[2] + y * frame->linesize[2]);
				uint16_t *dst = dst_uv + y * w;
				for (UINT x = 0; x < w / 2; ++x)
				{
					dst[x * 2 + 0] = static_cast<uint16_t>(src_u[x] << 6);
					dst[x * 2 + 1] = static_cast<uint16_t>(src_v[x] << 6);
				}
			}
		}
	}
	else
	{
		uint8_t *dst_y = g.sw_staging.data();
		uint8_t *dst_uv = g.sw_staging.data() + y_bytes;
		for (UINT y = 0; y < h; ++y)
			memcpy(dst_y + y * w, frame->data[0] + y * frame->linesize[0], w);
		if (fmt == AV_PIX_FMT_NV12)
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
	}

	g.context->UpdateSubresource(g.sw_tex, 0, nullptr, g.sw_staging.data(), row_stride, 0);
	tex_out = g.sw_tex;
	tex_w_out = w;
	tex_h_out = h;
	fmt_out = dxgi_fmt;
	return true;
}

// ---- words on the picture (connecting / disconnect only; skipped during normal video playback)

void DrawText(const std::wstring &text, float x, float y, float w, float h, IDWriteTextFormat *font, D2D1::ColorF colour)
{
	ID2D1SolidColorBrush *brush = nullptr;
	g.d2d_context->CreateSolidColorBrush(colour, &brush);
	if (brush)
	{
		font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
		font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		g.d2d_context->DrawText(text.c_str(), static_cast<UINT32>(text.size()), font, D2D1::RectF(x, y, x + w, y + h), brush);
		brush->Release();
	}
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

// 1.1.6: the window's few words in the app's language. The app hands them over in the environment (ConsoleLink.fs, stream);
// without them - a test, an older app - English.
std::string Said(const wchar_t *name, const std::string &english)
{
	const wchar_t *said = _wgetenv(name);
	const int len = said && said[0] ? WideCharToMultiByte(CP_UTF8, 0, said, -1, nullptr, 0, nullptr, nullptr) : 0;
	if (len <= 1) return english;
	std::string out(static_cast<size_t>(len), '\0');
	WideCharToMultiByte(CP_UTF8, 0, said, -1, &out[0], len, nullptr, nullptr);
	out.resize(static_cast<size_t>(len) - 1);
	return out;
}

const std::string &WaitingWords()
{
	static const std::string words = Said(L"MFGSM_SAY_WAITING", "Waiting for video...");
	return words;
}

void DrawOverlay(UINT w, UINT h)
{
	const float fw = static_cast<float>(w), fh = static_cast<float>(h);
	if (!g.status.empty())
		DrawText(Wide(g.status), 24.0f, fh / 2.0f - 30.0f, std::max(10.0f, fw - 48.0f), 60.0f, g.font_big, D2D1::ColorF(1, 1, 1, 0.92f));
}

// One picture to the window: the decoded frame (or last good frame copy, or black before first frame), words if idle.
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
				Release(in); Release(out);
			}
			// Keep a GPU-to-GPU copy of the latest good picture (zero D3D11VA surface retention).
			if (!g.last_back || g.last_back_w != sd.Width || g.last_back_h != sd.Height)
			{
				Release(g.last_back);
				D3D11_TEXTURE2D_DESC ld = {};
				ld.Width = sd.Width; ld.Height = sd.Height;
				ld.MipLevels = 1; ld.ArraySize = 1;
				ld.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
				ld.SampleDesc.Count = 1;
				ld.Usage = D3D11_USAGE_DEFAULT;
				if (SUCCEEDED(g.device->CreateTexture2D(&ld, nullptr, &g.last_back)))
				{
					g.last_back_w = sd.Width; g.last_back_h = sd.Height;
				}
			}
			if (g.last_back) g.context->CopyResource(g.last_back, back);
			if (!g.window_told.exchange(true))
				Say("@window %llu", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g.window)));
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

	const bool show_overlay = !g.connected || g.decoded == 0 || (NowMs() - g.last_frame_ms > 3000);
	if (show_overlay && !g.status.empty())
	{
		IDXGISurface *surface = nullptr;
		back->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void **>(&surface));
		ID2D1Bitmap1 *target = nullptr;
		if (surface)
		{
			const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
			                                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
			g.d2d_context->CreateBitmapFromDxgiSurface(surface, &bp, &target);
		}
		if (target)
		{
			g.d2d_context->SetTarget(target);
			g.d2d_context->BeginDraw();
			DrawOverlay(sd.Width, sd.Height);
			g.d2d_context->EndDraw();
			g.d2d_context->SetTarget(nullptr);
		}
		Release(target); Release(surface);
	}
	Release(back);
	const UINT present_flags = g.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
	g.swap->Present(0, present_flags);
	++g.shown_frames;
}

// ---- decoding (FFmpeg, D3D11VA primary + CPU YUV fallback)

AVPixelFormat PickFormat(AVCodecContext *, const AVPixelFormat *formats)
{
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; ++f)
		if (*f == AV_PIX_FMT_D3D11) return *f;
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; ++f)
		if (*f == AV_PIX_FMT_NV12 || *f == AV_PIX_FMT_P010LE || *f == AV_PIX_FMT_YUV420P || *f == AV_PIX_FMT_YUV420P10LE)
			return *f;
	return AV_PIX_FMT_NONE;
}

void CloseDecoder()
{
	std::lock_guard<std::mutex> hold(g.decode_lock);
	if (g.codec) avcodec_free_context(&g.codec);
	if (g.hw) av_buffer_unref(&g.hw);
	if (g.frame) av_frame_free(&g.frame);
	g.codec_id = 0;
}

bool OpenDecoder(int codec)
{
	CloseDecoder();
	std::lock_guard<std::mutex> hold(g.decode_lock);
	const AVCodecID id = codec == 0 ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC;
	const AVCodec *c = avcodec_find_decoder(id);
	if (!c) return false;
	g.codec = avcodec_alloc_context3(c);
	if (!g.codec) return false;
	g.hw = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	if (g.hw)
	{
		AVD3D11VADeviceContext *hwd = reinterpret_cast<AVD3D11VADeviceContext *>(reinterpret_cast<AVHWDeviceContext *>(g.hw->data)->hwctx);
		hwd->device = g.device; g.device->AddRef();
		hwd->device_context = g.context; g.context->AddRef();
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
	g.codec_id = codec == 0 ? 1 : 2;
	return true;
}

// 1.1.3 (issue #126): libchiaki calls VideoSample on its network thread. Decoding and presenting there (several
// ms with frame generation on the same card) left the socket unread: packets were lost, the congestion reports
// told the console, and the console lowered its bitrate (24 of 50 Mbit/s); audio, on the same thread, came in
// bursts and crackled. The network thread now only queues the packet; this thread decodes and presents.
struct VideoQueue
{
	std::mutex lock;
	std::condition_variable wake;
	std::deque<std::vector<uint8_t>> packets;
	bool on = false;
	std::thread thread;
	std::atomic<bool> failed{false};   // a packet did not decode: the next VideoSample asks for a key frame
} vq;

bool DecodePacket(const uint8_t *buf, size_t size, bool show);

void VideoThread()
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	for (;;)
	{
		std::vector<uint8_t> data;
		size_t behind = 0;
		{
			std::unique_lock<std::mutex> hold(vq.lock);
			vq.wake.wait(hold, [] { return !vq.on || !vq.packets.empty(); });
			if (!vq.on) return;
			data = std::move(vq.packets.front());
			vq.packets.pop_front();
			behind = vq.packets.size();
		}
		// Behind by 3 or more: decode (every picture is needed as a reference) but show only the newest.
		if (!DecodePacket(data.data(), data.size(), behind < 3)) vq.failed = true;
	}
}

void StartVideoThread()
{
	std::lock_guard<std::mutex> hold(vq.lock);
	if (vq.on) return;
	vq.packets.clear();
	vq.failed = false;
	vq.on = true;
	vq.thread = std::thread(VideoThread);
}

void StopVideoThread()
{
	{
		std::lock_guard<std::mutex> hold(vq.lock);
		if (!vq.on) return;
		vq.on = false;
		vq.packets.clear();
	}
	vq.wake.notify_all();
	if (vq.thread.joinable()) vq.thread.join();
}

bool VideoSample(uint8_t *buf, size_t size, int32_t frames_lost, bool recovered, void *)
{
	(void)frames_lost; (void)recovered;
	if (!buf || size == 0) return true;
	{
		std::lock_guard<std::mutex> hold(vq.lock);
		if (!vq.on) return DecodePacket(buf, size, true);
		if (vq.packets.size() >= 120)
		{
			// Two seconds behind (the card stalled): start again from a key frame rather than play the past.
			vq.packets.clear();
			vq.failed = false;
			return false;
		}
		vq.packets.emplace_back(buf, buf + size);   // (DecodePacket copies it into a padded AVPacket)
	}
	vq.wake.notify_one();
	return !vq.failed.exchange(false);
}

bool DecodePacket(const uint8_t *buf, size_t size, bool show)
{
	AVPacket *packet = av_packet_alloc();
	if (!packet || av_new_packet(packet, static_cast<int>(size)) < 0)
	{
		av_packet_free(&packet);
		return false;
	}
	memcpy(packet->data, buf, size);
	bool send_ok = false;
	{
		std::lock_guard<std::mutex> hold(g.decode_lock);
		if (g.codec)
		{
			send_ok = avcodec_send_packet(g.codec, packet) >= 0;
			if (send_ok)
				while (avcodec_receive_frame(g.codec, g.frame) >= 0)
				{
					++g.decoded;
					g.last_frame_ms = NowMs();
					if (g.connected && g.status == WaitingWords()) g.status.clear();
					if (show) Present(g.frame);
					av_frame_unref(g.frame);
				}
		}
	}
	av_packet_free(&packet);
	return send_ok;
}

// ---- sound (WASAPI, default speakers) & DualSense haptics audio envelope

void CloseAudio()
{
	std::lock_guard<std::mutex> hold(g.audio_lock);
	if (g.audio) g.audio->Stop();
	Release(g.audio_out);
	Release(g.audio);
}

// 1.1.3 (issue #126): the old writer kept at most 40 ms and threw whole packets away above it, and had nothing
// to play when one came late. The console's clock and the PC's never run at exactly the same speed, so every
// 10-20 s the backlog reached an edge: a dropped packet or an empty buffer, a crackle. Now:
//  - the buffer holds the user's target (Console Link "Audio buffer", 60 ms by default);
//  - a small drift is absorbed by stretching or squeezing a packet by 1% (not audible), never by dropping it;
//  - after a real gap the buffer is refilled with silence to the target once, instead of crackling on;
//  - when Windows' default speakers change (a headset plugged in, the pad's USB audio), or ours are lost,
//    the sound moves to the new speakers instead of dying until the stream restarts.

struct SpeakerWatch : IMMNotificationClient
{
	LONG refs = 1;
	ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
	ULONG STDMETHODCALLTYPE Release() override { const LONG r = InterlockedDecrement(&refs); return static_cast<ULONG>(r); }
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **out) override
	{
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) { *out = static_cast<IMMNotificationClient *>(this); AddRef(); return S_OK; }
		*out = nullptr;
		return E_NOINTERFACE;
	}
	HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
	{
		if (flow == eRender && role == eConsole) g.audio_reopen = true;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};
SpeakerWatch g_speaker_watch;            // static: lives as long as the process, never deleted
IMMDeviceEnumerator *g_speaker_devices = nullptr;

void WatchSpeakers()
{
	if (g_speaker_devices) return;
	if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&g_speaker_devices))))
		g_speaker_devices->RegisterEndpointNotificationCallback(&g_speaker_watch);
}

// (under audio_lock)
void OpenSpeakersLocked(uint32_t channels, uint32_t rate)
{
	if (g.audio) g.audio->Stop();
	Release(g.audio_out); Release(g.audio);
	g.audio_frames = 0;
	if (channels == 0 || rate == 0) return;
	IMMDeviceEnumerator *devices = nullptr;
	IMMDevice *speakers = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&devices)))) return;
	devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers);
	if (speakers) speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&g.audio));
	if (g.audio)
	{
		WAVEFORMATEX wf = {};
		wf.wFormatTag = WAVE_FORMAT_PCM;
		wf.nChannels = static_cast<WORD>(channels);
		wf.nSamplesPerSec = rate;
		wf.wBitsPerSample = 16;
		wf.nBlockAlign = static_cast<WORD>(channels * 2);
		wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
		// Room for the target plus a Wi-Fi burst on top of it (target + 150 ms).
		const REFERENCE_TIME span = static_cast<REFERENCE_TIME>(g.audio_buffer_ms + 150) * 10000;
		if (SUCCEEDED(g.audio->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, span, 0, &wf, nullptr)))
		{
			g.audio->GetBufferSize(&g.audio_frames);
			g.audio->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void **>(&g.audio_out));
			g.audio->Start();
		}
		else Release(g.audio);
	}
	g.audio_channels = channels;
	g.audio_rate = rate;
	Release(speakers); Release(devices);
}

void AudioSettings(uint32_t channels, uint32_t rate, void *)
{
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	WatchSpeakers();
	std::lock_guard<std::mutex> hold(g.audio_lock);
	g.audio_reopen = false;
	OpenSpeakersLocked(channels, rate);
}

// Writes n frames of silence (under audio_lock).
void WriteSilenceLocked(UINT32 n)
{
	BYTE *data = nullptr;
	if (n > 0 && SUCCEEDED(g.audio_out->GetBuffer(n, &data))) g.audio_out->ReleaseBuffer(n, AUDCLNT_BUFFERFLAGS_SILENT);
}

void AudioFrame(int16_t *buf, size_t samples, void *)
{
	std::lock_guard<std::mutex> hold(g.audio_lock);
	if (!buf || samples == 0) return;
	if (g.audio_reopen.exchange(false))
	{
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		OpenSpeakersLocked(g.audio_channels, g.audio_rate);
	}
	if (!g.audio || !g.audio_out) return;
	UINT32 padding = 0;
	const HRESULT got = g.audio->GetCurrentPadding(&padding);
	if (got == AUDCLNT_E_DEVICE_INVALIDATED || got == AUDCLNT_E_SERVICE_NOT_RUNNING) { g.audio_reopen = true; return; }
	if (FAILED(got) || padding >= g.audio_frames) return;

	const UINT32 ch = std::max<UINT32>(1, g.audio_channels);
	const UINT32 ms = std::max<UINT32>(1, g.audio_rate / 1000);
	const UINT32 target = std::min<UINT32>(static_cast<UINT32>(g.audio_buffer_ms) * ms, g.audio_frames / 2);
	const UINT32 in_n = static_cast<UINT32>(samples);

	// A real gap (the buffer ran dry, or the stream just started): fill to the target once, with silence.
	if (padding < ms * 2 && target > in_n)
	{
		const UINT32 fill = std::min<UINT32>(target - in_n, g.audio_frames - padding - in_n);
		WriteSilenceLocked(fill);
		padding += fill;
	}
	// Far over the target (a burst after a stall): drop this packet whole, the old way, so the delay comes back.
	if (padding > target + ms * 80) return;

	// Close to the target: squeeze by 1% when above it, stretch by 1% when below it.
	UINT32 out_n = in_n;
	if (padding > target + ms * 15) out_n = in_n - std::max<UINT32>(1, in_n / 100);
	else if (padding + ms * 15 < target) out_n = in_n + std::max<UINT32>(1, in_n / 100);
	if (out_n > g.audio_frames - padding) return;

	const int16_t *src = buf;
	if (out_n != in_n)
	{
		g.audio_scratch.resize(static_cast<size_t>(out_n) * ch);
		const double step = out_n > 1 ? static_cast<double>(in_n - 1) / static_cast<double>(out_n - 1) : 0.0;
		for (UINT32 i = 0; i < out_n; ++i)
		{
			const double at = i * step;
			const UINT32 a = std::min<UINT32>(static_cast<UINT32>(at), in_n - 1);
			const UINT32 b = std::min<UINT32>(a + 1, in_n - 1);
			const double t = at - a;
			for (UINT32 c = 0; c < ch; ++c)
				g.audio_scratch[static_cast<size_t>(i) * ch + c] = static_cast<int16_t>(std::lround(buf[a * ch + c] * (1.0 - t) + buf[b * ch + c] * t));
		}
		src = g.audio_scratch.data();
	}
	BYTE *data = nullptr;
	const HRESULT got_buf = g.audio_out->GetBuffer(out_n, &data);
	if (SUCCEEDED(got_buf))
	{
		memcpy(data, src, static_cast<size_t>(out_n) * ch * 2);
		g.audio_out->ReleaseBuffer(out_n, 0);
	}
	else if (got_buf == AUDCLNT_E_DEVICE_INVALIDATED) g.audio_reopen = true;
}

void HapticsSettings(uint32_t channels, uint32_t, void *)
{
	g.haptics_channels = channels > 0 ? channels : 2;
}

void HapticsFrame(int16_t *buf, size_t samples, void *)
{
	if (!g.haptics_up || !buf || samples == 0) return;
	const uint32_t ch = std::max<uint32_t>(1, g.haptics_channels.load());
	double sum_l = 0.0, sum_r = 0.0;
	for (size_t i = 0; i < samples; ++i)
	{
		const double l = static_cast<double>(buf[i * ch]) / 32768.0;
		const double r = ch > 1 ? static_cast<double>(buf[i * ch + 1]) / 32768.0 : l;
		sum_l += l * l;
		sum_r += r * r;
	}
	const double rms_l = std::sqrt(sum_l / static_cast<double>(samples));
	const double rms_r = std::sqrt(sum_r / static_cast<double>(samples));
	const uint8_t ml = static_cast<uint8_t>(std::clamp(rms_l * 255.0 * 1.4, 0.0, 255.0));
	const uint8_t mr = static_cast<uint8_t>(std::clamp(rms_r * 255.0 * 1.4, 0.0, 255.0));
	static std::atomic<int> zero_streak{0};
	if (ml == 0 && mr == 0)
	{
		if (++zero_streak > 2) return;
	}
	else zero_streak = 0;
	PadSetRumble(ml, mr);
}

// ---- unified controller loop (DualSense USB/BT, DualShock 4 USB/BT, XInput, WinMM)

void MenuKey(int key);      // below

void PadLoop()
{
	PadInit();
	chiaki_controller_state_set_idle(&g.pad_state);
	while (g.pad_thread_on)
	{
		ChiakiControllerState s = {};
		bool menu_combo = false;
		PadKind active_kind = PadKind::None;
		if (PadPoll(s, menu_combo, active_kind))
		{
			if (menu_combo) MenuKey(VK_F1);
			std::lock_guard<std::mutex> hold(g.session_lock);
			if (g.session_up && g.connected && !chiaki_controller_state_equals(&s, &g.pad_state))
			{
				g.pad_state = s;
				chiaki_session_set_controller_state(&g.session, &s);
			}
		}
		Sleep(4);       // ~250 Hz controller polling
	}
	PadShutdown();
}

// ---- the session

void SessionEvent(ChiakiEvent *event, void *)
{
	switch (event->type)
	{
	case CHIAKI_EVENT_CONNECTED:
		g.connected = true;
		g.status = "";
		Say("@connected");
		break;
	case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
		if (!g.passcode.empty() && !event->login_pin_request.pin_incorrect)
			chiaki_session_set_login_pin(&g.session, reinterpret_cast<const uint8_t *>(g.passcode.c_str()), g.passcode.size());
		else
		{
			g.status = Said(L"MFGSM_SAY_PASSCODE", "The console asks for your login passcode - set it in Console Link");
			Say("@passcode");
		}
		break;
	case CHIAKI_EVENT_RUMBLE:
		PadSetRumble(event->rumble.left, event->rumble.right);
		break;
	case CHIAKI_EVENT_TRIGGER_EFFECTS:
		PadSetTriggerEffects(event->trigger_effects.type_left, event->trigger_effects.left,
		                     event->trigger_effects.type_right, event->trigger_effects.right);
		break;
	case CHIAKI_EVENT_LED_COLOR:
		PadSetLed(event->led_state[0], event->led_state[1], event->led_state[2]);
		break;
	case CHIAKI_EVENT_QUIT:
		g.connected = false;
		if (!g.reconnect)
		{
			g.status = std::string("Disconnected: ") + chiaki_quit_reason_string(event->quit.reason);
			Say("@quit %s", chiaki_quit_reason_string(event->quit.reason));
			if (!chiaki_quit_reason_is_error(event->quit.reason)) { g.quitting = true; PostMessageW(g.window, WM_CLOSE, 0, 0); }
		}
		break;
	default:
		break;
	}
}

bool StartSession()
{
	ChiakiConnectInfo info = {};
	info.ps5 = g.ps5;
	info.host = g.host.c_str();
	memcpy(info.regist_key, g.regist_key, sizeof(info.regist_key));
	memcpy(info.morning, g.morning, sizeof(info.morning));
	Wanted &w = g.wanted;
	w.resolution = std::clamp(w.resolution, 0, 1);
	info.video_profile.width = kWidths[w.resolution];
	info.video_profile.height = kHeights[w.resolution];
	info.video_profile.max_fps = static_cast<unsigned>(w.fps);
	info.video_profile.bitrate = static_cast<unsigned>(w.Bitrate());
	info.video_profile.codec = g.ps5 ? static_cast<ChiakiCodec>(w.codec) : CHIAKI_CODEC_H264;
	info.video_profile_auto_downgrade = true;
	info.enable_keyboard = false;
	info.enable_dualsense = g.ps5 && PadHasDualSense();
	info.audio_video_disabled = CHIAKI_NONE_DISABLED;
	info.auto_regist = false;
	info.holepunch_session = nullptr;
	info.rudp_sock = nullptr;
	info.packet_loss_max = 0.05;
	info.enable_idr_on_fec_failure = true;
	if (!OpenDecoder(info.video_profile.codec == CHIAKI_CODEC_H264 ? 0 : 1)) { Say("@error the graphics card cannot decode this codec"); return false; }
	StartVideoThread();
	if (chiaki_session_init(&g.session, &info, &g.log) != CHIAKI_ERR_SUCCESS) { Say("@error the session could not be made"); return false; }
	chiaki_session_set_event_cb(&g.session, SessionEvent, nullptr);
	chiaki_session_set_video_sample_cb(&g.session, VideoSample, nullptr);
	chiaki_opus_decoder_init(&g.opus, &g.log);
	chiaki_opus_decoder_set_cb(&g.opus, AudioSettings, AudioFrame, nullptr);
	ChiakiAudioSink sink;
	chiaki_opus_decoder_get_sink(&g.opus, &sink);
	chiaki_session_set_audio_sink(&g.session, &sink);
	if (info.enable_dualsense)
	{
		chiaki_opus_decoder_init(&g.haptics_opus, &g.log);
		chiaki_opus_decoder_set_cb(&g.haptics_opus, HapticsSettings, HapticsFrame, nullptr);
		ChiakiAudioSink hsink;
		chiaki_opus_decoder_get_sink(&g.haptics_opus, &hsink);
		chiaki_session_set_haptics_sink(&g.session, &hsink);
		g.haptics_inited = true;
		g.haptics_up = true;
	}
	{
		std::lock_guard<std::mutex> hold(g.session_lock);
		g.session_up = true;
	}
	g.status = Said(L"MFGSM_SAY_CONNECTING", "Connecting to " + g.name + "...");
	Say("@stream %dx%d %d FPS %d kbit/s %s", info.video_profile.width, info.video_profile.height, w.fps, w.Bitrate(), kCodecNames[w.codec]);
	return chiaki_session_start(&g.session) == CHIAKI_ERR_SUCCESS;
}

void StopSession()
{
	bool was_up = false;
	{
		std::lock_guard<std::mutex> hold(g.session_lock);
		was_up = g.session_up.exchange(false);
	}
	if (!was_up) return;
	g.connected = false;
	g.haptics_up = false;
	chiaki_session_stop(&g.session);
	chiaki_session_join(&g.session);
	StopVideoThread();
	chiaki_session_fini(&g.session);
	chiaki_opus_decoder_fini(&g.opus);
	if (g.haptics_inited)
	{
		chiaki_opus_decoder_fini(&g.haptics_opus);
		g.haptics_inited = false;
	}
	CloseAudio();
	CloseDecoder();
}

// ---- the menu & window controls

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

void AppLoop()
{
	char line[1024];
	while (!g.quitting && fgets(line, sizeof(line), stdin))
	{
		// (1.1.6: why the stream ended, in the app's language - the app's answer to "@quit".)
		if (strncmp(line, "status ", 7) == 0)
		{
			std::string words(line + 7);
			while (!words.empty() && (words.back() == '\n' || words.back() == '\r')) words.pop_back();
			if (!g.connected) g.status = words;
			continue;
		}
		int r = 0, f = 60, b = 0, c = 0;
		if (sscanf_s(line, "quality %d %d %d %d", &r, &f, &b, &c) == 4)
		{
			g.wanted.resolution = std::clamp(r, 0, 1);
			g.wanted.fps = f == 30 ? 30 : 60;
			g.wanted.bitrate = std::max(0, b);
			g.wanted.codec = g.ps5 ? std::clamp(c, 0, 2) : 0;
			g.reconnect = true;
		}
		else if (strncmp(line, "front", 5) == 0) PostMessageW(g.window, WM_APP + 1, 0, 0);
		else if (strncmp(line, "quit", 4) == 0) { g.quitting = true; PostMessageW(g.window, WM_CLOSE, 0, 0); }
	}
}

void ToggleFullscreen()
{
	if (!g.fullscreen)
	{
		GetWindowRect(g.window, &g.windowed);
		MONITORINFO mi = { sizeof(mi) };
		GetMonitorInfoW(MonitorFromWindow(g.window, MONITOR_DEFAULTTONEAREST), &mi);
		SetWindowLongW(g.window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
		SetWindowPos(g.window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
	}
	else
	{
		SetWindowLongW(g.window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
		SetWindowPos(g.window, nullptr, g.windowed.left, g.windowed.top, g.windowed.right - g.windowed.left, g.windowed.bottom - g.windowed.top, SWP_FRAMECHANGED | SWP_NOZORDER);
	}
	g.fullscreen = !g.fullscreen;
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
	case WM_APP + 1:        // (the app: back to the game)
		if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
		SetForegroundWindow(hwnd);
		return 0;
	case WM_PAINT:
	{
		PAINTSTRUCT ps;
		BeginPaint(hwnd, &ps);
		EndPaint(hwnd, &ps);
		if (g.decoded > 0) Present(nullptr);
		return 0;
	}
	case WM_SIZE:
		if (g.swap && wp != SIZE_MINIMIZED)
		{
			std::lock_guard<std::mutex> hold(g.draw_lock);
			Release(g.vproc); Release(g.venum);
			Release(g.last_back);
			g.last_back_w = g.last_back_h = 0;
			g.vout_w = g.vout_h = 0;
			g.swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, g.allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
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

// Tests only (MFGSM_CONSOLE_FILE=<a .h264 / .hevc elementary stream>)
std::thread g_file_thread;
bool StartFile(const char *path)
{
	FILE *file = fopen(path, "rb");
	if (!file) { Say("@error no file %s", path); return false; }
	std::vector<uint8_t> data;
	uint8_t chunk[65536];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), file)) > 0) data.insert(data.end(), chunk, chunk + n);
	fclose(file);
	const bool hevc = strstr(path, ".hevc") || strstr(path, ".h265") || strstr(path, ".265");
	if (!OpenDecoder(hevc ? 1 : 0)) { Say("@error the graphics card cannot decode this codec"); return false; }
	StartVideoThread();
	g.connected = true;
	g.status = "";
	Say("@connected");
	timeBeginPeriod(1);
	g_file_thread = std::thread([data = std::move(data), hevc]() mutable {
		const AVCodecID id = hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
		while (!g.quitting)
		{
			AVCodecParserContext *parser = av_parser_init(id);
			AVCodecContext *pc = avcodec_alloc_context3(avcodec_find_decoder(id));
			size_t at = 0;
			while (!g.quitting && at < data.size())
			{
				uint8_t *out = nullptr;
				int out_size = 0;
				const int used = av_parser_parse2(parser, pc, &out, &out_size, data.data() + at, static_cast<int>(std::min<size_t>(4096, data.size() - at)), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
				at += static_cast<size_t>(used);
				if (out_size > 0)
				{
					std::vector<uint8_t> packet(out, out + out_size);
					packet.resize(packet.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
					VideoSample(packet.data(), static_cast<size_t>(out_size), 0, false, nullptr);
					Sleep(1000 / g.wanted.fps);
				}
			}
			av_parser_close(parser);
			avcodec_free_context(&pc);
		}
	});
	return true;
}

} // namespace

int Stream(int argc, char **argv)
{
	if (argc < 10)
	{
		Say("@error stream <host> <ps5|ps4> <regist key hex> <morning b64> <width> <height> <fps> <kbit/s> <codec> [fg] [passcode] [name] [audio buffer ms]");
		return 2;
	}
	g.host = argv[0];
	g.ps5 = strcmp(argv[1], "ps4") != 0;
	if (!RegistKeyFromHex(argv[2], g.regist_key)) { Say("@error regist key"); return 2; }
	size_t morning_size = sizeof(g.morning);
	if (chiaki_base64_decode(argv[3], strlen(argv[3]), g.morning, &morning_size) != CHIAKI_ERR_SUCCESS || morning_size != sizeof(g.morning)) { Say("@error morning"); return 2; }
	const int height = atoi(argv[5]);
	g.wanted.resolution = height >= 1080 ? 1 : 0;
	g.wanted.fps = atoi(argv[6]) == 30 ? 30 : 60;
	g.wanted.bitrate = std::max(0, atoi(argv[7]));
	g.wanted.codec = std::clamp(atoi(argv[8]), 0, 2);
	g.wanted.fg = argc > 9 ? std::clamp(atoi(argv[9]), 0, 3) : 1;
	g.passcode = argc > 10 ? argv[10] : "";
	g.name = argc > 11 && argv[11][0] ? argv[11] : (g.ps5 ? "PS5" : "PS4");
	if (argc > 12) g.audio_buffer_ms = std::clamp(atoi(argv[12]), 20, 200);
	if (!g.ps5) { g.wanted.codec = 0; }
	g.shown = g.wanted;

	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	struct TimerResGuard { TimerResGuard() { timeBeginPeriod(1); } ~TimerResGuard() { timeEndPeriod(1); } } timer_guard;
	WNDCLASSEXW wc = { sizeof(wc) };
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
	wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
	wc.lpszClassName = L"MfgsmConsoleLink";
	wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
	RegisterClassExW(&wc);
	const std::wstring title = L"Console Link - " + Wide(g.name);
	RECT wa = { 0, 0, 1920, 1080 };
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
	RECT r = { 0, 0, 1280, 720 };
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	const int ww = r.right - r.left, wh = r.bottom - r.top;
	const int wx = wa.left + std::max<int>(0, ((wa.right - wa.left) - ww) / 2);
	const int wy = wa.top + std::max<int>(0, ((wa.bottom - wa.top) - wh) / 2);
	g.window = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW, wx, wy, ww, wh, nullptr, nullptr, wc.hInstance, nullptr);
	ShowWindow(g.window, SW_SHOW);
	ToggleFullscreen();
	if (!MakeDevice()) { Say("@error the graphics card could not be set up"); return 3; }
	MakeLog(&g.log);
	const char *test_file = getenv("MFGSM_CONSOLE_FILE");
	if (test_file ? !StartFile(test_file) : !StartSession()) return 4;
	g.pad_thread_on = true;
	g.pad_thread = std::thread(PadLoop);
	std::thread(AppLoop).detach();

	long long last_tick = NowMs();
	long long last_idle_draw = 0;
	int decoded_before = 0, shown_before = 0;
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
		if (g.reconnect)
		{
			StopSession();
			g.reconnect = false;
			if (!StartSession()) break;
		}
		const long long now = NowMs();
		if ((!g.connected || g.decoded == 0) && now - last_idle_draw >= 200)
		{
			Present(nullptr);
			last_idle_draw = now;
		}
		else if (g.connected && g.decoded > 0 && now - g.last_frame_ms > 3000 && now - last_idle_draw >= 500)
		{
			if (g.status.empty()) g.status = WaitingWords();
			Present(nullptr);
			last_idle_draw = now;
		}
		if (now - last_tick >= 1000)
		{
			Say("@fps %d %d", g.decoded - decoded_before, g.shown_frames - shown_before);
			decoded_before = g.decoded; shown_before = g.shown_frames;
			last_tick = now;
		}
		MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
	}
	g.pad_thread_on = false;
	if (g.pad_thread.joinable()) g.pad_thread.join();
	if (g_file_thread.joinable()) g_file_thread.join();
	StopSession();
	StopVideoThread();
	CloseAudio();
	CloseDecoder();
	{
		std::lock_guard<std::mutex> hold(g.draw_lock);
		Release(g.sw_tex);
		Release(g.last_back);
		Release(g.vproc); Release(g.venum);
		Release(g.vcontext); Release(g.vdevice);
		Release(g.font_big); Release(g.font); Release(g.dwrite);
		Release(g.d2d_context); Release(g.d2d_device); Release(g.d2d);
		Release(g.swap); Release(g.context); Release(g.device);
	}
	Say("@ended");
	return 0;
}
