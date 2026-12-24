#pragma once

#include <d3d11.h>
#include <d3d11_1.h>
#include <array>
#include <cstdint>

namespace FTS::Rendering
{
	// Full RAII Direct3D 11 pipeline state guard.
	// Saves and restores IA, VS, HS, DS, GS, RS, PS, and OM bindings with strict COM Release pairing.
	class ScopedRenderState
	{
	public:
		explicit ScopedRenderState(ID3D11DeviceContext* context) noexcept;
		~ScopedRenderState() noexcept;

		ScopedRenderState(const ScopedRenderState&) = delete;
		ScopedRenderState& operator=(const ScopedRenderState&) = delete;

		[[nodiscard]] ID3D11RenderTargetView* GetPrimaryRTV() const noexcept { return m_rtvs[0]; }
		[[nodiscard]] ID3D11RenderTargetView* GetSecondaryRTV() const noexcept { return m_rtvs[1]; }
		[[nodiscard]] ID3D11DepthStencilView* GetDSV() const noexcept { return m_dsv; }

	private:
		static constexpr UINT kMaxRTVs = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
		static constexpr UINT kMaxVBs = 4;
		static constexpr UINT kMaxCBs = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
		static constexpr UINT kMaxSRV = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
		static constexpr UINT kMaxSamplers = 4;
		static constexpr UINT kMaxClassInstances = 16;
		static constexpr UINT kMaxViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

		ID3D11DeviceContext* m_ctx{ nullptr };
		ID3D11DeviceContext1* m_ctx1{ nullptr };

		// OM
		std::array<ID3D11RenderTargetView*, kMaxRTVs> m_rtvs{};
		ID3D11DepthStencilView* m_dsv{ nullptr };
		ID3D11BlendState* m_blendState{ nullptr };
		std::array<float, 4> m_blendFactor{};
		UINT m_sampleMask{ 0xFFFFFFFFu };
		ID3D11DepthStencilState* m_depthStencilState{ nullptr };
		UINT m_stencilRef{ 0 };

		// RS
		ID3D11RasterizerState* m_rasterizerState{ nullptr };
		UINT m_numViewports{ kMaxViewports };
		std::array<D3D11_VIEWPORT, kMaxViewports> m_viewports{};
		UINT m_numScissors{ kMaxViewports };
		std::array<D3D11_RECT, kMaxViewports> m_scissors{};

		// IA
		ID3D11InputLayout* m_inputLayout{ nullptr };
		D3D11_PRIMITIVE_TOPOLOGY m_topology{ D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED };
		ID3D11Buffer* m_indexBuffer{ nullptr };
		DXGI_FORMAT m_indexFormat{ DXGI_FORMAT_UNKNOWN };
		UINT m_indexOffset{ 0 };
		std::array<ID3D11Buffer*, kMaxVBs> m_vertexBuffers{};
		std::array<UINT, kMaxVBs> m_vbStrides{};
		std::array<UINT, kMaxVBs> m_vbOffsets{};

		// VS
		ID3D11VertexShader* m_vs{ nullptr };
		std::array<ID3D11ClassInstance*, kMaxClassInstances> m_vsClasses{};
		UINT m_vsClassCount{ kMaxClassInstances };
		std::array<ID3D11Buffer*, kMaxCBs> m_vsCBs{};
		std::array<UINT, kMaxCBs> m_vsCBFirst{};
		std::array<UINT, kMaxCBs> m_vsCBNum{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_vsSRVs{};

		// PS
		ID3D11PixelShader* m_ps{ nullptr };
		std::array<ID3D11ClassInstance*, kMaxClassInstances> m_psClasses{};
		UINT m_psClassCount{ kMaxClassInstances };
		std::array<ID3D11Buffer*, kMaxCBs> m_psCBs{};
		std::array<UINT, kMaxCBs> m_psCBFirst{};
		std::array<UINT, kMaxCBs> m_psCBNum{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_psSRVs{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_csSRVs{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_hsSRVs{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_dsSRVs{};
		std::array<ID3D11ShaderResourceView*, kMaxSRV> m_gsSRVs{};
		std::array<ID3D11SamplerState*, kMaxSamplers> m_psSamplers{};

		// Optional geometry/tessellation stages
		ID3D11GeometryShader* m_gs{ nullptr };
		std::array<ID3D11ClassInstance*, kMaxClassInstances> m_gsClasses{};
		UINT m_gsClassCount{ kMaxClassInstances };
		ID3D11HullShader* m_hs{ nullptr };
		std::array<ID3D11ClassInstance*, kMaxClassInstances> m_hsClasses{};
		UINT m_hsClassCount{ kMaxClassInstances };
		ID3D11DomainShader* m_ds{ nullptr };
		std::array<ID3D11ClassInstance*, kMaxClassInstances> m_dsClasses{};
		UINT m_dsClassCount{ kMaxClassInstances };
	};
}
