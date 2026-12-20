// Flag alpha selects player colours; custom white flags keep RGB even where alpha is zero.
#include "render/ButtonArt.h"
#include "render/MapSnapshot.h"
#include "render/Renderer.h"
#include "render/MapView.h"
#include "render/MapWindow.h"

#include <SDL3/SDL_gpu.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numbers>
#include <vector>

using namespace oc4;
using namespace oc4::render;

namespace
{
	std::array<OverlayVertex, 6> quadVertices(float x0, float y0, float x1, float y1, uint32_t color)
	{
		return {{
			{ x0, y0, 0.0f, 0.0f, color },
			{ x1, y0, 1.0f, 0.0f, color },
			{ x1, y1, 1.0f, 1.0f, color },
			{ x0, y0, 0.0f, 0.0f, color },
			{ x1, y1, 1.0f, 1.0f, color },
			{ x0, y1, 0.0f, 1.0f, color },
		}};
	}

	template <typename Check>
	void testRenderPassBatching(const Check& check)
	{
		Renderer renderer(nullptr, 64, 64);
		const char* driver = SDL_GetGPUDeviceDriver(renderer.device());
		const bool isD3D12 = driver && std::strcmp(driver, "direct3d12") == 0;
		Camera cam;
		const auto pixelAt = [](const std::vector<uint8_t>& bgra, uint32_t w, uint32_t x, uint32_t y) {
			const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
			return std::array<uint8_t, 4>{ bgra[idx], bgra[idx + 1], bgra[idx + 2], bgra[idx + 3] };
		};

		// 1. Dynamic mid-frame uploads, multiple overlay batches, and >256 sampler reservations
		// stay in a single render pass with batched pre-render copy pass on Metal/Vulkan.
		{
			renderer.beginFrame(cam, { 0.0f, 0.0f, 0.0f });
			(void)renderer.pass(); // start main render pass before mid-frame uploads

			bool samplerSplit = false;
			for (int i = 0; i < 350; ++i)
				samplerSplit |= renderer.reserveSamplers(8);
			if (!isD3D12)
				check(!samplerSplit, "reserveSamplers does not split render pass on non-D3D12 backends");

			const uint8_t redBgra[16] = {
				0, 0, 255, 255,  0, 0, 255, 255,
				0, 0, 255, 255,  0, 0, 255, 255,
			};
			auto redImg = renderer.createImage(2, 2, false, redBgra);
			auto secondImg = renderer.createImage(2, 2, false, redBgra);
			(void)secondImg;
			renderer.endFrame();

			const auto leftQuad = quadVertices(0.0f, 0.0f, 32.0f, 64.0f, 0xFF00FF00u); // RGBA8 green
			const OverlayDraw leftDraw{ nullptr, 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(leftQuad, std::span<const OverlayDraw>(&leftDraw, 1));

			const auto rightQuad = quadVertices(32.0f, 0.0f, 64.0f, 64.0f, 0xFFFFFFFFu);
			const OverlayDraw rightDraw{ redImg.get(), 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(rightQuad, std::span<const OverlayDraw>(&rightDraw, 1));

			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto stats = renderer.lastFramePassStats();
			check(w == 64 && h == 64 && fb.size() == 64 * 64 * 4, "batching readback dimensions");
			const auto leftPx = pixelAt(fb, w, 16, 32);
			const auto rightPx = pixelAt(fb, w, 48, 32);
			check(leftPx[0] < 5 && leftPx[1] > 250 && leftPx[2] < 5, "first overlay batch renders green");
			check(rightPx[0] < 5 && rightPx[1] < 5 && rightPx[2] > 250, "second overlay batch renders red staged texture");
			if (!isD3D12)
				check(stats.renderPasses == 1, "single render pass for frame with mid-frame uploads and multiple overlay draws");
			else
				check(samplerSplit && stats.renderPasses == 2, "D3D12 splits render pass once when sampler heap limit is exceeded");
			check(stats.copyPasses == 1, "single batched pre-render copy pass");
			check(stats.inlineUploads == 0, "zero inline mid-pass uploads");
			check(stats.stagedUploads >= 4, "staged uploads recorded");
		}

		// 2. WAR hazard: updating a texture already sampled in the current render pass must split
		// cleanly so earlier draws see old texels and later draws see updated texels.
		{
			renderer.beginFrame(cam, { 0.0f, 0.0f, 0.0f });
			renderer.endFrame();

			const uint8_t blueBgra[4] = { 255, 0, 0, 255 };
			const uint8_t redBgra[4] = { 0, 0, 255, 255 };
			auto tex = renderer.createImage(1, 1, false, blueBgra);

			const auto leftQuad = quadVertices(0.0f, 0.0f, 32.0f, 64.0f, 0xFFFFFFFFu);
			const OverlayDraw leftDraw{ tex.get(), 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(leftQuad, std::span<const OverlayDraw>(&leftDraw, 1));

			renderer.updateImage(*tex, 0, 0, 1, 1, redBgra);

			const auto rightQuad = quadVertices(32.0f, 0.0f, 64.0f, 64.0f, 0xFFFFFFFFu);
			const OverlayDraw rightDraw{ tex.get(), 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(rightQuad, std::span<const OverlayDraw>(&rightDraw, 1));

			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto stats = renderer.lastFramePassStats();
			const auto leftPx = pixelAt(fb, w, 16, 32);
			const auto rightPx = pixelAt(fb, w, 48, 32);
			check(leftPx[0] > 250 && leftPx[1] < 5 && leftPx[2] < 5, "WAR left half keeps pre-update blue texel");
			check(rightPx[0] < 5 && rightPx[1] < 5 && rightPx[2] > 250, "WAR right half sees post-update red texel");
			check(stats.inlineUploads == 1, "WAR hazard triggers exactly one inline upload");
			check(stats.renderPasses == 2, "WAR hazard splits into two render passes");
		}

		// 3. Multi-frame buffer cycling + overlapping staged WAW texture updates stay in one render pass.
		const uint8_t frameColors[3][4] = {
			{ 0, 255, 0, 255 },   // green
			{ 255, 0, 0, 255 },   // blue
			{ 255, 255, 255, 255 } // white
		};
		for (int f = 0; f < 3; ++f)
		{
			renderer.beginFrame(cam, { 0.0f, 0.0f, 0.0f });
			renderer.endFrame();

			const uint8_t initBgra[4] = { 0, 0, 255, 255 };
			auto tex = renderer.createImage(1, 1, false, initBgra);
			renderer.updateImage(*tex, 0, 0, 1, 1, frameColors[f]); // WAW overlap before any draw

			const auto quad = quadVertices(0.0f, 0.0f, 64.0f, 64.0f, 0xFFFFFFFFu);
			const OverlayDraw draw{ tex.get(), 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(quad, std::span<const OverlayDraw>(&draw, 1));

			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto stats = renderer.lastFramePassStats();
			const auto px = pixelAt(fb, w, 32, 32);
			check(px[0] == frameColors[f][0] && px[1] == frameColors[f][1] && px[2] == frameColors[f][2],
				"multi-frame WAW staged texture update renders final color");
			check(stats.renderPasses == 1 && stats.inlineUploads == 0,
				"multi-frame WAW staged update does not split render pass");
		}
	}

	void writeSolidTga(const std::filesystem::path& path, uint8_t b, uint8_t g, uint8_t r, uint8_t a)
	{
		unsigned char tga[18 + 16]{};
		tga[2] = 2;
		tga[12] = 2;
		tga[14] = 2;
		tga[16] = 32;
		tga[17] = 0x28;
		for (int i = 0; i < 4; ++i)
		{
			tga[18 + i * 4 + 0] = b;
			tga[18 + i * 4 + 1] = g;
			tga[18 + i * 4 + 2] = r;
			tga[18 + i * 4 + 3] = a;
		}
		std::ofstream f(path, std::ios::binary);
		f.write(reinterpret_cast<const char*>(tga), sizeof(tga));
	}

	scene::Model makeQuadModel(float halfSize, const scene::Material& mat)
	{
		scene::Model model;
		scene::Node root;
		root.name = "root";
		root.parent = -1;
		model.nodes.push_back(root);
		scene::DrawItem item;
		item.node = 0;
		item.nodeName = "quad";
		item.material = mat;
		item.vertices = {
			{ { 0, -halfSize, -halfSize }, { 1, 0, 0 }, { 0, 1 }, 0xFFFFFFFFu },
			{ { 0,  halfSize, -halfSize }, { 1, 0, 0 }, { 1, 1 }, 0xFFFFFFFFu },
			{ { 0,  halfSize,  halfSize }, { 1, 0, 0 }, { 1, 0 }, 0xFFFFFFFFu },
			{ { 0, -halfSize,  halfSize }, { 1, 0, 0 }, { 0, 0 }, 0xFFFFFFFFu },
		};
		item.indices = { 0, 1, 2, 0, 2, 3 };
		model.items.push_back(std::move(item));
		return model;
	}

	template <typename Check>
	void testGlossBloomMsaa(const Check& check)
	{
		const auto dir = std::filesystem::temp_directory_path() / ("oc4_gbm_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(dir);
		writeSolidTga(dir / "glow_blue.tga", 255, 0, 0, 255);
		writeSolidTga(dir / "gloss_half.tga", 128, 128, 128, 255);
		writeSolidTga(dir / "env_green.tga", 0, 255, 0, 255);

		AssetResolver assets;
		assets.addLayer(dir);
		const AssetLocation modelLoc{ "test_quad.nif", 0, dir / "test_quad.nif" };

		Renderer renderer(nullptr, 64, 64);
		const auto pixelAt = [](const std::vector<uint8_t>& bgra, uint32_t w, uint32_t x, uint32_t y) {
			const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
			return std::array<uint8_t, 4>{ bgra[idx], bgra[idx + 1], bgra[idx + 2], bgra[idx + 3] };
		};

		Camera cam;
		cam.target = { 0, 0, 0 };
		cam.yaw = 0.0f;
		cam.pitch = 0.0f;
		cam.distance = 10.0f;
		cam.fovY = 0.75f;
		const std::array<Affine, 1> world{ Affine{} };
		const std::array<uint8_t, 1> visible{ 1 };

		// 1a. Standard kTexGlow self-illumination on a dark material
		{
			scene::Material mat;
			mat.ambient = { 0, 0, 0 };
			mat.diffuse = { 0, 0, 0 };
			mat.cull = scene::Cull::None;
			mat.glowTexture = "glow_blue.tga";
			auto gpu = renderer.upload(makeQuadModel(3.0f, mat), assets, modelLoc);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();
			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto px = pixelAt(fb, w, 32, 32);
			check(px[0] > 200 && px[1] < 10 && px[2] < 10, "standard kTexGlow adds self-illumination blue");
		}

		// 1b. Spherical env-map gloss (TCiv4SkinningGloss: kTexGlow as env map, kTexGloss as mask)
		{
			scene::Material mat;
			mat.ambient = { 0, 0, 0 };
			mat.diffuse = { 0, 0, 0 };
			mat.cull = scene::Cull::None;
			mat.shaderName = "TCiv4SkinningGloss";
			mat.glossTexture = "gloss_half.tga";
			mat.glowTexture = "env_green.tga";
			auto gpu = renderer.upload(makeQuadModel(3.0f, mat), assets, modelLoc);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();
			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto px = pixelAt(fb, w, 32, 32);
			check(px[1] >= 100 && px[1] <= 160 && px[0] < 10 && px[2] < 10, "spherical env-map gloss applies masked env reflection");
		}

		// 1c. Blinn-Phong specular highlight on standard model
		{
			scene::Material mat;
			mat.ambient = { 0, 0, 0 };
			mat.diffuse = { 0, 0, 0 };
			mat.specular = { 1, 1, 1 };
			mat.glossiness = 8.0f;
			mat.lightingMode = 1;
			mat.cull = scene::Cull::None;
			auto gpu = renderer.upload(makeQuadModel(3.0f, mat), assets, modelLoc);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();
			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto px = pixelAt(fb, w, 32, 32);
			check(px[0] > 20 && px[1] > 20 && px[2] > 20, "standard Blinn-Phong specular illuminates lit surface");
		}

		// 2. Optional Civ4Bloom post-process (defaults + bright halo bleed)
		{
			const auto near = [](float a, float b) { return std::abs(a - b) < 1e-5f; };
			const BloomParams bp = renderer.bloomParams();
			check(!renderer.bloomEnabled(), "bloom defaults to disabled");
			check(near(bp.minThreshold.x, 0.65f) && near(bp.factors.y, 0.7f) && near(bp.factors.z, 3.16f) &&
				near(bp.colorChannelMix.x, 1.8f) && near(bp.colorChannelMix.z, 2.0f),
				"BloomParams defaults match Civ4Bloom.fx constants");

			scene::Material bright;
			bright.emissive = { 1, 1, 1 };
			bright.lightingMode = 0;
			bright.cull = scene::Cull::None;
			auto gpu = renderer.upload(makeQuadModel(1.2f, bright), assets, modelLoc);

			renderer.setBloom(false);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();
			uint32_t w = 0, h = 0;
			const auto fbNoBloom = renderer.readback(w, h);
			const auto centerNoBloom = pixelAt(fbNoBloom, w, 32, 32);
			uint32_t edgeX = 0;
			for (uint32_t x = 32; x > 0; --x)
			{
				if (pixelAt(fbNoBloom, w, x - 1, 32)[2] < 5)
				{
					edgeX = x - 1;
					break;
				}
			}
			check(centerNoBloom[2] > 240 && edgeX > 0 && edgeX < 31, "bright quad without bloom has sharp dark surroundings");

			renderer.setBloom(true);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();
			const auto fbBloom = renderer.readback(w, h);
			const auto bloomStats = renderer.lastFramePassStats();
			const auto outsideBloom = pixelAt(fbBloom, w, edgeX, 32);
			check(outsideBloom[0] > 5 || outsideBloom[1] > 5 || outsideBloom[2] > 5, "Civ4Bloom produces glowing halo outside bright quad");
			check(bloomStats.renderPasses >= 4, "Civ4Bloom executes 3 post-process passes after scene pass");
			renderer.setBloom(false);
		}

		// 3. 4x MSAA on Metal (STOREOP_RESOLVE) + bloom + overlay compatibility
		{
			const char* driver = SDL_GetGPUDeviceDriver(renderer.device());
			const bool isMetal = driver && std::strcmp(driver, "metal") == 0;
			const uint32_t activeSamples = renderer.setMsaaSamples(4);
			if (isMetal)
				check(activeSamples == 4 && renderer.msaaSamples() == 4 && renderer.sampleCount() == SDL_GPU_SAMPLECOUNT_4,
					"4x MSAA activates on Metal");

			scene::Material bright;
			bright.emissive = { 1, 1, 1 };
			bright.lightingMode = 0;
			bright.cull = scene::Cull::None;
			auto gpu = renderer.upload(makeQuadModel(2.0f, bright), assets, modelLoc);

			renderer.setBloom(true);
			renderer.beginFrame(cam, { 0, 0, 0 });
			renderer.draw(*gpu, world, visible);
			renderer.endFrame();

			const auto cornerQuad = quadVertices(0.0f, 0.0f, 8.0f, 8.0f, 0xFF0000FFu); // RGBA8 red
			const OverlayDraw cornerDraw{ nullptr, 0, 6, { 0, 0, 64, 64 } };
			renderer.drawOverlay(cornerQuad, std::span<const OverlayDraw>(&cornerDraw, 1));

			uint32_t w = 0, h = 0;
			const auto fb = renderer.readback(w, h);
			const auto centerPx = pixelAt(fb, w, 32, 32);
			const auto cornerPx = pixelAt(fb, w, 4, 4);
			check(centerPx[0] > 240 && centerPx[1] > 240 && centerPx[2] > 240, "4x MSAA resolves bright 3D quad into color target");
			check(cornerPx[2] > 240 && cornerPx[0] < 10 && cornerPx[1] < 10, "overlay renders cleanly on resolved 1x target after MSAA+bloom");
			renderer.setBloom(false);
			check(renderer.setMsaaSamples(1) == 1 && renderer.sampleCount() == SDL_GPU_SAMPLECOUNT_1, "MSAA switches back to 1x cleanly");
		}

		std::filesystem::remove_all(dir);
	}

	template <typename Check>
	void testRuntimeGraphicsAndSwapchain(const Check& check)
	{
		// 1. Policy resolution: CLI > UserProfile > env for Civ4Bloom
		check(Renderer::resolveBloomSetting(true, true, false, false), "CLI --bloom overrides effectsDisabled and profile");
		check(!Renderer::resolveBloomSetting(false, false, true, true), "CLI --no-bloom overrides profile and env");
		check(!Renderer::resolveBloomSetting(std::nullopt, true, true, true), "GRAPHICOPTION_EFFECTS_DISABLED disables bloom without CLI override");
		check(Renderer::resolveBloomSetting(std::nullopt, false, true, false), "UserProfile bloom enables bloom when effects enabled");
		check(!Renderer::resolveBloomSetting(std::nullopt, false, false, true), "UserProfile bloom=false overrides env");
		check(Renderer::resolveBloomSetting(std::nullopt, false, std::nullopt, true), "OC4_BLOOM env fallback enables bloom");
		check(!Renderer::resolveBloomSetting(std::nullopt, false, std::nullopt, false), "bloom defaults to disabled");

		// 2. Policy resolution: CLI > UserProfile > env for 4x MSAA
		check(Renderer::resolveMsaaSetting(4u, 0, 0) == 4u, "CLI --msaa 4 enables 4x MSAA");
		check(Renderer::resolveMsaaSetting(1u, 4, 4) == 1u, "CLI --msaa 1 disables MSAA even if profile/env request 4x");
		check(Renderer::resolveMsaaSetting(std::nullopt, 2, 0) == 4u, "UserProfile antiAliasing dropdown index 2 enables 4x MSAA");
		check(Renderer::resolveMsaaSetting(std::nullopt, 4, 0) == 4u, "UserProfile antiAliasing sample count 4 enables 4x MSAA");
		check(Renderer::resolveMsaaSetting(std::nullopt, 0, 4) == 4u, "OC4_MSAA=4 env fallback enables 4x MSAA");
		check(Renderer::resolveMsaaSetting(std::nullopt, 0, 0) == 1u, "MSAA defaults to 1x");

		// 3. Swapchain transfer policy: hardware copy for 1:1 matching Retina format, blit otherwise
		check(Renderer::selectSwapchainTransfer(3200, 1800, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, 3200, 1800, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM) == SwapchainTransfer::Copy,
			"1:1 matching BGRA8 swapchain uses hardware copy pass");
		check(Renderer::selectSwapchainTransfer(1600, 900, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, 3200, 1800, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM) == SwapchainTransfer::Blit,
			"scaled Retina swapchain falls back to linear blit");
		check(Renderer::selectSwapchainTransfer(1600, 900, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, 1600, 900, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM) == SwapchainTransfer::Blit,
			"mismatched pixel format falls back to blit");
		check(Renderer::selectSwapchainTransfer(0, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, 0, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM) == SwapchainTransfer::Blit,
			"zero-sized target falls back safely");

		// 4. Runtime registry: pre-construction defaults + live Renderer propagation
		Renderer::clearRuntimeOverrides();
		Renderer::setRuntimeBloom(true);
		Renderer::setRuntimeMsaaSamples(4);
		check(Renderer::runtimeBloomOverride() == std::optional<bool>(true), "runtime bloom override recorded");
		check(Renderer::runtimeMsaaOverride() == std::optional<uint32_t>(4u), "runtime MSAA override recorded");
		{
			Renderer renderer(nullptr, 64, 64);
			const char* driver = SDL_GetGPUDeviceDriver(renderer.device());
			const bool isMetal = driver && std::strcmp(driver, "metal") == 0;
			check(!renderer.swapchainConfigured(), "offscreen renderer has no window swapchain configured");
			check(renderer.bloomEnabled(), "new Renderer inherits runtime bloom=true");
			if (isMetal)
				check(renderer.msaaSamples() == 4 && renderer.sampleCount() == SDL_GPU_SAMPLECOUNT_4,
					"new Renderer inherits runtime 4x MSAA on Metal");

			Renderer::setRuntimeBloom(false);
			Renderer::setRuntimeMsaaSamples(1);
			check(!renderer.bloomEnabled(), "runtime bloom toggle propagates to live Renderer");
			check(renderer.msaaSamples() == 1 && renderer.sampleCount() == SDL_GPU_SAMPLECOUNT_1,
				"runtime MSAA toggle propagates to live Renderer");

			Renderer::setRuntimeBloom(true);
			check(renderer.bloomEnabled(), "runtime bloom re-enable propagates to live Renderer");
		}
		Renderer::clearRuntimeOverrides();
		check(!Renderer::runtimeBloomOverride().has_value() && !Renderer::runtimeMsaaOverride().has_value(),
			"clearRuntimeOverrides resets global overrides");
	}
}

int main()
{
	const auto dir = std::filesystem::temp_directory_path() / ("oc4_flag_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	std::filesystem::create_directories(dir);
	const unsigned char tga[] = {
		0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 1, 0, 32, 0x28,
		255, 255, 255, 0, 255, 255, 255, 255, 128, 128, 128, 128
	};
	{
		std::ofstream file(dir / "flag.tga", std::ios::binary);
		file.write(reinterpret_cast<const char*>(tga), sizeof(tga));
	}
	int failures = 0;
	const auto check = [&](bool ok, const char* what) {
		if (!ok) { std::printf("FAILED: %s\n", what); ++failures; }
	};
	{
		AssetResolver assets;
		assets.addLayer(dir);
		ButtonArt art(assets);
		const Color red{ 1, 0, 0 }, blue{ 0, 0, 1 };
		const auto* flag = art.flag("flag.tga", red, blue, false);
		check(flag && flag->width == 3 && flag->height == 1, "decal loaded");
		if (flag)
		{
			check(flag->bgra[2] == 255 && flag->bgra[0] == 0 && flag->bgra[3] == 255, "zero alpha uses primary colour, opaque cloth");
			check(flag->bgra[4] == 255 && flag->bgra[6] == 0 && flag->bgra[7] == 255, "full alpha uses secondary colour");
			check(flag->bgra[8] == 64 && flag->bgra[10] == 64 && flag->bgra[11] == 255, "partial mask blends colours and retains texture shading");
			check(art.flag("FLAG.TGA", red, blue, false) == flag, "same decal and colours reuse the cached image");
			const auto* recoloured = art.flag("flag.tga", blue, red, false);
			check(recoloured && recoloured->key != flag->key && recoloured->bgra[0] == 255, "same decal can use another player's colours");
		}
		const auto* white = art.flag("flag.tga", red, blue, true);
		check(white && white->bgra[0] == 255 && white->bgra[2] == 255 && white->bgra[3] == 255 && white->bgra[8] == 128,
			"white flag keeps its original RGB and ignores alpha");
		const auto* ordinary = art.icon("flag.tga");
		check(ordinary && ordinary->bgra[3] == 0, "flag composition does not alter ordinary image transparency");
		check(flag && ordinary && flag->key != ordinary->key, "flags and UI icons have separate texture keys");
		check(!art.flag("missing.tga", red, blue, false), "missing decal permits a fallback");
	}
	std::filesystem::remove(dir / "flag.tga");
	std::filesystem::remove(dir);
	testRenderPassBatching(check);
	testGlossBloomMsaa(check);
	testRuntimeGraphicsAndSwapchain(check);

	// FOW_WAS_VISIBLE_COLOR XML parsing & layering tests
	{
		const auto near = [](float a, float b) { return std::abs(a - b) < 1e-5f; };
		const char* sampleXml = R"xml(
<Civ4Defines>
	<!-- <Define><DefineName>FOW_WAS_VISIBLE_COLOR</DefineName><fDefineFloatVal>0.99</fDefineFloatVal></Define> -->
	<Define>
		<DefineName>FOW_WAS_VISIBLE_COLOR</DefineName>
		<fDefineFloatVal>0.42</fDefineFloatVal>
	</Define>
</Civ4Defines>
)xml";
		const auto parsed = MapView::parseXmlDefineFloat(sampleXml, "FOW_WAS_VISIBLE_COLOR");
		check(parsed.has_value() && near(*parsed, 0.42f), "parseXmlDefineFloat reads FOW_WAS_VISIBLE_COLOR and ignores comments");
		check(!MapView::parseXmlDefineFloat(sampleXml, "MISSING_DEFINE").has_value(), "parseXmlDefineFloat returns nullopt for missing define");

		const auto xmlDir = std::filesystem::temp_directory_path() / ("oc4_fow_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(xmlDir / "xml");
		{
			AssetResolver emptyAssets;
			check(near(MapView::loadFowWasVisibleColor(emptyAssets), 0.55f), "loadFowWasVisibleColor defaults to 0.55f");
		}
		{
			std::ofstream f(xmlDir / "xml" / "globaldefines.xml");
			f << sampleXml;
		}
		{
			AssetResolver assets;
			assets.addLayer(xmlDir);
			check(near(MapView::loadFowWasVisibleColor(assets), 0.42f), "loadFowWasVisibleColor reads globaldefines.xml");
		}
		{
			std::ofstream f(xmlDir / "xml" / "globaldefinesalt.xml");
			f << "<Civ4Defines><Define><DefineName>FOW_WAS_VISIBLE_COLOR</DefineName><fDefineFloatVal>0.68</fDefineFloatVal></Define></Civ4Defines>";
		}
		{
			AssetResolver assets;
			assets.addLayer(xmlDir);
			check(near(MapView::loadFowWasVisibleColor(assets), 0.68f), "loadFowWasVisibleColor prefers globaldefinesalt.xml");
		}
		std::filesystem::remove_all(xmlDir);

		// PlotStyles UV mapping tests
		const auto circleUv = MapView::plotStyleUv(21);
		check(near(circleUv.u0, 640.0f / 1024) && near(circleUv.v0, 256.0f / 512), "PLOT_STYLE_CIRCLE maps to col 5, row 2");
		const auto boxFillUv = MapView::plotStyleUv(16);
		check(near(boxFillUv.u0, 0.0f) && near(boxFillUv.v0, 256.0f / 512), "PLOT_STYLE_BOX_FILL maps to col 0, row 2");
		const auto dotTargetUv = MapView::plotStyleUv(23);
		check(near(dotTargetUv.u0, 896.0f / 1024) && near(dotTargetUv.v0, 256.0f / 512), "PLOT_STYLE_DOT_TARGET maps to col 7, row 2");
		const auto wavesUv = MapView::plotStyleUv(24);
		check(near(wavesUv.u0, 0.0f) && near(wavesUv.v0, 384.0f / 512), "PLOT_STYLE_WAVES maps to col 0, row 3");
		const auto fallbackUv = MapView::plotStyleUv(99);
		check(near(fallbackUv.u0, circleUv.u0) && near(fallbackUv.v0, circleUv.v0), "out-of-range style falls back to PLOT_STYLE_CIRCLE");

		// MapWindow PlotMarks layer/style decoding tests
		MapWindow::PlotMarks::Mark rawMark{ 1, 2, 1, { 1, 1, 1 }, 1.0f, false, false, false };
		check(MapWindow::decodePlotLayer(rawMark) == 1 && MapWindow::decodePlotStyle(rawMark) == 21, "unencoded mark defaults to PLOT_STYLE_CIRCLE");
		MapWindow::PlotMarks::Mark encodedMark{ 1, 2, ((16 + 1) << 16) | 2, { 1, 1, 1 }, 1.0f, false, false, false };
		check(MapWindow::decodePlotLayer(encodedMark) == 2 && MapWindow::decodePlotStyle(encodedMark) == 16, "encoded mark decodes PLOT_STYLE_BOX_FILL and layer 2");
		MapWindow::PlotMarks::Mark encodedZeroStyle{ 1, 2, ((0 + 1) << 16) | 0, { 1, 1, 1 }, 1.0f, false, false, false };
		check(MapWindow::decodePlotLayer(encodedZeroStyle) == 0 && MapWindow::decodePlotStyle(encodedZeroStyle) == 0, "encoded mark preserves style 0");
		MapWindow::PlotMarks::Mark explicitStyle{ 1, 2, 0, { 1, 1, 1 }, 1.0f, false, false, false, 23 };
		check(MapWindow::decodePlotStyle(explicitStyle) == 23, "explicit style field overrides encoded layer");

		// Move-To / Go-To path color selection tests (retail soft silver-white normal, muted red warning)
		const auto normal = MapView::selectMovePathColors(true, false);
		check(!normal.warning && normal.halo.b > normal.halo.r && normal.core.b > normal.core.r &&
			normal.coreAlpha <= 0.75f && normal.haloAlpha <= 0.32f,
			"reachable non-attack path selects retail soft cool-white palette and moderate alpha");
		const auto unreach = MapView::selectMovePathColors(false, false);
		check(unreach.warning && unreach.halo.r > unreach.halo.b && unreach.core.r > unreach.core.b &&
			unreach.coreAlpha <= 0.78f && unreach.haloAlpha <= 0.32f,
			"unreachable path selects retail muted red warning palette");
		const auto attack = MapView::selectMovePathColors(true, true);
		check(attack.warning && attack.halo.r > attack.halo.b && attack.core.r > attack.core.b,
			"reachable attack path selects retail muted red warning palette");

		// Move-To path wrap-seam unwrapping tests
		const std::vector<MapView::MovePath::Point> seamPath = { { 39, 10, 1 }, { 0, 10, 1 }, { 1, 11, 2 } };
		const auto unwrapped = MapView::unwrapPathPlots(seamPath, 40, 24, true, false);
		check(unwrapped.size() == 3 && near(unwrapped[0].x, 39.5f) && near(unwrapped[1].x, 40.5f) && near(unwrapped[2].x, 41.5f) && near(unwrapped[2].y, 11.5f),
			"unwrapPathPlots unwraps east-west wrap seam continuously");
		const auto noWrap = MapView::unwrapPathPlots(seamPath, 40, 24, false, false);
		check(noWrap.size() == 3 && near(noWrap[1].x, 0.5f), "unwrapPathPlots preserves raw coordinates when wrapX is false");

		// Move-To Catmull-Rom spline tests
		const std::vector<Vec2> straight = { { 0.5f, 0.5f }, { 2.5f, 0.5f } };
		const auto straightSamples = MapView::sampleCatmullRomPath(straight, 4);
		check(straightSamples.size() == 5 && near(straightSamples.front().x, 0.5f) && near(straightSamples[2].x, 1.5f) && near(straightSamples.back().x, 2.5f),
			"sampleCatmullRomPath subdivides 2-point segment linearly");

		const std::vector<Vec2> corner = { { 0.5f, 0.5f }, { 1.5f, 0.5f }, { 1.5f, 1.5f } };
		const auto cornerSamples = MapView::sampleCatmullRomPath(corner, 8);
		check(cornerSamples.size() == 17, "sampleCatmullRomPath produces (N-1)*steps + 1 samples");
		check(near(cornerSamples.front().x, 0.5f) && near(cornerSamples.front().y, 0.5f), "spline starts exactly at first waypoint");
		check(near(cornerSamples[8].x, 1.5f) && near(cornerSamples[8].y, 0.5f), "spline passes exactly through intermediate waypoint");
		check(near(cornerSamples.back().x, 1.5f) && near(cornerSamples.back().y, 1.5f), "spline ends exactly at destination waypoint");
		// Centripetal Catmull-Rom should stay smoothly bounded without wild overshoot on a 90-degree turn.
		bool bounded = true;
		for (const Vec2& s : cornerSamples)
			if (s.x < 0.3f || s.x > 1.8f || s.y < 0.2f || s.y > 1.7f)
				bounded = false;
		check(bounded, "centripetal Catmull-Rom stays smoothly bounded through 90-degree corner");

		// Turn numeral font scaling tests
		const float destSmall = MapView::turnNumeralFontSize(20.0f, true);
		const float destLarge = MapView::turnNumeralFontSize(90.0f, true);
		const float nodeLarge = MapView::turnNumeralFontSize(90.0f, false);
		check(destLarge > destSmall && destSmall >= 15.0f && destLarge <= 52.0f, "destination turn numeral scales with projected tile size");
		check(destLarge > nodeLarge && nodeLarge >= 10.0f, "destination turn numeral is bolder/larger than intermediate turn nodes");
	}

	// Retail XML camera & city visual defines: defaults, XML parsing, clamping, and application.
	{
		const auto near = [](float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; };
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();

		// 1. Safe BTS defaults on MapSnapshot
		const MapSnapshot defaults;
		check(near(defaults.cameraNearFarPlaneRatio, 100.0f), "MapSnapshot defaults CAMERA_NEAR_FAR_PLANE_RATIO to 100");
		check(near(defaults.cameraMaxDistance, 12000.0f), "MapSnapshot defaults CAMERA_MAX_DISTANCE to 12000");
		check(near(defaults.cameraBattleDistance, 900.0f), "MapSnapshot defaults CAMERA_BATTLE_ZOOM_IN_DISTANCE to 900");
		check(near(defaults.cameraMinScrollSpeed, 300.0f), "MapSnapshot defaults CAMERA_MIN_SCROLL_SPEED to 300");
		check(near(defaults.cameraMaxScrollSpeed, 1800.0f), "MapSnapshot defaults CAMERA_MAX_SCROLL_SPEED to 1800");
		check(near(defaults.cityBuildingScale, 1.0f), "MapSnapshot defaults CITY_BUILDING_SCALE to 1.0");
		check(near(defaults.cityGroundZOffsetHills, 0.0f), "MapSnapshot defaults CITY_GROUND_ZOFFSET_HILLS to 0.0");
		check(near(defaults.cityGroundZOffsetPlains, 0.0f), "MapSnapshot defaults CITY_GROUND_ZOFFSET_PLAINS to 0.0");
		check(near(defaults.cityWallsMaxRadius, 120.0f), "MapSnapshot defaults CITY_WALLS_MAX_RADIUS to 120.0");
		check(near(defaults.cityTwist, -0.7853982f, 1e-5f), "MapSnapshot defaults CITY_TWIST to -pi/4");

		// 2. GlobalDefines XML parsing for camera defines (comments, overrides, invalid)
		const std::string globalDefinesXml = R"(
			<Civ4Defines>
				<!-- <Define><DefineName>CAMERA_NEAR_FAR_PLANE_RATIO</DefineName><fDefineFloatVal>999</fDefineFloatVal></Define> -->
				<Define><DefineName>CAMERA_NEAR_FAR_PLANE_RATIO</DefineName><fDefineFloatVal> 150.5 </fDefineFloatVal></Define>
				<Define><DefineName>CAMERA_MAX_DISTANCE</DefineName><fDefineFloatVal>15000</fDefineFloatVal></Define>
				<Define><DefineName>CAMERA_BATTLE_ZOOM_IN_DISTANCE</DefineName><fDefineFloatVal>750</fDefineFloatVal></Define>
				<Define><DefineName>CAMERA_MIN_SCROLL_SPEED</DefineName><fDefineFloatVal>250</fDefineFloatVal></Define>
				<Define><DefineName>CAMERA_MAX_SCROLL_SPEED</DefineName><fDefineFloatVal>2400</fDefineFloatVal></Define>
				<Define><DefineName>BROKEN_DEFINE</DefineName><fDefineFloatVal>not_a_float</fDefineFloatVal></Define>
			</Civ4Defines>
		)";
		check(MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_NEAR_FAR_PLANE_RATIO") &&
			near(*MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_NEAR_FAR_PLANE_RATIO"), 150.5f),
			"parseXmlDefineFloat parses CAMERA_NEAR_FAR_PLANE_RATIO and ignores commented entry");
		check(MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MAX_DISTANCE") &&
			near(*MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MAX_DISTANCE"), 15000.0f),
			"parseXmlDefineFloat parses CAMERA_MAX_DISTANCE");
		check(MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_BATTLE_ZOOM_IN_DISTANCE") &&
			near(*MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_BATTLE_ZOOM_IN_DISTANCE"), 750.0f),
			"parseXmlDefineFloat parses CAMERA_BATTLE_ZOOM_IN_DISTANCE");
		check(MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MIN_SCROLL_SPEED") &&
			near(*MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MIN_SCROLL_SPEED"), 250.0f),
			"parseXmlDefineFloat parses CAMERA_MIN_SCROLL_SPEED");
		check(MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MAX_SCROLL_SPEED") &&
			near(*MapView::parseXmlDefineFloat(globalDefinesXml, "CAMERA_MAX_SCROLL_SPEED"), 2400.0f),
			"parseXmlDefineFloat parses CAMERA_MAX_SCROLL_SPEED");
		check(!MapView::parseXmlDefineFloat(globalDefinesXml, "BROKEN_DEFINE").has_value(),
			"parseXmlDefineFloat rejects non-numeric float values");

		// 3. CIV4DetailManager XML parsing for city visual & camera max faders
		const std::string detailXml = R"(
			<DetailManager>
				<Fader>
					<Name>CITY_BUILDING_SCALE</Name>
					<Key>700, 1.25</Key>
				</Fader>
				<!-- <Fader><Name>CITY_TWIST</Name><Key>0, 3.14</Key></Fader> -->
				<Fader>
					<Name>CITY_GROUND_ZOFFSET_HILLS</Name>
					<Key>0, -4.5</Key>
				</Fader>
				<Fader>
					<Name>CITY_GROUND_ZOFFSET_PLAINS</Name>
					<Key>1.25</Key>
				</Fader>
				<Fader>
					<Name>CITY_WALLS_MAX_RADIUS</Name>
					<Key>0, 95.0</Key>
				</Fader>
				<Fader>
					<Name>CITY_TWIST</Name>
					<Key>0, -0.5235988</Key>
				</Fader>
				<Fader>
					<Name>CAMERA_MAX_DISTANCE</Name>
					<Key>0, 14000</Key>
				</Fader>
				<Fader>
					<Name>BAD_FADER</Name>
					<Key>0, abc</Key>
				</Fader>
			</DetailManager>
		)";
		check(MapView::parseDetailManagerFloat(detailXml, "CITY_BUILDING_SCALE") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CITY_BUILDING_SCALE"), 1.25f),
			"parseDetailManagerFloat parses pair Key for CITY_BUILDING_SCALE");
		check(MapView::parseDetailManagerFloat(detailXml, "CITY_GROUND_ZOFFSET_HILLS") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CITY_GROUND_ZOFFSET_HILLS"), -4.5f),
			"parseDetailManagerFloat parses negative CITY_GROUND_ZOFFSET_HILLS");
		check(MapView::parseDetailManagerFloat(detailXml, "CITY_GROUND_ZOFFSET_PLAINS") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CITY_GROUND_ZOFFSET_PLAINS"), 1.25f),
			"parseDetailManagerFloat parses single-value Key for CITY_GROUND_ZOFFSET_PLAINS");
		check(MapView::parseDetailManagerFloat(detailXml, "CITY_WALLS_MAX_RADIUS") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CITY_WALLS_MAX_RADIUS"), 95.0f),
			"parseDetailManagerFloat parses CITY_WALLS_MAX_RADIUS");
		check(MapView::parseDetailManagerFloat(detailXml, "CITY_TWIST") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CITY_TWIST"), -0.5235988f, 1e-5f),
			"parseDetailManagerFloat parses negative CITY_TWIST and ignores comments");
		check(MapView::parseDetailManagerFloat(detailXml, "CAMERA_MAX_DISTANCE") &&
			near(*MapView::parseDetailManagerFloat(detailXml, "CAMERA_MAX_DISTANCE"), 14000.0f),
			"parseDetailManagerFloat parses CAMERA_MAX_DISTANCE");
		check(!MapView::parseDetailManagerFloat(detailXml, "BAD_FADER").has_value(),
			"parseDetailManagerFloat rejects invalid value");
		check(!MapView::parseDetailManagerFloat(detailXml, "MISSING_FADER").has_value(),
			"parseDetailManagerFloat returns nullopt for missing fader");

		// 4. Camera define clamping & application tests
		check(near(MapWindow::clampCameraNearFarPlaneRatio(0.0f), 100.0f) &&
			near(MapWindow::clampCameraNearFarPlaneRatio(nan), 100.0f) &&
			near(MapWindow::clampCameraNearFarPlaneRatio(2.0f), 10.0f) &&
			near(MapWindow::clampCameraNearFarPlaneRatio(50000.0f), 10000.0f),
			"clampCameraNearFarPlaneRatio handles invalid, low, and high values");
		check(near(MapWindow::clampCameraMaxDistance(-5.0f), 12000.0f) &&
			near(MapWindow::clampCameraMaxDistance(10.0f), 100.0f) &&
			near(MapWindow::clampCameraMaxDistance(500000.0f), 100000.0f),
			"clampCameraMaxDistance handles invalid, low, and high values");
		check(near(MapWindow::clampCameraBattleDistance(0.0f), 900.0f) &&
			near(MapWindow::clampCameraBattleDistance(20.0f), 100.0f) &&
			near(MapWindow::clampCameraBattleDistance(99999.0f), 20000.0f),
			"clampCameraBattleDistance handles invalid, low, and high values");
		const auto [invMin, invMax] = MapWindow::clampCameraScrollSpeeds(2000.0f, 500.0f);
		check(near(invMin, 2000.0f) && near(invMax, 2000.0f), "clampCameraScrollSpeeds ensures max >= min");
		const auto [nanMin, nanMax] = MapWindow::clampCameraScrollSpeeds(nan, -10.0f);
		check(near(nanMin, 300.0f) && near(nanMax, 1800.0f), "clampCameraScrollSpeeds falls back to BTS defaults on invalid input");

		// Clip planes: normal distance honors ratio; very close distance clamps nearZ and scales farZ by ratio.
		const auto clipNormal = MapWindow::computeClipPlanes(2000.0f, 100.0f);
		check(near(clipNormal.farZ, 41000.0f) && near(clipNormal.nearZ, 410.0f) && near(clipNormal.farZ / clipNormal.nearZ, 100.0f),
			"computeClipPlanes derives nearZ = farZ / ratio at normal distance");
		const auto clipTightRatio = MapWindow::computeClipPlanes(100.0f, 5000.0f);
		check(near(clipTightRatio.nearZ, 10.0f) && near(clipTightRatio.farZ, 50000.0f),
			"computeClipPlanes enforces minNear floor and preserves farZ/nearZ ratio");

		// Farthest zoom: honors cameraTopDistance floor on small maps and cameraMaxDistance cap on huge maps.
		const float smallMapZoom = MapWindow::computeFarthestZoom(2400.0f, 1800.0f, 120.0f, 700.0f, 7000.0f, 12000.0f);
		const float hugeMapZoom = MapWindow::computeFarthestZoom(15360.0f, 9600.0f, 120.0f, 700.0f, 7000.0f, 12000.0f);
		const float modCapZoom = MapWindow::computeFarthestZoom(15360.0f, 9600.0f, 120.0f, 700.0f, 7000.0f, 5000.0f);
		check(near(smallMapZoom, 7000.0f), "computeFarthestZoom uses cameraTopDistance floor on small maps");
		check(near(hugeMapZoom, 12000.0f), "computeFarthestZoom caps large maps at CAMERA_MAX_DISTANCE");
		check(near(modCapZoom, 5000.0f), "computeFarthestZoom honors lower mod CAMERA_MAX_DISTANCE");

		// Battle zoom distance scales with CAMERA_BATTLE_ZOOM_IN_DISTANCE.
		const float battleDefault = MapWindow::computeBattleZoomDistance(900.0f, 120.0f, 12000.0f);
		const float battleDouble = MapWindow::computeBattleZoomDistance(1800.0f, 120.0f, 12000.0f);
		check(near(battleDouble, battleDefault * 2.0f, 0.1f) && battleDefault > 120.0f && battleDefault < 700.0f,
			"computeBattleZoomDistance scales proportionally with CAMERA_BATTLE_ZOOM_IN_DISTANCE");

		// Scroll speed interpolates linearly between min and max across zoom range.
		check(near(MapWindow::computeScrollSpeed(700.0f, 700.0f, 12000.0f, 300.0f, 1800.0f), 300.0f),
			"computeScrollSpeed returns min speed at closest zoom");
		check(near(MapWindow::computeScrollSpeed(12000.0f, 700.0f, 12000.0f, 300.0f, 1800.0f), 1800.0f),
			"computeScrollSpeed returns max speed at farthest zoom");
		check(near(MapWindow::computeScrollSpeed(6350.0f, 700.0f, 12000.0f, 300.0f, 1800.0f), 1050.0f),
			"computeScrollSpeed interpolates linearly at mid zoom");

		// 5. City visual define clamping & application tests
		check(near(MapView::clampCityBuildingScale(0.0f), 1.0f) &&
			near(MapView::clampCityBuildingScale(nan), 1.0f) &&
			near(MapView::clampCityBuildingScale(0.01f), 0.1f) &&
			near(MapView::clampCityBuildingScale(20.0f), 5.0f),
			"clampCityBuildingScale clamps to [0.1, 5.0] with 1.0 fallback");
		check(near(MapView::selectCityGroundZOffset(true, -12.0f, 3.0f), -12.0f) &&
			near(MapView::selectCityGroundZOffset(false, -12.0f, 3.0f), 3.0f) &&
			near(MapView::selectCityGroundZOffset(true, -999.0f, 0.0f), -50.0f) &&
			near(MapView::selectCityGroundZOffset(false, 0.0f, inf), 0.0f),
			"selectCityGroundZOffset selects hills vs plains and clamps to [-50, 50]");
		check(near(MapView::clampCityWallsMaxRadius(-10.0f), 120.0f) &&
			near(MapView::clampCityWallsMaxRadius(1.0f), 10.0f) &&
			near(MapView::clampCityWallsMaxRadius(5000.0f), 1000.0f),
			"clampCityWallsMaxRadius clamps to [10, 1000] with 120.0 fallback");
		check(near(MapView::clampCityTwist(nan), -0.7853982f, 1e-5f) &&
			near(MapView::clampCityTwist(100.0f), 2.0f * std::numbers::pi_v<float>, 1e-4f) &&
			near(MapView::clampCityTwist(-100.0f), -2.0f * std::numbers::pi_v<float>, 1e-4f),
			"clampCityTwist clamps to [-2pi, 2pi] with -pi/4 fallback");

		const Vec3 wallCenter{ 100.0f, 200.0f, 0.0f };
		const Vec3 insideCorner = MapView::clampCityWallCorner(wallCenter, { 130.0f, 240.0f, 0.0f }, 120.0f);
		check(near(insideCorner.x, 130.0f) && near(insideCorner.y, 240.0f),
			"clampCityWallCorner leaves corners within CITY_WALLS_MAX_RADIUS unchanged");
		const Vec3 outsideCorner = MapView::clampCityWallCorner(wallCenter, { 250.0f, 400.0f, 0.0f }, 100.0f);
		const float clampedRadius = std::hypot(outsideCorner.x - wallCenter.x, outsideCorner.y - wallCenter.y);
		check(near(clampedRadius, 100.0f, 1e-2f) && near(outsideCorner.x, 160.0f, 1e-2f) && near(outsideCorner.y, 280.0f, 1e-2f),
			"clampCityWallCorner radially clamps corners exceeding CITY_WALLS_MAX_RADIUS");
	}

	if (!failures) std::puts("flag_art_test: all passed");
	return failures ? 1 : 0;
}
