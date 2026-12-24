#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <atomic>
#include <cstdint>
#include <functional>

namespace FTS::Rendering
{
	struct ExternalRenderMods
	{
		bool fallout4Upscaler{ false };
		bool upscalingCustom{ false };
		bool frameGeneration{ false };
		bool enbLoaded{ false };
		bool communityShaders{ false };
		[[nodiscard]] bool ForcePreUI() const noexcept { return communityShaders || fallout4Upscaler || frameGeneration; }
	};

	class HookManager
	{
	public:
		static HookManager& Get() noexcept;

		// Install engine entry hooks (PCUpdateMainThread, DrawWorld_Render_UI, UI_ScreenSpace_RenderMenus) after RELIDManager::Initialize().
		bool InstallEngineHooks();
		[[nodiscard]] ExternalRenderMods CachedRenderMods() const noexcept { return m_cachedExtMods; }

		// Install D3D11 device/swapchain/WndProc hooks once RendererData is ready on GameDataReady.
		bool InstallD3DHooks();

		void SetMainThreadTickCallback(std::function<void()> callback);

		// Non-intrusive GetModuleHandleW check (never calls LoadLibrary on third-party plugins).
		[[nodiscard]] ExternalRenderMods QueryExternalRenderMods() const noexcept;

		[[nodiscard]] ID3D11Device* GetDevice() const noexcept { return m_device; }
		[[nodiscard]] ID3D11DeviceContext* GetContext() const noexcept { return m_context; }
		[[nodiscard]] IDXGISwapChain* GetSwapChain() const noexcept { return m_swapChain; }
		[[nodiscard]] HWND GetHwnd() const noexcept { return m_hwnd; }
		[[nodiscard]] bool AreEngineHooksInstalled() const noexcept { return m_engineHooksInstalled; }
		[[nodiscard]] bool AreD3DHooksInstalled() const noexcept { return m_d3dHooksInstalled.load(std::memory_order_acquire); }

		void RefreshMenuCursorBounds(HWND hwnd) noexcept;
		void ReleaseMenuCursorBounds(bool focused) noexcept;

		// Coexistence zero-overhead helper: resolves the upstream caller return address when FTS DrawIndexed is passing through.
		[[nodiscard]] static const void* ResolvePassthroughDrawIndexedCaller(const void* returnSite) noexcept;

		static void GetLatchedWorldDynamicScale(float& outScaleX, float& outScaleY) noexcept;

	private:
		HookManager() = default;

		static void __fastcall HkPCUpdateMainThread();
		static void __fastcall HkDrawWorldRenderUI(std::uint64_t self);
		static std::uint64_t __fastcall HkRenderEffectRange(
			void* self,
			std::uint64_t a2,
			std::uint64_t a3,
			std::uint64_t a4,
			std::uint64_t a5,
			std::uint64_t a6);
		static void __fastcall HkUIScreenSpaceRenderMenus(void* self);
		static void __fastcall HkBSBatchRendererDraw(RE::BSRenderPass* pass);
		static void __fastcall HkRendererDrawTriShape(
			void* self,
			const void* shape,
			std::uint32_t startIndex,
			std::uint32_t numTriangles);
		static void __fastcall HkRendererDrawTriShapeIndexed(
			void* self,
			const void* shape,
			std::uint32_t startIndex,
			std::uint32_t numTriangles,
			void* indexBuffer);
		static void __fastcall HkRendererDrawTriShapeLargeIndices(
			void* self,
			const void* shape,
			std::uint32_t startIndex,
			std::uint32_t numTriangles);
		static void __fastcall HkRendererDrawInstancedTriShape(
			void* self,
			const void* shape,
			std::uint32_t startIndex,
			std::uint32_t numTriangles,
			std::uint32_t numInstances,
			std::uint64_t vertexDesc,
			void* instanceStream);
		static void __fastcall HkRendererDrawDynamicTriShape(
			void* self,
			const void* shape,
			void* drawData,
			std::uint32_t startIndex,
			std::uint32_t numTriangles,
			void* indexBuffer);
		static void __fastcall HkRendererProcessCommandBuffer(
			void* self,
			char** records);

		static HRESULT __stdcall HkPresent(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags);
		static HRESULT __stdcall HkResizeBuffers(
			IDXGISwapChain* swapChain,
			UINT bufferCount,
			UINT width,
			UINT height,
			DXGI_FORMAT newFormat,
			UINT swapChainFlags);
		template <unsigned Slot>
		static void __stdcall HkDrawIndexed(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation);
		template <unsigned Slot>
		static void __stdcall HkDrawIndexedInstanced(
			ID3D11DeviceContext* context,
			UINT indexCountPerInstance,
			UINT instanceCount,
			UINT startIndexLocation,
			INT baseVertexLocation,
			UINT startInstanceLocation);
		template <unsigned Slot>
		static void __stdcall HkIASetVertexBuffers(
			ID3D11DeviceContext* context,
			UINT startSlot,
			UINT numBuffers,
			ID3D11Buffer* const* ppVertexBuffers,
			const UINT* pStrides,
			const UINT* pOffsets);
		static void __stdcall HkClearDepthStencilView(
			ID3D11DeviceContext* context,
			ID3D11DepthStencilView* depthStencilView,
			UINT clearFlags,
			FLOAT depth,
			UINT8 stencil);
		static LRESULT __stdcall HkWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
		static BOOL __stdcall HkClipCursor(const RECT* rect);
		static BOOL __stdcall HkSetCursorPos(int x, int y);

		bool m_engineHooksInstalled{ false };
		std::atomic<bool> m_d3dAttempted{ false };
		std::atomic<bool> m_d3dHooksInstalled{ false };

		ID3D11Device* m_device{ nullptr };
		ID3D11DeviceContext* m_context{ nullptr };
		IDXGISwapChain* m_swapChain{ nullptr };
		HWND m_hwnd{ nullptr };
		RECT m_initialWindowRect{};
		ExternalRenderMods m_cachedExtMods{};

		std::function<void()> m_mainTickCallback;
	};
}
