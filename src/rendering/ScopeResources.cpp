#include "rendering/ScopeResources.h"
#include "DDSTextureLoader11.h"
#include "EmbeddedShaders.h"
#include "WICTextureLoader11.h"

#include <d3dcompiler.h>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <vector>

namespace FTS::Rendering
{
	namespace
	{
		bool LoadOrCompileBlob(
			const wchar_t* csoPath,
			std::string_view embeddedBody,
			const char* targetProfile,
			Microsoft::WRL::ComPtr<ID3DBlob>& outBlob)
		{
			outBlob.Reset();
			if (csoPath && std::filesystem::exists(csoPath)) {
				if (SUCCEEDED(::D3DReadFileToBlob(csoPath, outBlob.ReleaseAndGetAddressOf())) && outBlob) {
					return true;
				}
			}

			constexpr std::string_view kCommonSrc{ EmbeddedShaders::kCommonHLSL };
			std::string fullSource;
			fullSource.reserve(kCommonSrc.size() + embeddedBody.size() + 4);
			fullSource.append(kCommonSrc);
			fullSource.push_back('\n');
			fullSource.append(embeddedBody);

			Microsoft::WRL::ComPtr<ID3DBlob> errorBlob;
			const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
			const HRESULT hr = ::D3DCompile(
				fullSource.data(),
				fullSource.size(),
				"FTS_EmbeddedShader",
				nullptr,
				nullptr,
				"main",
				targetProfile,
				flags,
				0,
				outBlob.ReleaseAndGetAddressOf(),
				errorBlob.ReleaseAndGetAddressOf());

			if (FAILED(hr)) {
				const char* errMsg = errorBlob ? static_cast<const char*>(errorBlob->GetBufferPointer()) : "unknown";
				logger::error("Shader compile failed ({}): {}", targetProfile, errMsg);
				return false;
			}
			return true;
		}

		DXGI_FORMAT ResolveCompatibleSRVFormat(DXGI_FORMAT texFmt, DXGI_FORMAT rtvFmt) noexcept
		{
			if (rtvFmt != DXGI_FORMAT_UNKNOWN) {
				return rtvFmt;
			}
			switch (texFmt) {
			case DXGI_FORMAT_R8G8B8A8_TYPELESS:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			case DXGI_FORMAT_B8G8R8A8_TYPELESS:
				return DXGI_FORMAT_B8G8R8A8_UNORM;
			case DXGI_FORMAT_R16G16B16A16_TYPELESS:
				return DXGI_FORMAT_R16G16B16A16_FLOAT;
			case DXGI_FORMAT_R10G10B10A2_TYPELESS:
				return DXGI_FORMAT_R10G10B10A2_UNORM;
			default:
				return texFmt;
			}
		}

		std::wstring Utf8ToWide(std::string_view str)
		{
			if (str.empty()) {
				return {};
			}
			const int needed = ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
			if (needed <= 0) {
				return {};
			}
			std::wstring wide(static_cast<std::size_t>(needed), L'\0');
			::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), wide.data(), needed);
			return wide;
		}
	}

	bool ScopeResources::IsHdrFloatRtv(ID3D11RenderTargetView* rtv) noexcept
	{
		if (!rtv) {
			return false;
		}
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtv->GetDesc(&rtvDesc);
		DXGI_FORMAT fmt = rtvDesc.Format;
		if (fmt == DXGI_FORMAT_UNKNOWN) {
			Microsoft::WRL::ComPtr<ID3D11Resource> res;
			rtv->GetResource(res.ReleaseAndGetAddressOf());
			Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
			if (res && SUCCEEDED(res.As(&tex)) && tex) {
				D3D11_TEXTURE2D_DESC td{};
				tex->GetDesc(&td);
				fmt = td.Format;
			}
		}
		return fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ||
		       fmt == DXGI_FORMAT_R16G16B16A16_TYPELESS ||
		       fmt == DXGI_FORMAT_R32G32B32A32_FLOAT ||
		       fmt == DXGI_FORMAT_R11G11B10_FLOAT;
	}

	bool ScopeResources::Initialize(ID3D11Device* device)
	{
		if (m_initialized) {
			return true;
		}
		if (!device) {
			return false;
		}
		if (!CompileOrLoadShaders(device)) {
			return false;
		}
		if (!CreatePipelineStates(device)) {
			return false;
		}
		if (!CreateProceduralFallbackReticle(device)) {
			return false;
		}
		if (!EnsureBuiltinEyepieceMesh(device, 1.45f, 1.75f, 2.20f)) {
			return false;
		}

		if (!CreateTemporalResources(device)) {
			logger::warn("Temporal filter unavailable, using the original scene copy");
			m_historyRTV = {};
			m_historySRV = {};
			m_temporalPS.Reset();
		}
		m_initialized = true;
		logger::info("ScopeResources initialized successfully");
		return true;
	}

	void ScopeResources::Reset() noexcept
	{
		m_initialized = false;
		m_reconstruction = {};
		m_triedReconstruction = false;
		m_builtinLensVS.Reset();
		m_builtinLensLayout.Reset();
		m_unifiedLensPS.Reset();
		m_carrierPS.Reset();
		m_carrierUvPS.Reset();
		m_fullscreenVS.Reset();
		m_legacy2DPS.Reset();
		m_temporalPS.Reset();
		m_historyRTV = {};
		m_historySRV = {};
		m_alphaBlend.Reset();
		m_opaqueBlend.Reset();
		m_noColorWriteBlend.Reset();
		m_depthDisabled.Reset();
		m_thermalWriteDSS.Reset();
		m_rasterNoCull.Reset();
		m_samLinearClamp.Reset();
		m_samReticle.Reset();
		m_frameCB.Reset();
		for (auto& cb : m_capturedVSCBs) cb.Reset();
		m_capturedVSCBSizes.fill(0);
		m_sceneCopyTex.Reset();
		m_sceneCopySRV.Reset();
		m_sceneCopyWidth = 0;
		m_sceneCopyHeight = 0;
		m_thermalActorTex.Reset();
		m_thermalActorDSV.Reset();
		m_thermalActorDepthSRV.Reset();
		m_thermalActorStencilSRV.Reset();
		m_thermalWorldTex.Reset();
		m_thermalWorldDepthSRV.Reset();
		m_thermalWidth = 0;
		m_thermalHeight = 0;
		m_thermalDsvFormat = DXGI_FORMAT_UNKNOWN;
		m_thermalSupportsGather = false;
		m_builtinVB.Reset();
		m_builtinIB.Reset();
		m_cachedInnerRadius = -1.0f;
		m_cachedInnerHeight = -1.0f;
		m_cachedOuterRadius = -1.0f;
		m_cachedTubeDepth = -1.0f;
		m_cachedIsRectangular = false;
		InvalidateReticleCache();
		m_fallbackReticleSRV.Reset();
		m_emptyReticleSRV.Reset();
	}

	bool ScopeResources::InitializeReconstruction(ID3D11Device* device)
	{
		if (m_triedReconstruction) return m_reconstruction.shader != nullptr;
		m_triedReconstruction = true;
		Reconstruction resources{};
		ComPtrBlob blob;
		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeReconstruct_PS.cso", EmbeddedShaders::kReconstructPS, "ps_5_0", blob) ||
			FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, resources.shader.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Every phase keeps its own depth and backward motion on the same grid.
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = kCaptureSize;
		desc.MipLevels = desc.SampleDesc.Count = 1;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.ArraySize = 8;
		for (std::size_t i = 0; i < resources.input.size(); ++i) {
			desc.Format = kCaptureFormats[i];
			if (FAILED(device->CreateTexture2D(&desc, nullptr, resources.input[i].ReleaseAndGetAddressOf())) ||
				FAILED(device->CreateShaderResourceView(resources.input[i].Get(), nullptr, resources.inputSRV[i].ReleaseAndGetAddressOf()))) {
				return false;
			}
		}
		desc.Width = desc.Height = kHistorySize;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
		for (std::size_t i = 0; i < resources.outputSRV.size(); ++i) {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			if (FAILED(device->CreateTexture2D(&desc, nullptr, texture.ReleaseAndGetAddressOf())) ||
				FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, resources.outputSRV[i].ReleaseAndGetAddressOf())) ||
				FAILED(device->CreateRenderTargetView(texture.Get(), nullptr, resources.outputRTV[i].ReleaseAndGetAddressOf()))) {
				return false;
			}
		}
		m_reconstruction = std::move(resources);
		return true;
	}

	bool ScopeResources::CreateTemporalResources(ID3D11Device* device)
	{
		ComPtrBlob blob;
		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeTemporal_PS.cso", EmbeddedShaders::kTemporalPS, "ps_5_0", blob) ||
			FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_temporalPS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Fixed 4 MiB pair. The viewport shrinks with zoom without reallocating on wheel input.
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = kHistorySize;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		for (std::size_t i = 0; i < m_historySRV.size(); ++i) {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			if (FAILED(device->CreateTexture2D(&desc, nullptr, texture.ReleaseAndGetAddressOf())) ||
				FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, m_historySRV[i].ReleaseAndGetAddressOf())) ||
				FAILED(device->CreateRenderTargetView(texture.Get(), nullptr, m_historyRTV[i].ReleaseAndGetAddressOf()))) {
				return false;
			}
		}
		return true;
	}

	bool ScopeResources::CompileOrLoadShaders(ID3D11Device* device)
	{
		ComPtrBlob blob;

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeLens_VS.cso", EmbeddedShaders::kBuiltinLensVS, "vs_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_builtinLensVS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		constexpr D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT,       0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		};
		if (FAILED(device->CreateInputLayout(layoutDesc, static_cast<UINT>(std::size(layoutDesc)),
				blob->GetBufferPointer(), blob->GetBufferSize(), m_builtinLensLayout.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeLens_PS.cso", EmbeddedShaders::kLensPS, "ps_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_unifiedLensPS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeCarrier_PS.cso", EmbeddedShaders::kCarrierPS, "ps_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_carrierPS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeCarrierUV_PS.cso", EmbeddedShaders::kCarrierUvPS, "ps_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_carrierUvPS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeFullscreen_VS.cso", EmbeddedShaders::kFullscreenVS, "vs_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_fullscreenVS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (!LoadOrCompileBlob(L"Data\\Shaders\\XiFeiLi\\ScopeLegacy_PS.cso", EmbeddedShaders::kLegacyPS, "ps_5_0", blob)) {
			return false;
		}
		if (FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, m_legacy2DPS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		return true;
	}

	bool ScopeResources::CreatePipelineStates(ID3D11Device* device)
	{
		// Constant buffer for ScopeFrameCB
		D3D11_BUFFER_DESC cbDesc{};
		cbDesc.ByteWidth = sizeof(ScopeFrameCB);
		cbDesc.Usage = D3D11_USAGE_DYNAMIC;
		cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(device->CreateBuffer(&cbDesc, nullptr, m_frameCB.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Alpha blend (preserve destination alpha channel for ENB / FXAA / Upscalers)
		D3D11_BLEND_DESC blendDesc{};
		auto& rt0 = blendDesc.RenderTarget[0];
		rt0.BlendEnable = TRUE;
		rt0.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		rt0.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		rt0.BlendOp = D3D11_BLEND_OP_ADD;
		rt0.SrcBlendAlpha = D3D11_BLEND_ZERO;
		rt0.DestBlendAlpha = D3D11_BLEND_ONE;
		rt0.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		rt0.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		if (FAILED(device->CreateBlendState(&blendDesc, m_alphaBlend.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Opaque blend (preserve destination alpha / write RGB)
		blendDesc.RenderTarget[0].BlendEnable = FALSE;
		if (FAILED(device->CreateBlendState(&blendDesc, m_opaqueBlend.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Zero color-write blend for thermal actor depth-stencil replay (IndependentBlendEnable=FALSE disables all bound MRTs)
		D3D11_BLEND_DESC noColorDesc{};
		noColorDesc.IndependentBlendEnable = FALSE;
		noColorDesc.RenderTarget[0].BlendEnable = FALSE;
		noColorDesc.RenderTarget[0].RenderTargetWriteMask = 0;
		if (FAILED(device->CreateBlendState(&noColorDesc, m_noColorWriteBlend.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Depth disabled state (cached once; never created per-frame)
		D3D11_DEPTH_STENCIL_DESC dsDesc{};
		dsDesc.DepthEnable = FALSE;
		dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		dsDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		dsDesc.StencilEnable = FALSE;
		if (FAILED(device->CreateDepthStencilState(&dsDesc, m_depthDisabled.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Thermal actor replay depth-stencil state (writes depth with LESS_EQUAL and 8-bit thermal stencil ref on pass)
		D3D11_DEPTH_STENCIL_DESC thDsDesc{};
		thDsDesc.DepthEnable = TRUE;
		thDsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		thDsDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		thDsDesc.StencilEnable = TRUE;
		thDsDesc.StencilReadMask = 0xFF;
		thDsDesc.StencilWriteMask = 0xFF;
		thDsDesc.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
		thDsDesc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
		thDsDesc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
		thDsDesc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
		thDsDesc.BackFace = thDsDesc.FrontFace;
		if (FAILED(device->CreateDepthStencilState(&thDsDesc, m_thermalWriteDSS.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// No-cull, scissor-off rasterizer state
		D3D11_RASTERIZER_DESC rsDesc{};
		rsDesc.FillMode = D3D11_FILL_SOLID;
		rsDesc.CullMode = D3D11_CULL_NONE;
		rsDesc.DepthClipEnable = TRUE;
		rsDesc.ScissorEnable = FALSE;
		if (FAILED(device->CreateRasterizerState(&rsDesc, m_rasterNoCull.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Scene sampler (Anisotropic clamp)
		D3D11_SAMPLER_DESC sampDesc{};
		sampDesc.Filter = D3D11_FILTER_ANISOTROPIC;
		sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampDesc.MaxAnisotropy = 16;
		sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
		if (FAILED(device->CreateSamplerState(&sampDesc, m_samLinearClamp.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Reticle sampler (Anisotropic transparent border)
		sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
		sampDesc.BorderColor[0] = 0.0f;
		sampDesc.BorderColor[1] = 0.0f;
		sampDesc.BorderColor[2] = 0.0f;
		sampDesc.BorderColor[3] = 0.0f;
		if (FAILED(device->CreateSamplerState(&sampDesc, m_samReticle.ReleaseAndGetAddressOf()))) {
			return false;
		}

		return true;
	}

	bool ScopeResources::CreateProceduralFallbackReticle(ID3D11Device* device)
	{
		// Crisp 256x256 procedural precision mil-dot crosshair so newly authored patches work immediately with zero external DDS.
		constexpr UINT kSize = 256;
		constexpr int kHalf = static_cast<int>(kSize / 2);
		std::vector<std::uint32_t> pixels(kSize * kSize, 0x00000000u);

		auto setPixel = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
			if (x >= 0 && x < static_cast<int>(kSize) && y >= 0 && y < static_cast<int>(kSize)) {
				pixels[static_cast<std::size_t>(y) * kSize + static_cast<std::size_t>(x)] =
					(static_cast<std::uint32_t>(a) << 24) |
					(static_cast<std::uint32_t>(b) << 16) |
					(static_cast<std::uint32_t>(g) << 8) |
					static_cast<std::uint32_t>(r);
			}
		};

		// Fine dark outer stadia + illuminated red center dot & micro-cross
		for (int i = 0; i < static_cast<int>(kSize); ++i) {
			const int dist = std::abs(i - kHalf);
			if (dist >= 8 && dist <= 118) {
				const std::uint8_t alpha = dist > 56 ? 235 : 190;
				setPixel(kHalf, i, 15, 15, 15, alpha);
				setPixel(i, kHalf, 15, 15, 15, alpha);
				if (dist > 56) {
					setPixel(kHalf - 1, i, 15, 15, 15, alpha);
					setPixel(i, kHalf - 1, 15, 15, 15, alpha);
				}
			}
		}
		// Mil hash ticks every 16 px
		for (int step = 16; step <= 48; step += 16) {
			for (int t = -3; t <= 3; ++t) {
				setPixel(kHalf + t, kHalf + step, 20, 20, 20, 210);
				setPixel(kHalf + t, kHalf - step, 20, 20, 20, 210);
				setPixel(kHalf + step, kHalf + t, 20, 20, 20, 210);
				setPixel(kHalf - step, kHalf + t, 20, 20, 20, 210);
			}
		}
		// Illuminated red center dot
		for (int dy = -2; dy <= 2; ++dy) {
			for (int dx = -2; dx <= 2; ++dx) {
				if (dx * dx + dy * dy <= 4) {
					setPixel(kHalf + dx, kHalf + dy, 255, 38, 38, 245);
				}
			}
		}

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = kSize;
		desc.Height = kSize;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		D3D11_SUBRESOURCE_DATA initData{};
		initData.pSysMem = pixels.data();
		initData.SysMemPitch = kSize * sizeof(std::uint32_t);

		Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
		if (FAILED(device->CreateTexture2D(&desc, &initData, tex.ReleaseAndGetAddressOf()))) {
			return false;
		}
		if (FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, m_fallbackReticleSRV.ReleaseAndGetAddressOf()))) {
			return false;
		}

		// Also create a 1x1 fully transparent SRV for legacy patches that request `Empty.dds`
		// (so scopes with physical 3D reticles do not get a procedural crosshair drawn on top).
		constexpr std::uint32_t kZeroPixel = 0x00000000u;
		D3D11_TEXTURE2D_DESC emptyDesc = desc;
		emptyDesc.Width = 1;
		emptyDesc.Height = 1;
		D3D11_SUBRESOURCE_DATA emptyInit{};
		emptyInit.pSysMem = &kZeroPixel;
		emptyInit.SysMemPitch = sizeof(std::uint32_t);
		Microsoft::WRL::ComPtr<ID3D11Texture2D> emptyTex;
		if (SUCCEEDED(device->CreateTexture2D(&emptyDesc, &emptyInit, emptyTex.ReleaseAndGetAddressOf()))) {
			device->CreateShaderResourceView(emptyTex.Get(), nullptr, m_emptyReticleSRV.ReleaseAndGetAddressOf());
		}
		return true;
	}

	bool ScopeResources::EnsureThermalTargets(
		ID3D11Device* device,
		UINT width,
		UINT height,
		DXGI_FORMAT dsvFormat)
	{
		if (!device || width == 0u || height == 0u) {
			return false;
		}
		if (m_thermalActorDSV && m_thermalWorldDepthSRV &&
			m_thermalWidth == width && m_thermalHeight == height && m_thermalDsvFormat == dsvFormat) {
			return true;
		}

		DXGI_FORMAT texFmt = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT depthSrvFmt = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT stencilSrvFmt = DXGI_FORMAT_UNKNOWN;
		switch (dsvFormat) {
		case DXGI_FORMAT_D24_UNORM_S8_UINT:
			texFmt = DXGI_FORMAT_R24G8_TYPELESS;
			depthSrvFmt = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
			stencilSrvFmt = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
			break;
		case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
			texFmt = DXGI_FORMAT_R32G8X24_TYPELESS;
			depthSrvFmt = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
			stencilSrvFmt = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
			break;
		default:
			logger::warn("EnsureThermalTargets: unsupported DSV format {} (no stencil channel)", static_cast<int>(dsvFormat));
			return false;
		}

		D3D11_TEXTURE2D_DESC td{};
		td.Width = width;
		td.Height = height;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = texFmt;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

		Microsoft::WRL::ComPtr<ID3D11Texture2D> actorTex;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> actorDsv;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> actorDepthSrv;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> actorStencilSrv;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> worldTex;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> worldDepthSrv;

		D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
		dsvDesc.Format = dsvFormat;
		dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

		D3D11_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
		depthSrvDesc.Format = depthSrvFmt;
		depthSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		depthSrvDesc.Texture2D.MipLevels = 1;

		D3D11_SHADER_RESOURCE_VIEW_DESC stencilSrvDesc{};
		stencilSrvDesc.Format = stencilSrvFmt;
		stencilSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		stencilSrvDesc.Texture2D.MipLevels = 1;

		if (FAILED(device->CreateTexture2D(&td, nullptr, actorTex.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateDepthStencilView(actorTex.Get(), &dsvDesc, actorDsv.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateShaderResourceView(actorTex.Get(), &depthSrvDesc, actorDepthSrv.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateShaderResourceView(actorTex.Get(), &stencilSrvDesc, actorStencilSrv.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_TEXTURE2D_DESC worldTd = td;
		worldTd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(device->CreateTexture2D(&worldTd, nullptr, worldTex.ReleaseAndGetAddressOf())) ||
			FAILED(device->CreateShaderResourceView(worldTex.Get(), &depthSrvDesc, worldDepthSrv.ReleaseAndGetAddressOf()))) {
			return false;
		}

		UINT fmtSupport = 0;
		m_thermalSupportsGather =
			SUCCEEDED(device->CheckFormatSupport(depthSrvFmt, &fmtSupport)) &&
			((fmtSupport & D3D11_FORMAT_SUPPORT_SHADER_GATHER) != 0u);

		m_thermalActorTex = std::move(actorTex);
		m_thermalActorDSV = std::move(actorDsv);
		m_thermalActorDepthSRV = std::move(actorDepthSrv);
		m_thermalActorStencilSRV = std::move(actorStencilSrv);
		m_thermalWorldTex = std::move(worldTex);
		m_thermalWorldDepthSRV = std::move(worldDepthSrv);
		m_thermalWidth = width;
		m_thermalHeight = height;
		m_thermalDsvFormat = dsvFormat;
		return true;
	}

	bool ScopeResources::EnsureSceneCopyTarget(
		ID3D11Device* device,
		UINT width,
		UINT height,
		DXGI_FORMAT texFormat,
		DXGI_FORMAT srvFormat)
	{
		if (!device || width == 0 || height == 0) {
			return false;
		}

		const DXGI_FORMAT concreteSrvFmt = ResolveCompatibleSRVFormat(texFormat, srvFormat);
		if (m_sceneCopyTex && m_sceneCopySRV &&
			m_sceneCopyWidth == width && m_sceneCopyHeight == height &&
			m_sceneCopyTexFormat == texFormat && m_sceneCopySrvFormat == concreteSrvFmt) {
			return true;
		}

		m_sceneCopySRV.Reset();
		m_sceneCopyTex.Reset();

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = texFormat;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		if (FAILED(device->CreateTexture2D(&desc, nullptr, m_sceneCopyTex.ReleaseAndGetAddressOf()))) {
			logger::error("Failed to create cached scene copy texture ({}x{}, fmt={})", width, height, static_cast<int>(texFormat));
			return false;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = concreteSrvFmt;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = 1;

		if (FAILED(device->CreateShaderResourceView(m_sceneCopyTex.Get(), &srvDesc, m_sceneCopySRV.ReleaseAndGetAddressOf()))) {
			logger::error("Failed to create cached scene copy SRV (srvFmt={})", static_cast<int>(concreteSrvFmt));
			m_sceneCopyTex.Reset();
			return false;
		}

		m_sceneCopyWidth = width;
		m_sceneCopyHeight = height;
		m_sceneCopyTexFormat = texFormat;
		m_sceneCopySrvFormat = concreteSrvFmt;
		return true;
	}

	ID3D11Buffer* ScopeResources::EnsureCapturedVSConstantBuffer(ID3D11Device* device, std::size_t slotIndex, UINT byteWidth)
	{
		if (!device || slotIndex >= kCapturedVSCBCount || byteWidth == 0) {
			return nullptr;
		}
		const UINT alignedWidth = (byteWidth + 15u) & ~15u;
		if (m_capturedVSCBs[slotIndex] && m_capturedVSCBSizes[slotIndex] >= alignedWidth) {
			return m_capturedVSCBs[slotIndex].Get();
		}

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = alignedWidth;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

		if (FAILED(device->CreateBuffer(&desc, nullptr, m_capturedVSCBs[slotIndex].ReleaseAndGetAddressOf()))) {
			m_capturedVSCBSizes[slotIndex] = 0;
			return nullptr;
		}
		m_capturedVSCBSizes[slotIndex] = alignedWidth;
		return m_capturedVSCBs[slotIndex].Get();
	}

	ID3D11ShaderResourceView* ScopeResources::GetOrLoadReticleSRV(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const std::string& path)
	{
		if (path.empty() || !device) {
			return m_fallbackReticleSRV.Get();
		}

		// Legacy v1 patches frequently point `ReticleTexturePath` to `Data/Textures/FTS/Empty.dds`
		// when the weapon NIF already provides a 3D physical reticle. Serve a guaranteed transparent SRV
		// even if the old `Empty.dds` file is not installed on disk.
		{
			std::string lower = path;
			for (char& c : lower) {
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (c == '/') c = '\\';
			}
			if (lower == "empty.dds" || lower.ends_with("\\empty.dds")) {
				if (m_emptyReticleSRV) {
					return m_emptyReticleSRV.Get();
				}
			}
		}

		std::lock_guard lock(m_reticleMutex);
		if (const auto it = m_reticleCache.find(path); it != m_reticleCache.end()) {
			return it->second ? it->second.Get() : m_fallbackReticleSRV.Get();
		}

		// Normalize slashes to Windows backslashes so MO2 USVFS CreateFileW hooks match reliably
		std::string normUtf8 = path;
		for (char& c : normUtf8) {
			if (c == '/') c = '\\';
		}
		while (!normUtf8.empty() && normUtf8.front() == '\\') {
			normUtf8.erase(normUtf8.begin());
		}

		const bool startsWithData =
			normUtf8.size() >= 5 &&
			(normUtf8[0] == 'D' || normUtf8[0] == 'd') &&
			(normUtf8[1] == 'A' || normUtf8[1] == 'a') &&
			(normUtf8[2] == 'T' || normUtf8[2] == 't') &&
			(normUtf8[3] == 'A' || normUtf8[3] == 'a') &&
			normUtf8[4] == '\\';

		const std::string withDataUtf8 = startsWithData ? normUtf8 : ("Data\\" + normUtf8);
		const std::string dataRelativeUtf8 = startsWithData ? normUtf8.substr(5) : normUtf8;

		std::filesystem::path fsPath = Utf8ToWide(withDataUtf8);
		auto ext = fsPath.extension().wstring();
		for (auto& c : ext) c = static_cast<wchar_t>(::towlower(c));
		const bool isDds = (ext == L".dds");

		auto tryLoadFromDisk = [&](const std::wstring& candidate, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv) -> bool {
			HRESULT hr = E_FAIL;
			if (isDds) {
				hr = DirectX::CreateDDSTextureFromFile(device, context, candidate.c_str(), nullptr, outSrv.ReleaseAndGetAddressOf());
				if (FAILED(hr)) {
					hr = DirectX::CreateDDSTextureFromFile(device, candidate.c_str(), nullptr, outSrv.ReleaseAndGetAddressOf());
				}
			} else {
				hr = DirectX::CreateWICTextureFromFile(device, context, candidate.c_str(), nullptr, outSrv.ReleaseAndGetAddressOf());
				if (FAILED(hr)) {
					hr = DirectX::CreateWICTextureFromFile(device, candidate.c_str(), nullptr, outSrv.ReleaseAndGetAddressOf());
				}
			}
			return SUCCEEDED(hr) && outSrv != nullptr;
		};

		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
		bool loaded = tryLoadFromDisk(fsPath.wstring(), srv);
		if (!loaded && withDataUtf8 != normUtf8) {
			loaded = tryLoadFromDisk(Utf8ToWide(normUtf8), srv);
		}

		// Fallback to Creation Engine BSResourceNiBinaryStream so reticles packed inside .ba2 archives also load.
		if (!loaded && !dataRelativeUtf8.empty()) {
			RE::BSResourceNiBinaryStream bsaStream(dataRelativeUtf8.c_str());
			if (static_cast<bool>(bsaStream)) {
				std::vector<std::uint8_t> bytes;
				bytes.reserve(64 * 1024);
				std::uint8_t chunk[16384]{};
				while (true) {
					const auto got = bsaStream.DoRead(chunk, sizeof(chunk));
					if (got == 0) {
						break;
					}
					bytes.insert(bytes.end(), chunk, chunk + got);
					if (bytes.size() > 64u * 1024u * 1024u) {
						break;
					}
				}
				if (!bytes.empty()) {
					HRESULT hr = E_FAIL;
					if (isDds) {
						hr = DirectX::CreateDDSTextureFromMemory(device, context, bytes.data(), bytes.size(), nullptr, srv.ReleaseAndGetAddressOf());
						if (FAILED(hr)) {
							hr = DirectX::CreateDDSTextureFromMemory(device, bytes.data(), bytes.size(), nullptr, srv.ReleaseAndGetAddressOf());
						}
					} else {
						hr = DirectX::CreateWICTextureFromMemory(device, context, bytes.data(), bytes.size(), nullptr, srv.ReleaseAndGetAddressOf());
						if (FAILED(hr)) {
							hr = DirectX::CreateWICTextureFromMemory(device, bytes.data(), bytes.size(), nullptr, srv.ReleaseAndGetAddressOf());
						}
					}
					loaded = SUCCEEDED(hr) && srv != nullptr;
				}
			}
		}

		if (!loaded) {
			logger::warn("Reticle texture load failed for '{}', using procedural crosshair fallback", path);
			srv.Reset();
		} else {
			logger::info("Loaded reticle texture '{}'", path);
		}

		m_reticleCache.emplace(path, srv);
		return srv ? srv.Get() : m_fallbackReticleSRV.Get();
	}

	void ScopeResources::InvalidateReticleCache()
	{
		std::lock_guard lock(m_reticleMutex);
		m_reticleCache.clear();
	}

	bool ScopeResources::EnsureBuiltinEyepieceMesh(
		ID3D11Device* device,
		float innerRadius,
		float outerRadius,
		float tubeDepth,
		bool isRectangular,
		float innerHeight)
	{
		innerRadius = std::max(innerRadius, 0.1f);
		const float effInnerHeight = isRectangular
			? std::max(innerHeight > 0.0f ? innerHeight : innerRadius, 0.1f)
			: innerRadius;
		outerRadius = std::max(outerRadius, innerRadius + 0.05f);
		tubeDepth = std::max(tubeDepth, 0.1f);

		if (m_builtinVB && m_builtinIB &&
			m_cachedIsRectangular == isRectangular &&
			std::abs(m_cachedInnerRadius - innerRadius) < 1e-4f &&
			std::abs(m_cachedInnerHeight - effInnerHeight) < 1e-4f &&
			std::abs(m_cachedOuterRadius - outerRadius) < 1e-4f &&
			std::abs(m_cachedTubeDepth - tubeDepth) < 1e-4f) {
			return true;
		}

		// Local coordinate convention: X = right, Z = up, Y = forward along weapon barrel
		std::vector<BuiltinLensVertex> vertices;
		std::vector<std::uint16_t> indices;

		if (isRectangular) {
			const float hw = innerRadius;
			const float hh = effInnerHeight;
			const float wall = std::max(outerRadius - innerRadius, 0.05f);
			const float ow = hw + wall;
			const float oh = hh + wall;

			// Part 1: 3D Hollow Rectangular Eyepiece Frame emitted FIRST so Y=0 glass always draws on top of Y>0 inner bore
			m_builtinRingIndexOffset = 0;
			constexpr std::array<std::array<float, 2>, 4> kCornerSign{ {
				{ +1.0f, -1.0f }, // bottom-right
				{ +1.0f, +1.0f }, // top-right
				{ -1.0f, +1.0f }, // top-left
				{ -1.0f, -1.0f }  // bottom-left
			} };
			constexpr std::array<std::array<float, 3>, 4> kOutNormal{ {
				{ +1.0f, 0.0f,  0.0f }, // right edge
				{  0.0f, 0.0f, +1.0f }, // top edge
				{ -1.0f, 0.0f,  0.0f }, // left edge
				{  0.0f, 0.0f, -1.0f }  // bottom edge
			} };

			auto emitQuad = [&](
				const DirectX::XMFLOAT3& a,
				const DirectX::XMFLOAT3& b,
				const DirectX::XMFLOAT3& c,
				const DirectX::XMFLOAT3& d,
				const DirectX::XMFLOAT3& n) {
				const auto base = static_cast<std::uint16_t>(vertices.size());
				vertices.push_back({ a, { 0.0f, 0.0f }, n, 1.0f });
				vertices.push_back({ b, { 1.0f, 0.0f }, n, 1.0f });
				vertices.push_back({ c, { 1.0f, 1.0f }, n, 1.0f });
				vertices.push_back({ d, { 0.0f, 1.0f }, n, 1.0f });
				indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
				indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
			};

			for (std::size_t e = 0; e < 4; ++e) {
				const auto& s0 = kCornerSign[e];
				const auto& s1 = kCornerSign[(e + 1) % 4];
				const auto& nOut = kOutNormal[e];
				const DirectX::XMFLOAT3 outN{ nOut[0], nOut[1], nOut[2] };
				const DirectX::XMFLOAT3 inN{ -nOut[0], -nOut[1], -nOut[2] };
				const DirectX::XMFLOAT3 rearN{ nOut[0] * 0.25f, -0.968f, nOut[2] * 0.25f };

				const DirectX::XMFLOAT3 inRear0{ s0[0] * hw, 0.0f, s0[1] * hh };
				const DirectX::XMFLOAT3 inRear1{ s1[0] * hw, 0.0f, s1[1] * hh };
				const DirectX::XMFLOAT3 outRear0{ s0[0] * ow, -0.02f, s0[1] * oh };
				const DirectX::XMFLOAT3 outRear1{ s1[0] * ow, -0.02f, s1[1] * oh };
				const DirectX::XMFLOAT3 outFwd0{ s0[0] * ow, tubeDepth, s0[1] * oh };
				const DirectX::XMFLOAT3 outFwd1{ s1[0] * ow, tubeDepth, s1[1] * oh };
				const DirectX::XMFLOAT3 inFwd0{ s0[0] * hw, tubeDepth, s0[1] * hh };
				const DirectX::XMFLOAT3 inFwd1{ s1[0] * hw, tubeDepth, s1[1] * hh };

				// Rear bezel face, outer wall, and inner hollow bore wall
				emitQuad(inRear0, outRear0, outRear1, inRear1, rearN);
				emitQuad(outRear0, outFwd0, outFwd1, outRear1, outN);
				emitQuad(inRear0, inRear1, inFwd1, inFwd0, inN);
			}
			m_builtinRingIndexCount = static_cast<UINT>(indices.size());

			// Part 0: Flat rectangular lens glass at Y = 0 (facing -Y toward player camera), emitted SECOND
			m_builtinLensIndexOffset = m_builtinRingIndexCount;
			const auto base = static_cast<std::uint16_t>(vertices.size());
			vertices.push_back({ { -hw, 0.0f, -hh }, { 0.0f, 1.0f }, { 0.0f, -1.0f, 0.0f }, 0.0f });
			vertices.push_back({ { +hw, 0.0f, -hh }, { 1.0f, 1.0f }, { 0.0f, -1.0f, 0.0f }, 0.0f });
			vertices.push_back({ { +hw, 0.0f, +hh }, { 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 0.0f });
			vertices.push_back({ { -hw, 0.0f, +hh }, { 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 0.0f });
			indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
			indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
			m_builtinLensIndexCount = static_cast<UINT>(indices.size()) - m_builtinLensIndexOffset;
		} else {
			constexpr UINT kSegments = 64;
			vertices.reserve(1 + (kSegments + 1) * 5);

			// Part 1: 3D Hollow Eyepiece Housing Ring emitted FIRST in index buffer so the Y=0 circular lens glass disc
			// emitted SECOND always sits in front of the forward (Y > 0) inner bore wall with depth disabled.
			m_builtinRingIndexOffset = 0;
			const auto rearRingStart = static_cast<std::uint16_t>(vertices.size());
			for (UINT i = 0; i <= kSegments; ++i) {
				const float angle = (static_cast<float>(i) / static_cast<float>(kSegments)) * 2.0f * std::numbers::pi_v<float>;
				const float c = std::cos(angle);
				const float s = std::sin(angle);
				// Inner rear lip flush at Y = 0.0f & outer rear bevel
				vertices.push_back({ { c * innerRadius, 0.0f, s * innerRadius }, { 0.0f, 0.0f }, { -c * 0.3f, -0.95f, -s * 0.3f }, 1.0f });
				vertices.push_back({ { c * outerRadius, -0.02f, s * outerRadius }, { 1.0f, 0.0f }, { c * 0.35f, -0.93f, s * 0.35f }, 1.0f });
				// Forward outer cylinder & forward inner tube wall
				vertices.push_back({ { c * outerRadius, tubeDepth, s * outerRadius }, { 1.0f, 1.0f }, { c, 0.0f, s }, 1.0f });
				vertices.push_back({ { c * innerRadius, tubeDepth, s * innerRadius }, { 0.0f, 1.0f }, { -c, 0.0f, -s }, 1.0f });
			}

			for (UINT i = 0; i < kSegments; ++i) {
				const auto b0 = static_cast<std::uint16_t>(rearRingStart + i * 4);
				const auto b1 = static_cast<std::uint16_t>(rearRingStart + (i + 1) * 4);

				// Rear eyepiece face annulus (b0+0, b0+1, b1+0, b1+1)
				indices.push_back(b0 + 0); indices.push_back(b0 + 1); indices.push_back(b1 + 1);
				indices.push_back(b0 + 0); indices.push_back(b1 + 1); indices.push_back(b1 + 0);

				// Outer scope barrel tube (b0+1, b0+2, b1+1, b1+2)
				indices.push_back(b0 + 1); indices.push_back(b0 + 2); indices.push_back(b1 + 2);
				indices.push_back(b0 + 1); indices.push_back(b1 + 2); indices.push_back(b1 + 1);

				// Inner hollow bore wall (b0+0, b0+3, b1+0, b1+3)
				indices.push_back(b0 + 0); indices.push_back(b1 + 3); indices.push_back(b0 + 3);
				indices.push_back(b0 + 0); indices.push_back(b1 + 0); indices.push_back(b1 + 3);
			}
			m_builtinRingIndexCount = static_cast<UINT>(indices.size());

			// Part 0: Circular lens glass disc at Y = 0 (facing -Y toward player camera), emitted SECOND in index buffer
			m_builtinLensIndexOffset = m_builtinRingIndexCount;
			const auto lensCenterIdx = static_cast<std::uint16_t>(vertices.size());
			vertices.push_back({ { 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f }, { 0.0f, -1.0f, 0.0f }, 0.0f });
			for (UINT i = 0; i <= kSegments; ++i) {
				const float angle = (static_cast<float>(i) / static_cast<float>(kSegments)) * 2.0f * std::numbers::pi_v<float>;
				const float c = std::cos(angle);
				const float s = std::sin(angle);
				vertices.push_back({
					{ c * innerRadius, 0.0f, s * innerRadius },
					{ 0.5f + 0.5f * c, 0.5f - 0.5f * s },
					{ 0.0f, -1.0f, 0.0f },
					0.0f
				});
			}
			for (UINT i = 1; i <= kSegments; ++i) {
				indices.push_back(lensCenterIdx);
				indices.push_back(static_cast<std::uint16_t>(lensCenterIdx + i));
				indices.push_back(static_cast<std::uint16_t>(lensCenterIdx + i + 1));
			}
			m_builtinLensIndexCount = static_cast<UINT>(indices.size()) - m_builtinLensIndexOffset;
		}

		D3D11_BUFFER_DESC vbDesc{};
		vbDesc.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(BuiltinLensVertex));
		vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
		vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA vbInit{ vertices.data(), 0, 0 };
		if (FAILED(device->CreateBuffer(&vbDesc, &vbInit, m_builtinVB.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_BUFFER_DESC ibDesc{};
		ibDesc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(std::uint16_t));
		ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
		ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
		D3D11_SUBRESOURCE_DATA ibInit{ indices.data(), 0, 0 };
		if (FAILED(device->CreateBuffer(&ibDesc, &ibInit, m_builtinIB.ReleaseAndGetAddressOf()))) {
			return false;
		}

		m_cachedIsRectangular = isRectangular;
		m_cachedInnerRadius = innerRadius;
		m_cachedInnerHeight = effInnerHeight;
		m_cachedOuterRadius = outerRadius;
		m_cachedTubeDepth = tubeDepth;
		return true;
	}
}
