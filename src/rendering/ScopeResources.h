#pragma once

#include "rendering/ScopeShaderTypes.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace FTS::Rendering
{
	class ScopeResources
	{
	public:
		using ComPtrBlob = Microsoft::WRL::ComPtr<ID3DBlob>;

		bool Initialize(ID3D11Device* device);
		void Reset() noexcept;

		[[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

		static constexpr UINT kHistorySize = 512;
		static constexpr UINT kCaptureSize = kHistorySize / 2;
		static constexpr DXGI_FORMAT kCaptureFormats[]{ DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT };
		struct Reconstruction
		{
			Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;
			std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 3> input;
			std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> inputSRV;
			std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> outputSRV;
			std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, 2> outputRTV;
		};
		[[nodiscard]] const Reconstruction& GetReconstruction() const noexcept { return m_reconstruction; }
		bool InitializeReconstruction(ID3D11Device* device);
		[[nodiscard]] ID3D11PixelShader* GetTemporalPS() const noexcept { return m_temporalPS.Get(); }
		[[nodiscard]] ID3D11ShaderResourceView* GetHistorySRV(UINT index) const noexcept { return m_historySRV[index].Get(); }
		[[nodiscard]] ID3D11RenderTargetView* GetHistoryRTV(UINT index) const noexcept { return m_historyRTV[index].Get(); }

		// Ensure cached scene-copy texture & SRV match the active RT dimensions and format (zero per-frame allocations).
		bool EnsureSceneCopyTarget(
			ID3D11Device* device,
			UINT width,
			UINT height,
			DXGI_FORMAT texFormat,
			DXGI_FORMAT srvFormat);

		// Ensure cached private D24S8 / D32S8X24 thermal actor & world depth targets match DS2 (zero per-frame allocations).
		bool EnsureThermalTargets(
			ID3D11Device* device,
			UINT width,
			UINT height,
			DXGI_FORMAT dsvFormat);

		// Ensure staging constant buffer slot has at least `byteWidth` capacity for CopyResource from game VS CBs.
		ID3D11Buffer* EnsureCapturedVSConstantBuffer(ID3D11Device* device, std::size_t slotIndex, UINT byteWidth);
		[[nodiscard]] ID3D11Buffer* GetCapturedVSConstantBuffer(std::size_t slotIndex) const noexcept
		{
			return slotIndex < kCapturedVSCBCount ? m_capturedVSCBs[slotIndex].Get() : nullptr;
		}
		[[nodiscard]] UINT GetCapturedVSConstantBufferSize(std::size_t slotIndex) const noexcept
		{
			return slotIndex < kCapturedVSCBCount ? m_capturedVSCBSizes[slotIndex] : 0u;
		}

		// Retrieve cached reticle SRV (falls back to procedural crosshair if path is empty or missing).
		ID3D11ShaderResourceView* GetOrLoadReticleSRV(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const std::string& path);

		void InvalidateReticleCache();

		// Rebuild procedural 3D hollow eyepiece housing + 3D circular lens mesh when dimensions change.
		bool EnsureBuiltinEyepieceMesh(
			ID3D11Device* device,
			float innerRadius,
			float outerRadius,
			float tubeDepth,
			bool isRectangular = false,
			float innerHeight = 0.0f);

		[[nodiscard]] ID3D11Texture2D* GetSceneCopyTexture() const noexcept { return m_sceneCopyTex.Get(); }
		[[nodiscard]] ID3D11ShaderResourceView* GetSceneCopySRV() const noexcept { return m_sceneCopySRV.Get(); }
		[[nodiscard]] UINT GetSceneCopyWidth() const noexcept { return m_sceneCopyWidth; }
		[[nodiscard]] UINT GetSceneCopyHeight() const noexcept { return m_sceneCopyHeight; }

		[[nodiscard]] ID3D11Buffer* GetFrameConstantBuffer() const noexcept { return m_frameCB.Get(); }

		[[nodiscard]] ID3D11VertexShader* GetBuiltinLensVS() const noexcept { return m_builtinLensVS.Get(); }
		[[nodiscard]] ID3D11InputLayout* GetBuiltinLensLayout() const noexcept { return m_builtinLensLayout.Get(); }
		[[nodiscard]] ID3D11PixelShader* GetUnifiedLensPS() const noexcept { return m_unifiedLensPS.Get(); }
		[[nodiscard]] ID3D11PixelShader* GetCarrierPS() const noexcept { return m_carrierPS.Get(); }
		[[nodiscard]] ID3D11PixelShader* GetCarrierUvMaskPS() const noexcept { return m_carrierUvPS.Get(); }
		[[nodiscard]] ID3D11VertexShader* GetFullscreenVS() const noexcept { return m_fullscreenVS.Get(); }
		[[nodiscard]] ID3D11PixelShader* GetLegacy2DPS() const noexcept { return m_legacy2DPS.Get(); }

		[[nodiscard]] ID3D11BlendState* GetAlphaBlendState() const noexcept { return m_alphaBlend.Get(); }
		[[nodiscard]] ID3D11BlendState* GetOpaqueBlendState() const noexcept { return m_opaqueBlend.Get(); }
		[[nodiscard]] ID3D11BlendState* GetNoColorWriteBlendState() const noexcept { return m_noColorWriteBlend.Get(); }
		[[nodiscard]] ID3D11DepthStencilState* GetDisabledDepthState() const noexcept { return m_depthDisabled.Get(); }
		[[nodiscard]] ID3D11DepthStencilState* GetThermalWriteDepthState() const noexcept { return m_thermalWriteDSS.Get(); }
		[[nodiscard]] ID3D11RasterizerState* GetNoCullRasterState() const noexcept { return m_rasterNoCull.Get(); }
		[[nodiscard]] ID3D11SamplerState* GetSceneSampler() const noexcept { return m_samLinearClamp.Get(); }
		[[nodiscard]] ID3D11SamplerState* GetReticleSampler() const noexcept { return m_samReticle.Get(); }

		[[nodiscard]] ID3D11Texture2D* GetThermalActorTexture() const noexcept { return m_thermalActorTex.Get(); }
		[[nodiscard]] ID3D11DepthStencilView* GetThermalActorDSV() const noexcept { return m_thermalActorDSV.Get(); }
		[[nodiscard]] ID3D11ShaderResourceView* GetThermalActorDepthSRV() const noexcept { return m_thermalActorDepthSRV.Get(); }
		[[nodiscard]] ID3D11ShaderResourceView* GetThermalActorStencilSRV() const noexcept { return m_thermalActorStencilSRV.Get(); }
		[[nodiscard]] ID3D11Texture2D* GetThermalWorldTexture() const noexcept { return m_thermalWorldTex.Get(); }
		[[nodiscard]] ID3D11ShaderResourceView* GetThermalWorldDepthSRV() const noexcept { return m_thermalWorldDepthSRV.Get(); }
		[[nodiscard]] bool ThermalSupportsGather() const noexcept { return m_thermalSupportsGather; }
		[[nodiscard]] UINT GetThermalWidth() const noexcept { return m_thermalWidth; }
		[[nodiscard]] UINT GetThermalHeight() const noexcept { return m_thermalHeight; }

		[[nodiscard]] ID3D11Buffer* GetBuiltinEyepieceVB() const noexcept { return m_builtinVB.Get(); }
		[[nodiscard]] ID3D11Buffer* GetBuiltinEyepieceIB() const noexcept { return m_builtinIB.Get(); }
		[[nodiscard]] UINT GetBuiltinLensIndexOffset() const noexcept { return m_builtinLensIndexOffset; }
		[[nodiscard]] UINT GetBuiltinLensIndexCount() const noexcept { return m_builtinLensIndexCount; }
		[[nodiscard]] UINT GetBuiltinRingIndexOffset() const noexcept { return m_builtinRingIndexOffset; }
		[[nodiscard]] UINT GetBuiltinRingIndexCount() const noexcept { return m_builtinRingIndexCount; }

		static constexpr std::size_t kCapturedVSCBCount = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; // All 14 VS CB slots (0.13)

		[[nodiscard]] static bool IsHdrFloatRtv(ID3D11RenderTargetView* rtv) noexcept;

	private:
		Reconstruction m_reconstruction{};
		bool m_triedReconstruction{ false };
		bool CreateTemporalResources(ID3D11Device* device);
		bool CompileOrLoadShaders(ID3D11Device* device);
		bool CreatePipelineStates(ID3D11Device* device);
		bool CreateProceduralFallbackReticle(ID3D11Device* device);

		bool m_initialized{ false };

		// Shaders & Input Layout
		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_builtinLensVS;
		Microsoft::WRL::ComPtr<ID3D11InputLayout> m_builtinLensLayout;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_unifiedLensPS;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_carrierPS;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_carrierUvPS;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_fullscreenVS;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_legacy2DPS;

		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_temporalPS;
		std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> m_historySRV;
		std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, 2> m_historyRTV;

		// Immutable Pipeline States
		Microsoft::WRL::ComPtr<ID3D11BlendState> m_alphaBlend;
		Microsoft::WRL::ComPtr<ID3D11BlendState> m_opaqueBlend;
		Microsoft::WRL::ComPtr<ID3D11BlendState> m_noColorWriteBlend;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthDisabled;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_thermalWriteDSS;
		Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rasterNoCull;
		Microsoft::WRL::ComPtr<ID3D11SamplerState> m_samLinearClamp;
		Microsoft::WRL::ComPtr<ID3D11SamplerState> m_samReticle;

		// Constant Buffers
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_frameCB;
		std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, kCapturedVSCBCount> m_capturedVSCBs{};
		std::array<UINT, kCapturedVSCBCount> m_capturedVSCBSizes{};

		// Cached Scene Copy Texture
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_sceneCopyTex;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_sceneCopySRV;
		UINT m_sceneCopyWidth{ 0 };
		UINT m_sceneCopyHeight{ 0 };
		DXGI_FORMAT m_sceneCopyTexFormat{ DXGI_FORMAT_UNKNOWN };
		DXGI_FORMAT m_sceneCopySrvFormat{ DXGI_FORMAT_UNKNOWN };

		// Cached Thermal Actor & World Depth-Stencil Targets (lazy allocated on thermal ADS)
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_thermalActorTex;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> m_thermalActorDSV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_thermalActorDepthSRV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_thermalActorStencilSRV;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_thermalWorldTex;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_thermalWorldDepthSRV;
		UINT m_thermalWidth{ 0 };
		UINT m_thermalHeight{ 0 };
		DXGI_FORMAT m_thermalDsvFormat{ DXGI_FORMAT_UNKNOWN };
		bool m_thermalSupportsGather{ false };

		// Reticle Cache
		std::mutex m_reticleMutex;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_fallbackReticleSRV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_emptyReticleSRV;
		std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> m_reticleCache;

		// Procedural 3D Hollow Eyepiece Housing + Lens Disc Mesh
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_builtinVB;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_builtinIB;
		UINT m_builtinLensIndexOffset{ 0 };
		UINT m_builtinLensIndexCount{ 0 };
		UINT m_builtinRingIndexOffset{ 0 };
		UINT m_builtinRingIndexCount{ 0 };
		float m_cachedInnerRadius{ -1.0f };
		float m_cachedInnerHeight{ -1.0f };
		float m_cachedOuterRadius{ -1.0f };
		float m_cachedTubeDepth{ -1.0f };
		bool m_cachedIsRectangular{ false };
	};
}
