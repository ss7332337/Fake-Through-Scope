#include "rendering/ScopedRenderState.h"

namespace FTS::Rendering
{
	namespace
	{
		template <class T>
		inline void SafeRelease(T*& ptr) noexcept
		{
			if (ptr) {
				ptr->Release();
				ptr = nullptr;
			}
		}

		template <class T, std::size_t N>
		inline void SafeReleaseArray(std::array<T*, N>& arr) noexcept
		{
			for (auto*& p : arr) {
				SafeRelease(p);
			}
		}
	}

	ScopedRenderState::ScopedRenderState(ID3D11DeviceContext* context) noexcept :
		m_ctx(context)
	{
		if (!m_ctx) {
			return;
		}
		if (FAILED(m_ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&m_ctx1)))) {
			m_ctx1 = nullptr;
		}

		// OM
		m_ctx->OMGetRenderTargets(kMaxRTVs, m_rtvs.data(), &m_dsv);
		m_ctx->OMGetBlendState(&m_blendState, m_blendFactor.data(), &m_sampleMask);
		m_ctx->OMGetDepthStencilState(&m_depthStencilState, &m_stencilRef);

		// RS
		m_ctx->RSGetState(&m_rasterizerState);
		m_ctx->RSGetViewports(&m_numViewports, m_viewports.data());
		m_ctx->RSGetScissorRects(&m_numScissors, m_scissors.data());

		// IA
		m_ctx->IAGetInputLayout(&m_inputLayout);
		m_ctx->IAGetPrimitiveTopology(&m_topology);
		m_ctx->IAGetIndexBuffer(&m_indexBuffer, &m_indexFormat, &m_indexOffset);
		m_ctx->IAGetVertexBuffers(0, kMaxVBs, m_vertexBuffers.data(), m_vbStrides.data(), m_vbOffsets.data());

		// VS
		m_ctx->VSGetShader(&m_vs, m_vsClasses.data(), &m_vsClassCount);
		if (m_ctx1) {
			m_ctx1->VSGetConstantBuffers1(0, kMaxCBs, m_vsCBs.data(), m_vsCBFirst.data(), m_vsCBNum.data());
		} else {
			m_ctx->VSGetConstantBuffers(0, kMaxCBs, m_vsCBs.data());
		}
		m_ctx->VSGetShaderResources(0, kMaxSRV, m_vsSRVs.data());

		// PS
		m_ctx->PSGetShader(&m_ps, m_psClasses.data(), &m_psClassCount);
		if (m_ctx1) {
			m_ctx1->PSGetConstantBuffers1(0, kMaxCBs, m_psCBs.data(), m_psCBFirst.data(), m_psCBNum.data());
		} else {
			m_ctx->PSGetConstantBuffers(0, kMaxCBs, m_psCBs.data());
		}
		// Binding an RTV silently detaches aliases from any shader stage and slot.
		m_ctx->PSGetShaderResources(0, kMaxSRV, m_psSRVs.data());
		m_ctx->CSGetShaderResources(0, kMaxSRV, m_csSRVs.data());
		m_ctx->HSGetShaderResources(0, kMaxSRV, m_hsSRVs.data());
		m_ctx->DSGetShaderResources(0, kMaxSRV, m_dsSRVs.data());
		m_ctx->GSGetShaderResources(0, kMaxSRV, m_gsSRVs.data());
		m_ctx->PSGetSamplers(0, kMaxSamplers, m_psSamplers.data());

		// GS / HS / DS (save and unbind if active so prior tessellation/GS passes never interfere)
		m_ctx->GSGetShader(&m_gs, m_gsClasses.data(), &m_gsClassCount);
		m_ctx->HSGetShader(&m_hs, m_hsClasses.data(), &m_hsClassCount);
		m_ctx->DSGetShader(&m_ds, m_dsClasses.data(), &m_dsClassCount);

		if (m_gs) {
			m_ctx->GSSetShader(nullptr, nullptr, 0);
		}
		if (m_hs) {
			m_ctx->HSSetShader(nullptr, nullptr, 0);
		}
		if (m_ds) {
			m_ctx->DSSetShader(nullptr, nullptr, 0);
		}
	}

	ScopedRenderState::~ScopedRenderState() noexcept
	{
		if (!m_ctx) {
			return;
		}

		// Clear PS SRVs before rebinding RTVs to prevent D3D11 resource hazard warnings
		std::array<ID3D11ShaderResourceView*, 8> nullSRVs{};
		m_ctx->PSSetShaderResources(0, 8, nullSRVs.data());

		// Restore OM
		m_ctx->OMSetRenderTargets(kMaxRTVs, m_rtvs.data(), m_dsv);
		m_ctx->OMSetBlendState(m_blendState, m_blendFactor.data(), m_sampleMask);
		m_ctx->OMSetDepthStencilState(m_depthStencilState, m_stencilRef);

		// Restore RS
		m_ctx->RSSetState(m_rasterizerState);
		m_ctx->RSSetViewports(m_numViewports, m_viewports.data());
		m_ctx->RSSetScissorRects(m_numScissors, m_scissors.data());

		// Restore IA
		m_ctx->IASetInputLayout(m_inputLayout);
		m_ctx->IASetPrimitiveTopology(m_topology);
		m_ctx->IASetIndexBuffer(m_indexBuffer, m_indexFormat, m_indexOffset);
		m_ctx->IASetVertexBuffers(0, kMaxVBs, m_vertexBuffers.data(), m_vbStrides.data(), m_vbOffsets.data());

		// Restore VS / PS / GS / HS / DS
		m_ctx->VSSetShader(m_vs, m_vsClasses.data(), m_vsClassCount);
		if (m_ctx1) {
			m_ctx1->VSSetConstantBuffers1(0, kMaxCBs, m_vsCBs.data(), m_vsCBFirst.data(), m_vsCBNum.data());
		} else {
			m_ctx->VSSetConstantBuffers(0, kMaxCBs, m_vsCBs.data());
		}
		m_ctx->VSSetShaderResources(0, kMaxSRV, m_vsSRVs.data());

		m_ctx->PSSetShader(m_ps, m_psClasses.data(), m_psClassCount);
		if (m_ctx1) {
			m_ctx1->PSSetConstantBuffers1(0, kMaxCBs, m_psCBs.data(), m_psCBFirst.data(), m_psCBNum.data());
		} else {
			m_ctx->PSSetConstantBuffers(0, kMaxCBs, m_psCBs.data());
		}
		m_ctx->PSSetShaderResources(0, kMaxSRV, m_psSRVs.data());
		m_ctx->CSSetShaderResources(0, kMaxSRV, m_csSRVs.data());
		m_ctx->HSSetShaderResources(0, kMaxSRV, m_hsSRVs.data());
		m_ctx->DSSetShaderResources(0, kMaxSRV, m_dsSRVs.data());
		m_ctx->GSSetShaderResources(0, kMaxSRV, m_gsSRVs.data());
		m_ctx->PSSetSamplers(0, kMaxSamplers, m_psSamplers.data());

		m_ctx->GSSetShader(m_gs, m_gsClasses.data(), m_gsClassCount);
		m_ctx->HSSetShader(m_hs, m_hsClasses.data(), m_hsClassCount);
		m_ctx->DSSetShader(m_ds, m_dsClasses.data(), m_dsClassCount);

		// Release all saved COM references
		SafeReleaseArray(m_rtvs);
		SafeRelease(m_dsv);
		SafeRelease(m_blendState);
		SafeRelease(m_depthStencilState);
		SafeRelease(m_rasterizerState);
		SafeRelease(m_inputLayout);
		SafeRelease(m_indexBuffer);
		SafeReleaseArray(m_vertexBuffers);

		SafeRelease(m_vs);
		for (UINT i = 0; i < m_vsClassCount; ++i) SafeRelease(m_vsClasses[i]);
		SafeReleaseArray(m_vsCBs);
		SafeReleaseArray(m_vsSRVs);

		SafeRelease(m_ps);
		for (UINT i = 0; i < m_psClassCount; ++i) SafeRelease(m_psClasses[i]);
		SafeReleaseArray(m_psCBs);
		SafeReleaseArray(m_psSRVs);
		SafeReleaseArray(m_csSRVs);
		SafeReleaseArray(m_hsSRVs);
		SafeReleaseArray(m_dsSRVs);
		SafeReleaseArray(m_gsSRVs);
		SafeReleaseArray(m_psSamplers);

		SafeRelease(m_gs);
		for (UINT i = 0; i < m_gsClassCount; ++i) SafeRelease(m_gsClasses[i]);
		SafeRelease(m_hs);
		for (UINT i = 0; i < m_hsClassCount; ++i) SafeRelease(m_hsClasses[i]);
		SafeRelease(m_ds);
		for (UINT i = 0; i < m_dsClassCount; ++i) SafeRelease(m_dsClasses[i]);
		SafeRelease(m_ctx1);
	}
}
