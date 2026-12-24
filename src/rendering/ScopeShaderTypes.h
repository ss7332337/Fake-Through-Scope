#pragma once

#include <DirectXMath.h>
#include <cstddef>
#include <cstdint>

namespace FTS::Rendering
{
	enum ScopeShaderFlags : std::uint32_t
	{
		kFlagNone                = 0u,
		kFlagEnableMerge         = 1u << 0,
		kFlagIsCircle            = 1u << 1,
		kFlagEnableNV            = 1u << 2,
		kFlagScaleReticleZoom    = 1u << 3,
		kFlagChromaticAberration = 1u << 4,
		kFlagUseLocalUvMask      = 1u << 5,
		kFlagEnableZMove         = 1u << 6,
		kFlagHdrLinearOutput     = 1u << 7,
		kFlagReticleTextureIsSrgb = 1u << 8,
		kFlagEnableThermal        = 1u << 9,
		kFlagThermalHasWorldDepth = 1u << 10,
		kFlagThermalHasActors     = 1u << 11,
		kFlagThermalNucActive     = 1u << 12,
		kFlagThermalNucFrozen     = 1u << 13,
		kFlagThermalCanGather     = 1u << 14
	};

	enum class ScopeRenderMode : std::uint32_t
	{
		kDisabled = 0,
		kWeaponCarrierMesh = 1,   // Weapon's own 3D glass BSTriShape (O(1) hardware binding or legacy signature)
		kBuiltinHollowEyepiece = 2, // Procedural 3D hollow eyepiece housing + 3D lens disc (for solid merged vanilla scopes)
		kLegacy2DFullscreen = 3   // Backward-compatible 2D screen-space circle/rect mode
	};

	// Byte-exact mirror of HLSL `cbuffer ScopeFrameCB : register(b5)` in ScopeCommon.hlsli.
	struct alignas(16) ScopeFrameCB
	{
		// 0x00
		DirectX::XMFLOAT2 screenSize{ 1920.0f, 1080.0f };
		DirectX::XMFLOAT2 invScreenSize{ 1.0f / 1920.0f, 1.0f / 1080.0f };
		// 0x10
		DirectX::XMFLOAT2 regionOriginUV{ 0.0f, 0.0f };
		DirectX::XMFLOAT2 regionInvExtentUV{ 1.0f, 1.0f };
		// 0x20
		DirectX::XMFLOAT2 scopeCenterUV{ 0.5f, 0.5f };
		DirectX::XMFLOAT2 reticleOffsetUV{ 0.0f, 0.0f };
		// 0x30
		float zoom{ 2.0f };
		float reticleScale{ 1.0f };
		float camDepth{ 1.0f };
		float aspectRatio{ 16.0f / 9.0f };
		// 0x40
		float parallaxRadius{ 0.95f };
		float parallaxSoftness{ 0.20f };
		float parallaxStrength{ 1.0f };
		float parallaxMaxTravel{ 1.5f };
		// 0x50
		DirectX::XMFLOAT2 eyeOffsetUV{ 0.0f, 0.0f };
		float chromaticStrength{ 0.004f };
		float distortionStrength{ 0.0f };
		// 0x60
		float nvIntensity{ 2.5f };
		float vignetteStrength{ 0.25f };
		float lensRadiusUV{ 0.18f };
		float zMoveFactor{ 1.0f };
		// 0x70
		std::uint32_t flags{ kFlagEnableMerge | kFlagIsCircle };
		std::uint32_t mode{ static_cast<std::uint32_t>(ScopeRenderMode::kWeaponCarrierMesh) };
		DirectX::XMFLOAT2 scopeOffsetUV{ 0.0f, 0.0f };
		// 0x80
		DirectX::XMFLOAT4 scopeRectUV{ 0.35f, 0.25f, 0.65f, 0.75f };
		// 0x90.0xCF
		DirectX::XMFLOAT4X4 builtinWorldViewProj{
			1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 1, 0,
			0, 0, 0, 1
		};
		// 0xD0
		DirectX::XMFLOAT4 rimColor{ 0.09f, 0.095f, 0.10f, 1.0f };
		// 0xE0
		float transitionAlpha{ 1.0f };
		float authoredZoom{ 2.0f };
		float thermalColdPivot{ 0.27f };
		float thermalOutlineStrength{ 0.0f };
		// 0xF0
		DirectX::XMFLOAT4 thermalViewport{ 0.0f, 0.0f, 1920.0f, 1080.0f };
		// 0x100
		DirectX::XMFLOAT4 thermalDepthParams{ 1.0005f, -14.0f, 0.0f, 1.0f };
		// 0x110
		DirectX::XMFLOAT2 thermalJitterUV{ 0.0f, 0.0f };
		float thermalTime{ 0.0f };
		float thermalDrift{ 0.0f };
		// 0x120
		DirectX::XMFLOAT4 thermalSunDirWeight{ 0.0f, 0.0f, 1.0f, 0.0f };
		// 0x130
		float thermalContrast{ 1.15f };
		float thermalNoise{ 0.035f };
		float thermalHalo{ 0.35f };
		float thermalSharpness{ 0.55f };
		// 0x140
		std::uint32_t thermalPalette{ 0 };
		std::uint32_t thermalSensorGrid{ 0 };
		float thermalNucProgress{ 0.0f };
		float thermalAtmExtinction{ 1.0f };
		// 0x150: source offset in scene-copy pixels, active square size, history weight
		DirectX::XMFLOAT4 temporalRegion{};
		// 0x160: current origin minus previous origin in source pixels, previous side, mode (0 resolved, 1 external, 2 pre-upscale)
		DirectX::XMINT4 temporalHistory{};
		// 0x170: source offset in the 256px capture, phase index and valid phase count
		// Mode 2 uses Q16 pixel jitter xy, history scale and zero instead.
		DirectX::XMINT4 reconstruction{};
	};

	static_assert(sizeof(ScopeFrameCB) == 0x180, "ScopeFrameCB must be 384 bytes (24 x 16)");
	static_assert(sizeof(ScopeFrameCB) % 16 == 0, "ScopeFrameCB must be 16-byte aligned");
	static_assert(offsetof(ScopeFrameCB, regionOriginUV) == 0x10);
	static_assert(offsetof(ScopeFrameCB, scopeCenterUV) == 0x20);
	static_assert(offsetof(ScopeFrameCB, zoom) == 0x30);
	static_assert(offsetof(ScopeFrameCB, parallaxRadius) == 0x40);
	static_assert(offsetof(ScopeFrameCB, eyeOffsetUV) == 0x50);
	static_assert(offsetof(ScopeFrameCB, nvIntensity) == 0x60);
	static_assert(offsetof(ScopeFrameCB, flags) == 0x70);
	static_assert(offsetof(ScopeFrameCB, scopeRectUV) == 0x80);
	static_assert(offsetof(ScopeFrameCB, builtinWorldViewProj) == 0x90);
	static_assert(offsetof(ScopeFrameCB, rimColor) == 0xD0);
	static_assert(offsetof(ScopeFrameCB, transitionAlpha) == 0xE0);
	static_assert(offsetof(ScopeFrameCB, authoredZoom) == 0xE4);
	static_assert(offsetof(ScopeFrameCB, thermalColdPivot) == 0xE8);
	static_assert(offsetof(ScopeFrameCB, thermalViewport) == 0xF0);
	static_assert(offsetof(ScopeFrameCB, thermalDepthParams) == 0x100);
	static_assert(offsetof(ScopeFrameCB, thermalJitterUV) == 0x110);
	static_assert(offsetof(ScopeFrameCB, thermalSunDirWeight) == 0x120);
	static_assert(offsetof(ScopeFrameCB, thermalContrast) == 0x130);
	static_assert(offsetof(ScopeFrameCB, thermalPalette) == 0x140);
	static_assert(offsetof(ScopeFrameCB, temporalRegion) == 0x150);
	static_assert(offsetof(ScopeFrameCB, temporalHistory) == 0x160);
	static_assert(offsetof(ScopeFrameCB, reconstruction) == 0x170);

	struct BuiltinLensVertex
	{
		DirectX::XMFLOAT3 pos;
		DirectX::XMFLOAT2 uv;
		DirectX::XMFLOAT3 normal;
		float partId;
	};
	static_assert(sizeof(BuiltinLensVertex) == 36);
}
