#include "maxine-backend.hpp"

#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <windows.h>
#include <d3d11.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

namespace {

// NvCVImage is 64 bytes in the SDK ABI; we only pass pointers around.
struct alignas(8) NvImage {
	// NvCVImage is 64 bytes on x64 in the 0.7.6 and 1.3 SDKs.
	unsigned char bytes[64];
};

using Status = int;

struct Api {
	HMODULE vfx = nullptr;
	HMODULE img = nullptr;
	HMODULE ngx = nullptr;

	Status(__cdecl *create_effect)(const char *, void **) = nullptr;
	Status(__cdecl *set_image)(void *, const char *, void *) = nullptr;
	Status(__cdecl *set_u32)(void *, const char *, unsigned) = nullptr;
	Status(__cdecl *set_string)(void *, const char *, const char *) = nullptr;
	Status(__cdecl *set_stream)(void *, const char *, void *) = nullptr;
	Status(__cdecl *load)(void *) = nullptr;
	Status(__cdecl *run)(void *, int) = nullptr;
	Status(__cdecl *destroy_effect)(void *) = nullptr;
	Status(__cdecl *stream_create)(void **) = nullptr;
	Status(__cdecl *stream_sync)(void *) = nullptr;
	Status(__cdecl *stream_destroy)(void *) = nullptr;
	Status(__cdecl *get_version)(unsigned *) = nullptr;

	Status(__cdecl *img_create)(unsigned, unsigned, int, int, unsigned,
				    unsigned, unsigned, NvImage **) = nullptr;
	Status(__cdecl *img_transfer)(const NvImage *, NvImage *, float,
				      void *, NvImage *) = nullptr;
	Status(__cdecl *img_from_d3d11)(NvImage *, ID3D11Texture2D *) = nullptr;
	Status(__cdecl *img_map)(NvImage *, void *) = nullptr;
	Status(__cdecl *img_unmap)(NvImage *, void *) = nullptr;
	void(__cdecl *img_dealloc)(NvImage *) = nullptr;
	void(__cdecl *img_destroy)(NvImage *) = nullptr;
};

enum Formats {
	NVCV_BGR = 5,
	NVCV_RGBA = 6,
	NVCV_U8 = 1,
	NVCV_F32 = 7,
	NVCV_CHUNKY = 0,
	NVCV_PLANAR = 1,
	NVCV_GPU = 1,
};

enum Variant {
	VARIANT_NONE = 0,
	VARIANT_VSR = 1,
	VARIANT_SUPERRES = 2,
};

struct State {
	bool loaded = false;
	bool failed = false;
	int preferred_mode = 0;
	int loaded_mode = -1;
	int retry_wait = 0;
	Api api;

	Variant variant = VARIANT_NONE;
	bool local_runtime = false;
	char core_dir[MAX_PATH] = {0};
	char model_dir[MAX_PATH] = {0};
	unsigned version = 0;

	void *effect = nullptr;
	void *stream = nullptr;
	NvImage *gpu_in = nullptr;
	NvImage *gpu_out = nullptr;
	NvImage *convert_out = nullptr;

	struct gs_texture *in_texture = nullptr;
	struct gs_texture *out_texture = nullptr;
	struct gs_texture *draw_texture = nullptr;
	ID3D11Texture2D *in_d3d = nullptr;
	ID3D11Texture2D *out_d3d = nullptr;

	NvImage wrap_in = {};
	NvImage wrap_out = {};
	bool wrap_in_valid = false;
	bool wrap_out_valid = false;

	uint32_t in_width = 0;
	uint32_t in_height = 0;
	uint32_t out_width = 0;
	uint32_t out_height = 0;
};

State g_state;

wchar_t *utf8_to_wide(const char *text)
{
	size_t len = strlen(text) + 1;
	auto *wide = static_cast<wchar_t *>(bmalloc(sizeof(wchar_t) * len));
	if (!wide)
		return nullptr;
	MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, (int)len);
	return wide;
}

bool file_exists(const char *path)
{
	DWORD attr = GetFileAttributesA(path);
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

void join_path(char *out, size_t size, const char *dir, const char *name)
{
	snprintf(out, size, "%s\\%s", dir, name);
}

void release_modules()
{
	if (g_state.api.vfx) {
		FreeLibrary(g_state.api.vfx);
		g_state.api.vfx = nullptr;
	}
	if (g_state.api.img) {
		FreeLibrary(g_state.api.img);
		g_state.api.img = nullptr;
	}
	if (g_state.api.ngx) {
		FreeLibrary(g_state.api.ngx);
		g_state.api.ngx = nullptr;
	}
}

bool try_core_dir(const char *dir)
{
	char dll[MAX_PATH];
	join_path(dll, sizeof(dll), dir, "NVVideoEffects.dll");
	if (!file_exists(dll))
		return false;
	strncpy_s(g_state.core_dir, sizeof(g_state.core_dir), dir, _TRUNCATE);
	return true;
}

int collect_candidates(char dirs[][MAX_PATH], int max_count)
{
	char list[8][MAX_PATH];
	int count = 0;

	char *local = obs_module_file("maxine/bin/NVVideoEffects.dll");
	if (local) {
		char root[MAX_PATH];
		strncpy_s(root, sizeof(root), local, _TRUNCATE);
		for (char *c = root; *c; ++c) {
			if (*c == '/')
				*c = '\\';
		}
		char *slash = strrchr(root, '\\');
		if (slash)
			*slash = 0;
		strncpy_s(list[count++], MAX_PATH, root, _TRUNCATE);
		bfree(local);
	}

	char env[MAX_PATH];
	if (GetEnvironmentVariableA("NV_VIDEO_EFFECTS_PATH", env, MAX_PATH)) {
		for (char *c = env; *c; ++c) {
			if (*c == '/')
				*c = '\\';
		}
		strncpy_s(list[count++], MAX_PATH, env, _TRUNCATE);
		char bin[MAX_PATH];
		join_path(bin, sizeof(bin), env, "bin");
		strncpy_s(list[count++], MAX_PATH, bin, _TRUNCATE);
	}

	char program_files[MAX_PATH];
	if (GetEnvironmentVariableA("ProgramFiles", program_files, MAX_PATH)) {
		char path[MAX_PATH];
		snprintf(path, sizeof(path),
			 "%s\\NVIDIA Corporation\\NVIDIA Video Effects",
			 program_files);
		strncpy_s(list[count++], MAX_PATH, path, _TRUNCATE);
	}

	const bool reverse = g_state.preferred_mode == 2;
	for (int i = 0; i < count && i < max_count; ++i) {
		const char *src = reverse ? list[count - 1 - i] : list[i];
		strncpy_s(dirs[i], MAX_PATH, src, _TRUNCATE);
	}
	return count < max_count ? count : max_count;
}
bool resolve_api()
{
	char vfx_path[MAX_PATH];
	char img_path[MAX_PATH];
	join_path(vfx_path, sizeof(vfx_path), g_state.core_dir,
		  "NVVideoEffects.dll");
	join_path(img_path, sizeof(img_path), g_state.core_dir,
		  "NVCVImage.dll");

	wchar_t *vfx_wide = utf8_to_wide(vfx_path);
	wchar_t *img_wide = utf8_to_wide(img_path);
	if (!vfx_wide || !img_wide) {
		bfree(vfx_wide);
		bfree(img_wide);
		return false;
	}

	Api &api = g_state.api;
	char ngx_path[MAX_PATH];
	join_path(ngx_path, sizeof(ngx_path), g_state.core_dir,
		  "nvngxruntime.dll");
	if (file_exists(ngx_path)) {
		wchar_t *ngx_wide = utf8_to_wide(ngx_path);
		if (ngx_wide) {
			api.ngx = LoadLibraryExW(
				ngx_wide, nullptr,
				LOAD_WITH_ALTERED_SEARCH_PATH);
			bfree(ngx_wide);
		}
	}
	api.img = LoadLibraryExW(img_wide, nullptr,
				 LOAD_WITH_ALTERED_SEARCH_PATH);
	api.vfx = LoadLibraryExW(vfx_wide, nullptr,
				 LOAD_WITH_ALTERED_SEARCH_PATH);
	bfree(vfx_wide);
	bfree(img_wide);

	auto resolve = [](HMODULE mod, const char *name) -> FARPROC {
		return mod ? GetProcAddress(mod, name) : nullptr;
	};

	if (!api.vfx || !api.img) {
		release_modules();
		return false;
	}

#define RESOLVE_REQUIRED(field, module, symbol)                                \
	api.field = reinterpret_cast<decltype(api.field)>(                      \
		resolve(module, symbol));                                       \
	if (!api.field) {                                                      \
		release_modules();                                             \
		return false;                                                  \
	}

	RESOLVE_REQUIRED(create_effect, api.vfx, "NvVFX_CreateEffect");
	RESOLVE_REQUIRED(set_image, api.vfx, "NvVFX_SetImage");
	RESOLVE_REQUIRED(set_u32, api.vfx, "NvVFX_SetU32");
	RESOLVE_REQUIRED(set_stream, api.vfx, "NvVFX_SetCudaStream");
	RESOLVE_REQUIRED(load, api.vfx, "NvVFX_Load");
	RESOLVE_REQUIRED(run, api.vfx, "NvVFX_Run");
	RESOLVE_REQUIRED(destroy_effect, api.vfx, "NvVFX_DestroyEffect");
	RESOLVE_REQUIRED(stream_create, api.vfx, "NvVFX_CudaStreamCreate");
	RESOLVE_REQUIRED(stream_sync, api.vfx, "NvVFX_CudaStreamSynchronize");
	RESOLVE_REQUIRED(img_create, api.img, "NvCVImage_Create");
	RESOLVE_REQUIRED(img_transfer, api.img, "NvCVImage_Transfer");
	RESOLVE_REQUIRED(img_from_d3d11, api.img,
			 "NvCVImage_InitFromD3D11Texture");
	RESOLVE_REQUIRED(img_map, api.img, "NvCVImage_MapResource");
	RESOLVE_REQUIRED(img_unmap, api.img, "NvCVImage_UnmapResource");
	RESOLVE_REQUIRED(img_dealloc, api.img, "NvCVImage_Dealloc");
	RESOLVE_REQUIRED(img_destroy, api.img, "NvCVImage_Destroy");
#undef RESOLVE_REQUIRED

	api.set_string = reinterpret_cast<decltype(api.set_string)>(
		resolve(api.vfx, "NvVFX_SetString"));
	api.stream_destroy = reinterpret_cast<decltype(api.stream_destroy)>(
		resolve(api.vfx, "NvVFX_CudaStreamDestroy"));
	api.get_version = reinterpret_cast<decltype(api.get_version)>(
		resolve(api.vfx, "NvVFX_GetVersion"));

	if (api.get_version) {
		unsigned version = 0;
		if (api.get_version(&version) == 0)
			g_state.version = version;
	}
	return true;
}

bool try_candidate(const char *dir, int mode)
{
	if (!try_core_dir(dir))
		return false;
	if (!resolve_api()) {
		g_state.failed = false;
		return false;
	}

	Api &api = g_state.api;
	Variant wanted = VARIANT_NONE;
	void *effect = nullptr;

	if (mode != 2) {
		Status st = api.create_effect("VideoSuperRes", &effect);
		if (st == 0 && effect) {
			wanted = VARIANT_VSR;
		} else if (effect) {
			api.destroy_effect(effect);
			effect = nullptr;
		}
	}
	if (!effect && mode != 1) {
		Status st = api.create_effect("SuperRes", &effect);
		if (st == 0 && effect)
			wanted = VARIANT_SUPERRES;
	}
	if (!effect) {
		release_modules();
		return false;
	}

	g_state.effect = effect;
	g_state.variant = wanted;
	blog(LOG_INFO, "[frameflow] runtime %s (version 0x%08X, %s)",
	     g_state.core_dir, g_state.version,
	     wanted == VARIANT_VSR ? "VideoSuperRes" : "SuperRes");
	return true;
}

bool load_api()
{
	if (g_state.loaded)
		return true;
	if (g_state.failed)
		return false;

	char candidates[8][MAX_PATH];
	const int count = collect_candidates(candidates, 8);
	for (int i = 0; i < count; ++i) {
		if (try_candidate(candidates[i], g_state.preferred_mode)) {
			g_state.loaded = true;
			g_state.loaded_mode = g_state.preferred_mode;
			return true;
		}
	}

	blog(LOG_INFO, "[frameflow] no usable NVIDIA runtime, using Lanczos");
	g_state.failed = true;
	return false;
}
void release_texture_wraps()
{
	Api &api = g_state.api;
	if (g_state.wrap_in_valid) {
		api.img_dealloc(&g_state.wrap_in);
		g_state.wrap_in_valid = false;
	}
	if (g_state.wrap_out_valid) {
		api.img_dealloc(&g_state.wrap_out);
		g_state.wrap_out_valid = false;
	}
}

void release_effect()
{
	Api &api = g_state.api;
	if (g_state.effect) {
		api.destroy_effect(g_state.effect);
		g_state.effect = nullptr;
	}
	g_state.variant = VARIANT_NONE;
}

void release_pipeline()
{
	Api &api = g_state.api;
	release_texture_wraps();
	if (g_state.stream && api.stream_destroy)
		api.stream_destroy(g_state.stream);
	g_state.stream = nullptr;
	if (g_state.gpu_in) {
		api.img_destroy(g_state.gpu_in);
		g_state.gpu_in = nullptr;
	}
	if (g_state.gpu_out) {
		api.img_destroy(g_state.gpu_out);
		g_state.gpu_out = nullptr;
	}
	if (g_state.convert_out) {
		api.img_destroy(g_state.convert_out);
		g_state.convert_out = nullptr;
	}
	if (g_state.in_texture) {
		gs_texture_destroy(g_state.in_texture);
		g_state.in_texture = nullptr;
	}
	if (g_state.out_texture) {
		gs_texture_destroy(g_state.out_texture);
		g_state.out_texture = nullptr;
	}
	if (g_state.draw_texture) {
		gs_texture_destroy(g_state.draw_texture);
		g_state.draw_texture = nullptr;
	}
	g_state.in_d3d = nullptr;
	g_state.out_d3d = nullptr;
	g_state.in_width = 0;
	g_state.in_height = 0;
	g_state.out_width = 0;
	g_state.out_height = 0;
}

bool ensure_pipeline(uint32_t in_width, uint32_t in_height,
		     uint32_t out_width, uint32_t out_height)
{
	Api &api = g_state.api;

	if (g_state.effect && g_state.in_width == in_width &&
	    g_state.in_height == in_height && g_state.out_width == out_width &&
	    g_state.out_height == out_height)
		return true;

	release_pipeline();

	// OBS textures are typeless; the SDK needs typed formats.
	g_state.in_texture = gs_texture_create(in_width, in_height,
					       GS_RGBA_UNORM, 1, nullptr, 0);
	g_state.out_texture = gs_texture_create(out_width, out_height,
						GS_RGBA_UNORM, 1, nullptr,
						GS_RENDER_TARGET);
	g_state.draw_texture = gs_texture_create(out_width, out_height,
						 GS_RGBA, 1, nullptr,
						 GS_RENDER_TARGET);
	if (!g_state.in_texture || !g_state.out_texture ||
	    !g_state.draw_texture) {
		blog(LOG_WARNING, "[frameflow] maxine texture create failed");
		return false;
	}

	ID3D11Texture2D *src_d3d = static_cast<ID3D11Texture2D *>(
		gs_texture_get_obj(g_state.in_texture));
	ID3D11Texture2D *out_d3d = static_cast<ID3D11Texture2D *>(
		gs_texture_get_obj(g_state.out_texture));
	if (!src_d3d || !out_d3d) {
		blog(LOG_WARNING, "[frameflow] maxine texture unavailable");
		return false;
	}

	Variant variant = g_state.variant;
	if (!g_state.effect || variant == VARIANT_NONE) {
		blog(LOG_WARNING, "[frameflow] no effect loaded");
		return false;
	}
	Status st = 0;
	blog(LOG_INFO, "[frameflow] using %s (%ux%u -> %ux%u)",
	     variant == VARIANT_VSR ? "VideoSuperRes" : "SuperRes",
	     in_width, in_height, out_width, out_height);

	if (variant == VARIANT_SUPERRES) {
		char models[MAX_PATH];
		join_path(models, sizeof(models), g_state.core_dir, "models");
		if (api.set_string)
			api.set_string(g_state.effect, "ModelDir", models);
	}

	st = api.stream_create(&g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] cuda stream failed %d", st);
		return false;
	}
	st = api.set_stream(g_state.effect, "CudaStream", g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] set stream failed %d", st);
		return false;
	}

	const int format = variant == VARIANT_VSR ? NVCV_RGBA : NVCV_BGR;
	const int type = variant == VARIANT_VSR ? NVCV_U8 : NVCV_F32;
	const unsigned layout =
		variant == VARIANT_VSR ? NVCV_CHUNKY : NVCV_PLANAR;

	st = api.img_create(in_width, in_height, format, type, layout,
			    NVCV_GPU, 1, &g_state.gpu_in);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] input image failed %d", st);
		return false;
	}
	st = api.img_create(out_width, out_height, format, type, layout,
			    NVCV_GPU, 1, &g_state.gpu_out);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] output image failed %d", st);
		return false;
	}
	if (variant == VARIANT_SUPERRES) {
		st = api.img_create(out_width, out_height, NVCV_RGBA, NVCV_U8,
				    NVCV_CHUNKY, NVCV_GPU, 1,
				    &g_state.convert_out);
		if (st != 0) {
			 blog(LOG_WARNING,
		      "[frameflow] convert image failed %d", st);
		 return false;
		}
	}

	st = api.img_from_d3d11(&g_state.wrap_in, src_d3d);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] input wrap failed %d", st);
		return false;
	}
	g_state.wrap_in_valid = true;

	st = api.img_from_d3d11(&g_state.wrap_out, out_d3d);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] output wrap failed %d", st);
		return false;
	}
	g_state.wrap_out_valid = true;

	st = api.set_u32(g_state.effect, "QualityLevel", 1);
	if (variant == VARIANT_VSR && st != 0) {
		blog(LOG_WARNING, "[frameflow] set quality failed %d", st);
		return false;
	}

	st = api.set_image(g_state.effect, "SrcImage0", g_state.gpu_in);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] set input failed %d", st);
		return false;
	}
	st = api.set_image(g_state.effect, "DstImage0", g_state.gpu_out);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] set output failed %d", st);
		return false;
	}
	st = api.load(g_state.effect);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] load failed %d", st);
		return false;
	}

	g_state.in_d3d = src_d3d;
	g_state.out_d3d = out_d3d;
	g_state.in_width = in_width;
	g_state.in_height = in_height;
	g_state.out_width = out_width;
	g_state.out_height = out_height;
	return true;
}

} // namespace

namespace {

struct RuntimeProbe {
	bool done = false;
	bool vsr = false;
	bool superres = false;
	char text[1024] = {0};
};

RuntimeProbe g_probe;

void probe_add(const char *dir, RuntimeProbe &out)
{
	char dll[MAX_PATH];
	join_path(dll, sizeof(dll), dir, "NVVideoEffects.dll");
	if (!file_exists(dll))
		return;

	HMODULE img = nullptr;
	HMODULE ngx = nullptr;
	HMODULE vfx = nullptr;
	char path[MAX_PATH];
	wchar_t *wide = nullptr;

	join_path(path, sizeof(path), dir, "nvngxruntime.dll");
	if (file_exists(path)) {
		wide = utf8_to_wide(path);
		if (wide) {
			ngx = LoadLibraryExW(wide, nullptr,
					     LOAD_WITH_ALTERED_SEARCH_PATH);
			bfree(wide);
		}
	}
	join_path(path, sizeof(path), dir, "NVCVImage.dll");
	if (file_exists(path)) {
		wide = utf8_to_wide(path);
		if (wide) {
			img = LoadLibraryExW(wide, nullptr,
					     LOAD_WITH_ALTERED_SEARCH_PATH);
			bfree(wide);
		}
	}
	wide = utf8_to_wide(dll);
	if (wide) {
		vfx = LoadLibraryExW(wide, nullptr,
				     LOAD_WITH_ALTERED_SEARCH_PATH);
		bfree(wide);
	}

	unsigned version = 0;
	if (vfx) {
		auto get = reinterpret_cast<Status(__cdecl *)(unsigned *)>(
			GetProcAddress(vfx, "NvVFX_GetVersion"));
		if (get)
			get(&version);
	}

	if (version >= 0x01000000) {
		if (!out.vsr) {
			out.vsr = true;
			snprintf(out.text + strlen(out.text),
				 sizeof(out.text) - strlen(out.text),
				 "VideoSuperRes 1.3: %s (0x%08X)\n", dir,
				 version);
		}
	} else if (version > 0) {
		char models[MAX_PATH];
		join_path(models, sizeof(models), dir, "models");
		if (file_exists(models) && !out.superres) {
			out.superres = true;
			snprintf(out.text + strlen(out.text),
				 sizeof(out.text) - strlen(out.text),
				 "SuperRes 0.7.6: %s (0x%08X)\n", dir,
				 version);
		}
	}

	if (vfx)
		FreeLibrary(vfx);
	if (img)
		FreeLibrary(img);
	if (ngx)
		FreeLibrary(ngx);
}

RuntimeProbe &get_probe()
{
	if (g_probe.done)
		return g_probe;

	char dirs[8][MAX_PATH];
	int count = 0;
	char *local = obs_module_file("maxine/bin/NVVideoEffects.dll");
	if (local) {
		char root[MAX_PATH];
		strncpy_s(root, sizeof(root), local, _TRUNCATE);
		for (char *c = root; *c; ++c) {
			if (*c == '/')
				*c = '\\';
		}
		char *slash = strrchr(root, '\\');
		if (slash)
			*slash = 0;
		strncpy_s(dirs[count++], MAX_PATH, root, _TRUNCATE);
		bfree(local);
	}
	char env[MAX_PATH];
	if (GetEnvironmentVariableA("NV_VIDEO_EFFECTS_PATH", env, MAX_PATH)) {
		for (char *c = env; *c; ++c) {
			if (*c == '/')
				*c = '\\';
		}
		strncpy_s(dirs[count++], MAX_PATH, env, _TRUNCATE);
		char bin[MAX_PATH];
		join_path(bin, sizeof(bin), env, "bin");
		strncpy_s(dirs[count++], MAX_PATH, bin, _TRUNCATE);
	}
	char program_files[MAX_PATH];
	if (GetEnvironmentVariableA("ProgramFiles", program_files, MAX_PATH)) {
		char path[MAX_PATH];
		snprintf(path, sizeof(path),
			 "%s\\NVIDIA Corporation\\NVIDIA Video Effects",
			 program_files);
		strncpy_s(dirs[count++], MAX_PATH, path, _TRUNCATE);
	}

	for (int i = 0; i < count; ++i)
		probe_add(dirs[i], g_probe);
	if (g_probe.text[0] == 0)
		snprintf(g_probe.text, sizeof(g_probe.text),
			 "No NVIDIA runtime found.\n");
	g_probe.done = true;
	return g_probe;
}

} // namespace
namespace maxine {

bool available()
{
	return load_api();
}

const char *status_text()
{
	return get_probe().text;
}

bool has_videosuperres()
{
	return get_probe().vsr;
}

bool has_superres()
{
	return get_probe().superres;
}

void set_mode(int mode)
{
	if (mode == g_state.preferred_mode)
		return;
	g_state.preferred_mode = mode;
	g_state.failed = false;
	g_state.loaded_mode = g_state.loaded ? g_state.loaded_mode : -1;
}

struct gs_texture *upscale(struct gs_texture *src, uint32_t in_width,
			   uint32_t in_height, uint32_t out_width,
			   uint32_t out_height)
{
	if (g_state.loaded && g_state.loaded_mode != g_state.preferred_mode) {
		release_pipeline();
		release_effect();
		release_modules();
		g_state.loaded = false;
		g_state.failed = false;
	}

	if (!load_api())
		return nullptr;

	if (g_state.retry_wait > 0) {
		--g_state.retry_wait;
		return nullptr;
	}

	Api &api = g_state.api;
	if (!ensure_pipeline(in_width, in_height, out_width, out_height)) {
		blog(LOG_WARNING, "[frameflow] maxine pipeline init failed");
		release_pipeline();
		g_state.retry_wait = 600;
		return nullptr;
	}

	gs_copy_texture_region(g_state.in_texture, 0, 0, src, 0, 0, in_width,
			       in_height);

	const float up_scale = g_state.variant == VARIANT_VSR ? 1.0f
							      : 1.0f / 255.0f;
	const float down_scale = g_state.variant == VARIANT_VSR ? 1.0f
								: 255.0f;

	Status st = api.img_map(&g_state.wrap_in, g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] input map failed %d", st);
		g_state.retry_wait = 600;
		return nullptr;
	}
	st = api.img_transfer(&g_state.wrap_in, g_state.gpu_in, up_scale,
			      g_state.stream, nullptr);
	if (st == 0)
		st = api.img_unmap(&g_state.wrap_in, g_state.stream);
	else
		api.img_unmap(&g_state.wrap_in, g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] input transfer failed %d", st);
		g_state.retry_wait = 600;
		return nullptr;
	}

	st = api.run(g_state.effect, 0);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] run failed %d", st);
		g_state.retry_wait = 600;
		return nullptr;
	}

	if (g_state.variant == VARIANT_SUPERRES) {
		st = api.img_transfer(g_state.gpu_out, g_state.convert_out,
				      255.0f, g_state.stream, nullptr);
		if (st != 0) {
			blog(LOG_WARNING,
			     "[frameflow] convert transfer failed %d", st);
			g_state.retry_wait = 600;
			return nullptr;
		}
	}

	st = api.img_map(&g_state.wrap_out, g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] output map failed %d", st);
		g_state.retry_wait = 600;
		return nullptr;
	}
	const float out_scale = g_state.variant == VARIANT_SUPERRES
					? 1.0f
					: down_scale;
	NvImage *out_image = g_state.variant == VARIANT_SUPERRES
				     ? g_state.convert_out
				     : g_state.gpu_out;
	st = api.img_transfer(out_image, &g_state.wrap_out, out_scale,
			      g_state.stream, nullptr);
	if (st == 0)
		st = api.stream_sync(g_state.stream);
	if (st == 0)
		st = api.img_unmap(&g_state.wrap_out, g_state.stream);
	else
		api.img_unmap(&g_state.wrap_out, g_state.stream);
	if (st != 0) {
		blog(LOG_WARNING, "[frameflow] output transfer failed %d", st);
		g_state.retry_wait = 600;
		return nullptr;
	}

	gs_copy_texture_region(g_state.draw_texture, 0, 0, g_state.out_texture,
			       0, 0, out_width, out_height);

	return g_state.draw_texture;
}

void shutdown()
{
	if (!g_state.loaded)
		return;
	release_pipeline();
	release_effect();
	release_modules();
	g_state = State{};
}

} // namespace maxine
