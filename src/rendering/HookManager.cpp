#include "rendering/HookManager.h"
#include "compat/EngineCompat.h"

#include <intrin.h>
#include "compat/RELIDManager.h"
#include "foundation/EditorCursor.h"
#include "gameplay/ScopeRepository.h"
#include "rendering/ScopeRenderer.h"
#include "ui/ImGuiManager.h"

#include "rendering/HookBatch.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>


namespace FTS::Rendering
{
	namespace
	{
		using FnPCUpdateMainThread = void(__fastcall*)();
		using FnDrawWorldRenderUI = void(__fastcall*)(std::uint64_t);
		using FnRenderEffectRange = std::uint64_t(__fastcall*)(void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
		using FnUIScreenSpaceRenderMenus = void(__fastcall*)(void*);
		using FnBSBatchRendererDraw = void(__fastcall*)(RE::BSRenderPass*);
		using FnRendererDrawTriShape = void(__fastcall*)(void*, const void*, std::uint32_t, std::uint32_t);
		using FnRendererDrawTriShapeIndexed = void(__fastcall*)(void*, const void*, std::uint32_t, std::uint32_t, void*);
		using FnRendererDrawTriShapeLargeIndices = void(__fastcall*)(void*, const void*, std::uint32_t, std::uint32_t);
		using FnRendererDrawInstancedTriShape = void(__fastcall*)(void*, const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, void*);
		using FnRendererDrawDynamicTriShape = void(__fastcall*)(void*, const void*, void*, std::uint32_t, std::uint32_t, void*);
		using FnRendererProcessCommandBuffer = void(__fastcall*)(void*, char**);
		using FnPresent = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);
		using FnResizeBuffers = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
		using FnDrawIndexed = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, INT);
		using FnDrawIndexedInstanced = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
		using FnIASetVertexBuffers = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*, const UINT*, const UINT*);
		using FnClearDepthStencilView = void(__stdcall*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
		using FnClipCursor = BOOL(WINAPI*)(const RECT*);
		using FnSetCursorPos = BOOL(WINAPI*)(int, int);

		FnPCUpdateMainThread g_origPCUpdateMainThread = nullptr;
		FnDrawWorldRenderUI g_origDrawWorldRenderUI = nullptr;
		FnRenderEffectRange g_origRenderEffectRange = nullptr;
		FnUIScreenSpaceRenderMenus g_origUIScreenSpaceRenderMenus = nullptr;
		FnBSBatchRendererDraw g_origBSBatchRendererDraw = nullptr;
		FnRendererDrawTriShape g_origRendererDrawTriShape = nullptr;
		FnRendererDrawTriShapeIndexed g_origRendererDrawTriShapeIndexed = nullptr;
		FnRendererDrawTriShapeLargeIndices g_origRendererDrawTriShapeLargeIndices = nullptr;
		FnRendererDrawInstancedTriShape g_origRendererDrawInstancedTriShape = nullptr;
		FnRendererDrawDynamicTriShape g_origRendererDrawDynamicTriShape = nullptr;
		FnRendererProcessCommandBuffer g_origRendererProcessCommandBuffer = nullptr;
		FnPresent g_origPresent = nullptr;
		FnResizeBuffers g_origResizeBuffers = nullptr;
		FnDrawIndexed g_origDrawIndexed[2]{};
		void* g_initialDrawIndexed = nullptr;
		std::atomic<bool> g_alternateDrawAttempted{ false };
		FnDrawIndexedInstanced g_origDrawIndexedInstanced[2]{};
		void* g_initialDrawIndexedInstanced = nullptr;
		std::atomic<bool> g_alternateDrawInstancedAttempted{ false };
		FnIASetVertexBuffers g_origIASetVertexBuffers[2]{};
		void* g_initialIASetVertexBuffers = nullptr;
		std::atomic<bool> g_alternateIASetVertexBuffersAttempted{ false };
		FnClearDepthStencilView g_origClearDepthStencilView = nullptr;
		FnClipCursor g_origClipCursor = nullptr;
		FnSetCursorPos g_origSetCursorPos = nullptr;
		WNDPROC g_origWndProc = nullptr;
		thread_local bool g_inDrawWorldRenderUI = false;

		// Multi-layer cursor confinement state (aligned with TrueThroughScope EditorWindow):
		// combines user32 MinHook + host/wrapper IAT patching (Fallout4.exe, HighFPSPhysicsFix.dll,
		// local ENB d3d11.dll / ReShade dxgi.dll) + per-frame client-rect lease.
		Foundation::EditorCursor g_editorCursor{};
		std::recursive_mutex g_cursorMutex;
		thread_local bool g_inCursorHook = false;

		struct IatCursorSlot
		{
			IMAGE_THUNK_DATA* thunk{ nullptr };
			void* prior{ nullptr };
		};
		constexpr std::size_t kMaxIatCursorModules = 6;
		std::array<IatCursorSlot, kMaxIatCursorModules> g_iatClipSlots{};
		std::array<IatCursorSlot, kMaxIatCursorModules> g_iatWarpSlots{};
		std::size_t g_iatClipCount = 0;
		std::size_t g_iatWarpCount = 0;

		BOOL CallUnderlyingClip(const RECT* requested) noexcept
		{
			if (g_origClipCursor) {
				return g_origClipCursor(requested);
			}
			for (std::size_t i = 0; i < g_iatClipCount; ++i) {
				if (g_iatClipSlots[i].prior) {
					return reinterpret_cast<FnClipCursor>(g_iatClipSlots[i].prior)(requested);
				}
			}
			return ::ClipCursor(requested);
		}

		BOOL CallUnderlyingWarp(int x, int y) noexcept
		{
			if (g_origSetCursorPos) {
				return g_origSetCursorPos(x, y);
			}
			for (std::size_t i = 0; i < g_iatWarpCount; ++i) {
				if (g_iatWarpSlots[i].prior) {
					return reinterpret_cast<FnSetCursorPos>(g_iatWarpSlots[i].prior)(x, y);
				}
			}
			return ::SetCursorPos(x, y);
		}

		template <std::size_t Slot>
		BOOL WINAPI HkClipCursorIat(const RECT* requested)
		{
			auto* priorFn = reinterpret_cast<FnClipCursor>(g_iatClipSlots[Slot].prior);
			if (g_inCursorHook || !UI::ImGuiManager::Get().IsMenuOpen()) {
				g_inCursorHook = true;
				const BOOL ok = priorFn ? priorFn(requested) : CallUnderlyingClip(requested);
				g_inCursorHook = false;
				return ok;
			}
			std::lock_guard lock(g_cursorMutex);
			const HWND owner = HookManager::Get().GetHwnd();
			if (g_editorCursor.Active() && owner && ::GetForegroundWindow() == owner) {
				g_editorCursor.Request(requested);
				g_inCursorHook = true;
				const BOOL ok = CallUnderlyingClip(g_editorCursor.Bounds());
				g_inCursorHook = false;
				return ok;
			}
			g_inCursorHook = true;
			const BOOL ok = priorFn ? priorFn(requested) : CallUnderlyingClip(requested);
			g_inCursorHook = false;
			return ok;
		}

		template <std::size_t Slot>
		BOOL WINAPI HkSetCursorPosIat(int x, int y)
		{
			auto* priorFn = reinterpret_cast<FnSetCursorPos>(g_iatWarpSlots[Slot].prior);
			if (g_inCursorHook || !UI::ImGuiManager::Get().IsMenuOpen()) {
				g_inCursorHook = true;
				const BOOL ok = priorFn ? priorFn(x, y) : CallUnderlyingWarp(x, y);
				g_inCursorHook = false;
				return ok;
			}
			std::lock_guard lock(g_cursorMutex);
			const HWND owner = HookManager::Get().GetHwnd();
			if (g_editorCursor.Active() && owner && ::GetForegroundWindow() == owner) {
				return TRUE;
			}
			g_inCursorHook = true;
			const BOOL ok = priorFn ? priorFn(x, y) : CallUnderlyingWarp(x, y);
			g_inCursorHook = false;
			return ok;
		}

		constexpr std::array<FnClipCursor, kMaxIatCursorModules> kClipIatTrampolines{
			&HkClipCursorIat<0>, &HkClipCursorIat<1>, &HkClipCursorIat<2>,
			&HkClipCursorIat<3>, &HkClipCursorIat<4>, &HkClipCursorIat<5>
		};
		constexpr std::array<FnSetCursorPos, kMaxIatCursorModules> kWarpIatTrampolines{
			&HkSetCursorPosIat<0>, &HkSetCursorPosIat<1>, &HkSetCursorPosIat<2>,
			&HkSetCursorPosIat<3>, &HkSetCursorPosIat<4>, &HkSetCursorPosIat<5>
		};

		bool IsOurIatClipHook(void* fn) noexcept
		{
			for (auto* t : kClipIatTrampolines) {
				if (fn == reinterpret_cast<void*>(t)) return true;
			}
			return false;
		}

		bool IsOurIatWarpHook(void* fn) noexcept
		{
			for (auto* t : kWarpIatTrampolines) {
				if (fn == reinterpret_cast<void*>(t)) return true;
			}
			return false;
		}

		void PatchModuleCursorIat(HMODULE mod) noexcept
		{
			if (!mod) return;
			auto* base = reinterpret_cast<std::uint8_t*>(mod);
			auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
			auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			if (nt->Signature != IMAGE_NT_SIGNATURE) return;
			const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
			if (!dir.VirtualAddress || !dir.Size) return;
			for (auto* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
				const char* dllName = reinterpret_cast<const char*>(base + imp->Name);
				if (::_stricmp(dllName, "user32.dll") != 0 || !imp->OriginalFirstThunk || !imp->FirstThunk) continue;
				auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
				auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
				for (; origThunk->u1.AddressOfData && iatThunk->u1.Function; ++origThunk, ++iatThunk) {
					if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
					auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
					const char* fnName = reinterpret_cast<const char*>(byName->Name);
					if (std::strcmp(fnName, "ClipCursor") == 0 && g_iatClipCount < kMaxIatCursorModules) {
						auto* current = reinterpret_cast<void*>(iatThunk->u1.Function);
						if (!IsOurIatClipHook(current)) {
							DWORD oldProt{};
							if (::VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), PAGE_READWRITE, &oldProt)) {
								const std::size_t slot = g_iatClipCount++;
								g_iatClipSlots[slot] = { iatThunk, current };
								iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(kClipIatTrampolines[slot]);
								DWORD dummy{};
								::VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), oldProt, &dummy);
							}
						}
					} else if (std::strcmp(fnName, "SetCursorPos") == 0 && g_iatWarpCount < kMaxIatCursorModules) {
						auto* current = reinterpret_cast<void*>(iatThunk->u1.Function);
						if (!IsOurIatWarpHook(current)) {
							DWORD oldProt{};
							if (::VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), PAGE_READWRITE, &oldProt)) {
								const std::size_t slot = g_iatWarpCount++;
								g_iatWarpSlots[slot] = { iatThunk, current };
								iatThunk->u1.Function = reinterpret_cast<ULONG_PTR>(kWarpIatTrampolines[slot]);
								DWORD dummy{};
								::VirtualProtect(&iatThunk->u1.Function, sizeof(iatThunk->u1.Function), oldProt, &dummy);
							}
						}
					}
				}
			}
		}

		void PatchNonSystemWrapperIat(const wchar_t* dllName) noexcept
		{
			HMODULE mod = ::GetModuleHandleW(dllName);
			if (!mod) return;
			wchar_t modPath[MAX_PATH]{};
			wchar_t sysDir[MAX_PATH]{};
			const DWORD plen = ::GetModuleFileNameW(mod, modPath, MAX_PATH);
			const UINT slen = ::GetSystemDirectoryW(sysDir, MAX_PATH);
			// Only patch game-root wrappers (e.g. ENBSeries d3d11.dll / ReShade dxgi.dll), never System32 DLLs.
			if (plen > 0 && (slen == 0 || ::_wcsnicmp(modPath, sysDir, slen) != 0)) {
				PatchModuleCursorIat(mod);
			}
		}

		void InstallHostIatCursorHooks() noexcept
		{
			PatchModuleCursorIat(::GetModuleHandleW(nullptr));
			PatchModuleCursorIat(::GetModuleHandleW(L"HighFPSPhysicsFix.dll"));
			PatchNonSystemWrapperIat(L"d3d11.dll");
			PatchNonSystemWrapperIat(L"dxgi.dll");
		}

		struct ScopedDrawingShape
		{
			const void* prev;
			explicit ScopedDrawingShape(const void* s) noexcept : prev(ScopeRenderer::SwapCurrentRendererShape(s)) {}
			~ScopedDrawingShape() noexcept { ScopeRenderer::SwapCurrentRendererShape(prev); }
		};
	}

	HookManager& HookManager::Get() noexcept
	{
		static HookManager instance;
		return instance;
	}

	void HookManager::SetMainThreadTickCallback(std::function<void()> callback)
	{
		m_mainTickCallback = std::move(callback);
	}

	ExternalRenderMods HookManager::QueryExternalRenderMods() const noexcept
	{
		ExternalRenderMods mods{};
		mods.communityShaders = (::GetModuleHandleW(L"CommunityShaders.dll") != nullptr) ||
		                        (::GetModuleHandleW(L"FO4CommunityShaders.dll") != nullptr);
		mods.upscalingCustom = ::GetModuleHandleW(L"Upscaling.dll") != nullptr;
		mods.fallout4Upscaler = mods.upscalingCustom || ::GetModuleHandleW(L"Fallout4Upscaler.dll") != nullptr;
		mods.frameGeneration = (::GetModuleHandleW(L"sl.interposer.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"sl.dlss_g.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"AAAFrameGeneration.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"FrameGeneration.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"amd_fidelityfx_dx12.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"amd_fidelityfx_framegeneration_dx12.dll") != nullptr) ||
		                       (::GetModuleHandleW(L"libxess_fg.dll") != nullptr);
		// ENB wraps d3d11.dll inside the game directory rather than System32/SysWOW64
		if (HMODULE d3dMod = ::GetModuleHandleW(L"d3d11.dll")) {
			wchar_t pathBuf[MAX_PATH]{};
			const DWORD len = ::GetModuleFileNameW(d3dMod, pathBuf, MAX_PATH);
			if (len > 0 && len < MAX_PATH) {
				std::wstring lowerPath(pathBuf, len);
				std::transform(lowerPath.begin(), lowerPath.end(), lowerPath.begin(), [](wchar_t ch) {
					return static_cast<wchar_t>(::towlower(ch));
				});
				mods.enbLoaded = (lowerPath.find(L"\\system32\\") == std::wstring::npos &&
				                  lowerPath.find(L"\\syswow64\\") == std::wstring::npos);
			}
		}
		return mods;
	}

	bool HookManager::InstallEngineHooks()
	{
		if (m_engineHooksInstalled) {
			return true;
		}

		HookBatch batch;
		// 1. Main-thread player update hook (function entry across OG/NG/AE)
		if (!FTS_HAS_RELID(kPCUpdateMainThread) || !batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kPCUpdateMainThread)),
				reinterpret_cast<void*>(&HkPCUpdateMainThread),
				reinterpret_cast<void**>(&g_origPCUpdateMainThread),
				"PCUpdateMainThread")) {
			return false;
		}

		// NOTE: Do not hook ImageSpaceEffectTemporalAA::Render. Scope composition is unified after
		// DrawWorld::Render_UI; leaving TAA unhooked avoids unnecessary inline/vtable collisions with
		// Fallout 4 Community Shaders and DLSS/FSR/XeSS upscaler plugins.

		// 2. DrawWorld::Render_UI hook (scopes ImageSpaceManager::RenderEffectRange and acts as post-UI-boundary fallback)
		if (!FTS_HAS_RELID(kDrawWorld_Render_UI) || !batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kDrawWorld_Render_UI)),
				reinterpret_cast<void*>(&HkDrawWorldRenderUI),
				reinterpret_cast<void**>(&g_origDrawWorldRenderUI),
				"DrawWorld::Render_UI")) {
			return false;
		}

		// 3. ImageSpaceManager::RenderEffectRange post-hook (executes inside DrawWorld::Render_UI right after
		//  EndOfFrame ImageSpace / TAA / Community Shaders Upscaling & Tonemap complete, and strictly before
		//  Community Shaders' DrawWorld::Render_UI resolve hook hands off the 3D scene & clears RT0 for UI)
		if (!FTS_HAS_RELID(kImageSpaceManager_RenderEffectRange) || !batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kImageSpaceManager_RenderEffectRange)),
				reinterpret_cast<void*>(&HkRenderEffectRange),
				reinterpret_cast<void**>(&g_origRenderEffectRange),
				"ImageSpaceManager::RenderEffectRange")) {
			if (QueryExternalRenderMods().communityShaders) return false;
		}

		// 4. UI::ScreenSpace_RenderMenus pre-hook fallback (guarantees Pre-UI scope composition if DrawWorld::Render_UI
		//  was bypassed in a frame; ScopeRenderer::m_renderedThisFrame prevents double rendering)
		if (FTS_HAS_RELID(kUI_ScreenSpace_RenderMenus)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kUI_ScreenSpace_RenderMenus)),
				reinterpret_cast<void*>(&HkUIScreenSpaceRenderMenus),
				reinterpret_cast<void**>(&g_origUIScreenSpaceRenderMenus),
				"UI::ScreenSpace_RenderMenus");
		}

		// 5. Optional BSBatchRenderer::Draw observer for per-instance thermal actor geometry disambiguation
		if (FTS_HAS_RELID(kBSBatchRenderer_Draw)) {
			if (!batch.Install(
					reinterpret_cast<void*>(FTS_RELADDR(kBSBatchRenderer_Draw)),
					reinterpret_cast<void*>(&HkBSBatchRendererDraw),
					reinterpret_cast<void**>(&g_origBSBatchRendererDraw),
					"BSBatchRenderer::Draw")) {
				logger::warn("Optional BSBatchRenderer::Draw hook unavailable; thermal will use renderer/IB matching");
			}
		}

		// 6. Optional BSGraphics::Renderer::Draw*TriShape observers (covers cached command-buffer draws & BSDynamicTriShape FaceGen heads)
		if (FTS_HAS_RELID(kRenderer_DrawTriShape)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_DrawTriShape)),
				reinterpret_cast<void*>(&HkRendererDrawTriShape),
				reinterpret_cast<void**>(&g_origRendererDrawTriShape),
				"BSGraphics::Renderer::DrawTriShape");
		}
		if (FTS_HAS_RELID(kRenderer_DrawTriShapeIndexed)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_DrawTriShapeIndexed)),
				reinterpret_cast<void*>(&HkRendererDrawTriShapeIndexed),
				reinterpret_cast<void**>(&g_origRendererDrawTriShapeIndexed),
				"BSGraphics::Renderer::DrawTriShapeIndexed");
		}
		if (FTS_HAS_RELID(kRenderer_DrawTriShapeLargeIndices)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_DrawTriShapeLargeIndices)),
				reinterpret_cast<void*>(&HkRendererDrawTriShapeLargeIndices),
				reinterpret_cast<void**>(&g_origRendererDrawTriShapeLargeIndices),
				"BSGraphics::Renderer::DrawTriShapeLargeIndices");
		}
		if (FTS_HAS_RELID(kRenderer_DrawInstancedTriShape)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_DrawInstancedTriShape)),
				reinterpret_cast<void*>(&HkRendererDrawInstancedTriShape),
				reinterpret_cast<void**>(&g_origRendererDrawInstancedTriShape),
				"BSGraphics::Renderer::DrawInstancedTriShape");
		}
		if (FTS_HAS_RELID(kRenderer_DrawDynamicTriShape)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_DrawDynamicTriShape)),
				reinterpret_cast<void*>(&HkRendererDrawDynamicTriShape),
				reinterpret_cast<void**>(&g_origRendererDrawDynamicTriShape),
				"BSGraphics::Renderer::DrawDynamicTriShape");
		}
		if (FTS_HAS_RELID(kRenderer_ProcessCommandBuffer)) {
			batch.Install(
				reinterpret_cast<void*>(FTS_RELADDR(kRenderer_ProcessCommandBuffer)),
				reinterpret_cast<void*>(&HkRendererProcessCommandBuffer),
				reinterpret_cast<void**>(&g_origRendererProcessCommandBuffer),
				"BSGraphics::Renderer::ProcessCommandBuffer");
		}

		batch.Commit();
		m_engineHooksInstalled = true;
		return true;
	}

	bool HookManager::InstallD3DHooks()
	{
		if (m_d3dHooksInstalled.load(std::memory_order_acquire)) {
			return true;
		}

		auto* rendererData = RE::BSGraphics::GetRendererData();
		auto* renderWindow = RE::BSGraphics::GetCurrentRendererWindow();
		if (!rendererData || !renderWindow || !renderWindow->swapChain || !rendererData->device || !rendererData->context) {
			return false;
		}

		m_swapChain = reinterpret_cast<IDXGISwapChain*>(renderWindow->swapChain);
		m_device = reinterpret_cast<ID3D11Device*>(rendererData->device);
		m_context = reinterpret_cast<ID3D11DeviceContext*>(rendererData->context);
		m_hwnd = reinterpret_cast<HWND>(renderWindow->hwnd);

		if (!m_hwnd) {
			DXGI_SWAP_CHAIN_DESC sd{};
			if (SUCCEEDED(m_swapChain->GetDesc(&sd))) {
				m_hwnd = sd.OutputWindow;
			}
		}
		if (m_hwnd) {
			::GetWindowRect(m_hwnd, &m_initialWindowRect);
		}

		if (!m_hwnd || m_d3dAttempted.exchange(true)) return false;
		HookBatch batch;
		auto** swapChainVTable = *reinterpret_cast<void***>(m_swapChain);
		auto** contextVTable = *reinterpret_cast<void***>(m_context);
		g_initialDrawIndexed = contextVTable[12];
		g_initialIASetVertexBuffers = contextVTable[18];
		g_initialDrawIndexedInstanced = contextVTable[20];

		if (!batch.Install(
			swapChainVTable[8],
			reinterpret_cast<void*>(&HkPresent),
			reinterpret_cast<void**>(&g_origPresent),
			"IDXGISwapChain::Present")) return false;

		if (!batch.Install(
			swapChainVTable[13],
			reinterpret_cast<void*>(&HkResizeBuffers),
			reinterpret_cast<void**>(&g_origResizeBuffers),
			"IDXGISwapChain::ResizeBuffers")) return false;

		if (!batch.Install(
			g_initialDrawIndexed,
			reinterpret_cast<void*>(&HkDrawIndexed<0>),
			reinterpret_cast<void**>(&g_origDrawIndexed[0]),
			"ID3D11DeviceContext::DrawIndexed")) return false;

		batch.Install(
			g_initialDrawIndexedInstanced,
			reinterpret_cast<void*>(&HkDrawIndexedInstanced<0>),
			reinterpret_cast<void**>(&g_origDrawIndexedInstanced[0]),
			"ID3D11DeviceContext::DrawIndexedInstanced");

		batch.Install(
			g_initialIASetVertexBuffers,
			reinterpret_cast<void*>(&HkIASetVertexBuffers<0>),
			reinterpret_cast<void**>(&g_origIASetVertexBuffers[0]),
			"ID3D11DeviceContext::IASetVertexBuffers");

		batch.Install(
			contextVTable[53],
			reinterpret_cast<void*>(&HkClearDepthStencilView),
			reinterpret_cast<void**>(&g_origClearDepthStencilView),
			"ID3D11DeviceContext::ClearDepthStencilView");

		g_origWndProc = reinterpret_cast<WNDPROC>(
			::SetWindowLongPtrW(m_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HkWndProc)));
		if (!g_origWndProc) return false;
		if (!UI::ImGuiManager::Get().Initialize(m_hwnd, m_device, m_context)) {
			::SetWindowLongPtrW(m_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
			return false;
		}
		batch.Commit();

		// Install multi-layer cursor hooks (MinHook user32 API + host/wrapper IAT) so F6 UI is never
		// trapped inside Fallout 4's center look-box under HighFPSPhysicsFix / ENB / ReShade presets.
		bool minhookClipOk = false;
		bool minhookWarpOk = false;
		void* clipTarget = nullptr;
		if (::MH_CreateHookApiEx(
				L"user32",
				"ClipCursor",
				reinterpret_cast<void*>(&HkClipCursor),
				reinterpret_cast<void**>(&g_origClipCursor),
				&clipTarget) == MH_OK) {
			if (::MH_EnableHook(clipTarget) == MH_OK) {
				minhookClipOk = true;
			} else {
				::MH_RemoveHook(clipTarget);
				g_origClipCursor = nullptr;
			}
		}
		void* warpTarget = nullptr;
		if (::MH_CreateHookApiEx(
				L"user32",
				"SetCursorPos",
				reinterpret_cast<void*>(&HkSetCursorPos),
				reinterpret_cast<void**>(&g_origSetCursorPos),
				&warpTarget) == MH_OK) {
			if (::MH_EnableHook(warpTarget) == MH_OK) {
				minhookWarpOk = true;
			} else {
				::MH_RemoveHook(warpTarget);
				g_origSetCursorPos = nullptr;
			}
		}
		InstallHostIatCursorHooks();
		logger::info(
			"Cursor hooks active (minhookClip={}, minhookWarp={}, iatClip={}, iatWarp={})",
			minhookClipOk,
			minhookWarpOk,
			g_iatClipCount,
			g_iatWarpCount);

		m_cachedExtMods = QueryExternalRenderMods();
		logger::info("D3D11 hooks active (CommunityShaders={}, Upscaler={}, FrameGen={}, ENB={})",
			m_cachedExtMods.communityShaders,
			m_cachedExtMods.fallout4Upscaler,
			m_cachedExtMods.frameGeneration,
			m_cachedExtMods.enbLoaded);

		m_d3dHooksInstalled.store(true, std::memory_order_release);
		return true;
	}

	void __fastcall HookManager::HkPCUpdateMainThread()
	{
		auto& self = Get();
		if (!self.m_d3dAttempted.load(std::memory_order_relaxed) && !self.InstallD3DHooks() && self.m_d3dAttempted.load()) {
			logger::error("D3D hooks failed. Scope processing disabled.");
		}
		// Execute native PCUpdateMainThread FIRST so 1st-person weapon/camera world transforms and any embedded
		// NIF/STS behavior controllers (.hkt / NiVisController) advance for the current frame; then apply FTS
		// stance evaluation and SetAppCulled overrides right before DrawWorld begins.
		if (g_origPCUpdateMainThread) {
			g_origPCUpdateMainThread();
		}
		if (self.AreD3DHooksInstalled() && self.m_mainTickCallback) {
			self.m_mainTickCallback();
		}
	}

	// Game tasks also execute between passes, when the engine reports the
	// native UI ratio. Sample the world pass and publish once per Present.
	static thread_local float sceneX = 1.0f, sceneY = 1.0f;
	static void SampleWorldScale()
	{
		if (const auto* rt = RE::BSGraphics::RenderTargetManager::GetSingleton()) {
			const float x = rt->GetDynamicWidthRatio(), y = rt->GetDynamicHeightRatio();
			if (x > 0 && x < sceneX && y > 0) {
				sceneX = x;
				sceneY = y;
			}
		}
	}
	void HookManager::GetLatchedWorldDynamicScale(float& outScaleX, float& outScaleY) noexcept
	{
		outScaleX = sceneX;
		outScaleY = sceneY;
	}

	void __fastcall HookManager::HkDrawWorldRenderUI(std::uint64_t selfPtr)
	{
		auto& mgr = Get();
		// Native D3D11 can switch DrawIndexed entries on the same immediate
		// context after GameDataReady. Sample at the engine render boundary,
		// outside the draw hot path, and keep each entry's own trampoline.
		if (mgr.AreD3DHooksInstalled() && !g_alternateDrawAttempted.load(std::memory_order_relaxed)) {
			auto* draw = (*reinterpret_cast<void***>(mgr.m_context))[12];
			if (draw != g_initialDrawIndexed && !g_alternateDrawAttempted.exchange(true)) {
				HookBatch batch;
				if (batch.Install(draw, reinterpret_cast<void*>(&HkDrawIndexed<1>),
						reinterpret_cast<void**>(&g_origDrawIndexed[1]), "ID3D11DeviceContext::DrawIndexed (alternate)")) {
					batch.Commit();
				} else {
					logger::error("Failed to intercept alternate DrawIndexed entry");
				}
			}
		}
		if (mgr.AreD3DHooksInstalled() && !g_alternateDrawInstancedAttempted.load(std::memory_order_relaxed)) {
			auto* drawInst = (*reinterpret_cast<void***>(mgr.m_context))[20];
			if (drawInst != g_initialDrawIndexedInstanced && !g_alternateDrawInstancedAttempted.exchange(true)) {
				HookBatch batch;
				if (batch.Install(drawInst, reinterpret_cast<void*>(&HkDrawIndexedInstanced<1>),
						reinterpret_cast<void**>(&g_origDrawIndexedInstanced[1]), "ID3D11DeviceContext::DrawIndexedInstanced (alternate)")) {
					batch.Commit();
				}
			}
		}
		if (mgr.AreD3DHooksInstalled() && !g_alternateIASetVertexBuffersAttempted.load(std::memory_order_relaxed)) {
			auto* iaVb = (*reinterpret_cast<void***>(mgr.m_context))[18];
			if (iaVb != g_initialIASetVertexBuffers && !g_alternateIASetVertexBuffersAttempted.exchange(true)) {
				HookBatch batch;
				if (batch.Install(iaVb, reinterpret_cast<void*>(&HkIASetVertexBuffers<1>),
						reinterpret_cast<void**>(&g_origIASetVertexBuffers[1]), "ID3D11DeviceContext::IASetVertexBuffers (alternate)")) {
					batch.Commit();
				}
			}
		}

		const bool prevInRenderUI = g_inDrawWorldRenderUI;
		SampleWorldScale();
		g_inDrawWorldRenderUI = true;
		if (g_origDrawWorldRenderUI) {
			g_origDrawWorldRenderUI(selfPtr);
		}
		g_inDrawWorldRenderUI = prevInRenderUI;

		const bool forcePreUI = mgr.AreD3DHooksInstalled() && mgr.m_cachedExtMods.ForcePreUI();
		if (mgr.AreD3DHooksInstalled() &&
			(forcePreUI || Gameplay::ScopeRepository::Get().GetEnableRenderBeforeUI())) {
			ScopeRenderer::Get().RenderScopePreUI(mgr.m_device, mgr.m_context, true, false);
		}
	}

	std::uint64_t __fastcall HookManager::HkRenderEffectRange(
		void* self,
		std::uint64_t a2,
		std::uint64_t a3,
		std::uint64_t a4,
		std::uint64_t a5,
		std::uint64_t a6)
	{
		if (g_inDrawWorldRenderUI) {
			SampleWorldScale();
			auto& mgr = Get();
			if (static_cast<std::uint32_t>(a3) == 21u && mgr.m_cachedExtMods.communityShaders &&
				!mgr.m_cachedExtMods.fallout4Upscaler && !mgr.m_cachedExtMods.enbLoaded && mgr.m_device && mgr.m_context) {
				ScopeRenderer::Get().CaptureReconstructionInputs(mgr.m_device, mgr.m_context);
			}
		}
		const std::uint64_t ret = g_origRenderEffectRange
			? g_origRenderEffectRange(self, a2, a3, a4, a5, a6)
			: 0u;

		if (g_inDrawWorldRenderUI) {
			// Intercept right after EndOfFrame ImageSpaceManager::RenderEffectRange(.., 21) inside DrawWorld::Render_UI:
			// at this exact point 3D world + 1st-person weapon + TAA + Tonemap / Upscaler are finished, while ALL 2D HUD /
			// Scaleform menus (crosshair, hitmarker, compass, mod HUDs) have not been rendered yet.
			// Under Community Shaders this also precedes CS's DrawWorld::Render_UI resolve & RT0 clear.
			const std::uint32_t endEffect = static_cast<std::uint32_t>(a3);
			auto& mgr = Get();
			const bool forcePreUI = mgr.AreD3DHooksInstalled() && mgr.m_cachedExtMods.ForcePreUI();
			const bool wantPreUI = mgr.AreD3DHooksInstalled() &&
				(forcePreUI || Gameplay::ScopeRepository::Get().GetEnableRenderBeforeUI());
			if (wantPreUI && endEffect == 21u && mgr.m_device && mgr.m_context) {
				ScopeRenderer::Get().RenderScopePreUI(
					mgr.m_device,
					mgr.m_context,
					true,
					mgr.m_cachedExtMods.communityShaders);
			}
		}
		return ret;
	}

	void __fastcall HookManager::HkUIScreenSpaceRenderMenus(void* selfPtr)
	{
		auto& mgr = Get();
		const bool forcePreUI = mgr.AreD3DHooksInstalled() && mgr.m_cachedExtMods.ForcePreUI();
		if (mgr.AreD3DHooksInstalled() &&
			(forcePreUI || Gameplay::ScopeRepository::Get().GetEnableRenderBeforeUI())) {
			ScopeRenderer::Get().RenderScopePreUI(mgr.m_device, mgr.m_context, true, false);
		}
		if (g_origUIScreenSpaceRenderMenus) {
			g_origUIScreenSpaceRenderMenus(selfPtr);
		}
	}

	void __fastcall HookManager::HkBSBatchRendererDraw(RE::BSRenderPass* pass)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origBSBatchRendererDraw(pass);
			return;
		}
		struct PassScope
		{
			const RE::BSRenderPass* prev;
			explicit PassScope(const RE::BSRenderPass* p) noexcept : prev(ScopeRenderer::SwapCurrentRenderPass(p)) {}
			~PassScope() noexcept { ScopeRenderer::SwapCurrentRenderPass(prev); }
		} scope{ pass };
		g_origBSBatchRendererDraw(pass);
	}

	void __fastcall HookManager::HkRendererDrawTriShape(
		void* self,
		const void* shape,
		std::uint32_t startIndex,
		std::uint32_t numTriangles)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererDrawTriShape(self, shape, startIndex, numTriangles);
			return;
		}
		ScopedDrawingShape scope{ shape };
		g_origRendererDrawTriShape(self, shape, startIndex, numTriangles);
	}

	void __fastcall HookManager::HkRendererDrawTriShapeIndexed(
		void* self,
		const void* shape,
		std::uint32_t startIndex,
		std::uint32_t numTriangles,
		void* indexBuffer)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererDrawTriShapeIndexed(self, shape, startIndex, numTriangles, indexBuffer);
			return;
		}
		ScopedDrawingShape scope{ shape };
		g_origRendererDrawTriShapeIndexed(self, shape, startIndex, numTriangles, indexBuffer);
	}

	void __fastcall HookManager::HkRendererDrawTriShapeLargeIndices(
		void* self,
		const void* shape,
		std::uint32_t startIndex,
		std::uint32_t numTriangles)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererDrawTriShapeLargeIndices(self, shape, startIndex, numTriangles);
			return;
		}
		ScopedDrawingShape scope{ shape };
		g_origRendererDrawTriShapeLargeIndices(self, shape, startIndex, numTriangles);
	}

	void __fastcall HookManager::HkRendererDrawInstancedTriShape(
		void* self,
		const void* shape,
		std::uint32_t startIndex,
		std::uint32_t numTriangles,
		std::uint32_t numInstances,
		std::uint64_t vertexDesc,
		void* instanceStream)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererDrawInstancedTriShape(self, shape, startIndex, numTriangles, numInstances, vertexDesc, instanceStream);
			return;
		}
		ScopedDrawingShape scope{ shape };
		g_origRendererDrawInstancedTriShape(self, shape, startIndex, numTriangles, numInstances, vertexDesc, instanceStream);
	}

	void __fastcall HookManager::HkRendererDrawDynamicTriShape(
		void* self,
		const void* shape,
		void* drawData,
		std::uint32_t startIndex,
		std::uint32_t numTriangles,
		void* indexBuffer)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererDrawDynamicTriShape(self, shape, drawData, startIndex, numTriangles, indexBuffer);
			return;
		}
		ScopedDrawingShape scope{ shape };
		g_origRendererDrawDynamicTriShape(self, shape, drawData, startIndex, numTriangles, indexBuffer);
	}

	void __fastcall HookManager::HkRendererProcessCommandBuffer(
		void* self,
		char** records)
	{
		if (!ScopeRenderer::Get().IsThermalDepthCaptureActive()) {
			g_origRendererProcessCommandBuffer(self, records);
			return;
		}
		struct CmdScope
		{
			char* const* prevRecs;
			std::uintptr_t prevStride;
			explicit CmdScope(char* const* r) noexcept :
				prevRecs(ScopeRenderer::SwapCurrentCommandRecords(r)),
				prevStride(ScopeRenderer::SwapCurrentCommandStrideAddr(0))
			{}
			~CmdScope() noexcept
			{
				ScopeRenderer::SwapCurrentCommandStrideAddr(prevStride);
				ScopeRenderer::SwapCurrentCommandRecords(prevRecs);
			}
		} scope{ records };
		g_origRendererProcessCommandBuffer(self, records);
	}

	namespace
	{
		EXTERN_C IMAGE_DOS_HEADER __ImageBase;

		std::pair<std::uintptr_t, std::uintptr_t> ComputeSelfImageBounds() noexcept
		{
			const auto base = reinterpret_cast<std::uintptr_t>(&__ImageBase);
			const auto* dos = &__ImageBase;
			if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
				return { 0u, 0u };
			}
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + static_cast<std::uintptr_t>(dos->e_lfanew));
			if (nt->Signature != IMAGE_NT_SIGNATURE) {
				return { 0u, 0u };
			}
			return { base, base + static_cast<std::uintptr_t>(nt->OptionalHeader.SizeOfImage) };
		}

		const std::pair<std::uintptr_t, std::uintptr_t> g_selfImageBounds = ComputeSelfImageBounds();
		thread_local const void* g_passthroughDrawCaller = nullptr;

		[[msvc::noinline]] bool InterceptDrawIndexedSlow(
			ScopeRenderer& renderer,
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation) noexcept
		{
			return renderer.OnDrawIndexed(context, indexCount, startIndexLocation, baseVertexLocation);
		}
	}

	const void* HookManager::ResolvePassthroughDrawIndexedCaller(const void* returnSite) noexcept
	{
		const auto addr = reinterpret_cast<std::uintptr_t>(returnSite);
		if (addr < g_selfImageBounds.first || addr >= g_selfImageBounds.second) {
			return nullptr;
		}
		if (ScopeRenderer::Get().ShouldInterceptDrawIndexed()) {
			return nullptr;
		}
		return g_passthroughDrawCaller;
	}

	template <unsigned Slot>
	void __stdcall HookManager::HkDrawIndexed(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation)
	{
		auto& renderer = ScopeRenderer::Get();
		// Single inline relaxed atomic load when scope capture is inactive.
		if (renderer.ShouldInterceptDrawIndexed()) [[unlikely]] {
			if (InterceptDrawIndexedSlow(renderer, context, indexCount, startIndexLocation, baseVertexLocation)) {
				return; // Target lens mesh captured & suppressed from main pass
			}
		}
		const void* const prevCaller = g_passthroughDrawCaller;
		if (!prevCaller) {
			g_passthroughDrawCaller = _ReturnAddress();
		}
		g_origDrawIndexed[Slot](context, indexCount, startIndexLocation, baseVertexLocation);
		g_passthroughDrawCaller = prevCaller;
		if (renderer.ShouldInterceptThermalDraws()) [[unlikely]] {
			renderer.OnPostWorldDrawIndexed(context, indexCount, startIndexLocation, baseVertexLocation, g_origDrawIndexed[Slot]);
		}
	}

	template <unsigned Slot>
	void __stdcall HookManager::HkDrawIndexedInstanced(
		ID3D11DeviceContext* context,
		UINT indexCountPerInstance,
		UINT instanceCount,
		UINT startIndexLocation,
		INT baseVertexLocation,
		UINT startInstanceLocation)
	{
		auto& renderer = ScopeRenderer::Get();
		g_origDrawIndexedInstanced[Slot](
			context, indexCountPerInstance, instanceCount, startIndexLocation, baseVertexLocation, startInstanceLocation);
		if (instanceCount >= 1u && renderer.ShouldInterceptThermalDraws()) [[unlikely]] {
			renderer.OnPostWorldDrawIndexedInstanced(
				context,
				indexCountPerInstance,
				instanceCount,
				startIndexLocation,
				baseVertexLocation,
				startInstanceLocation,
				g_origDrawIndexedInstanced[Slot]);
		}
	}

	template <unsigned Slot>
	void __stdcall HookManager::HkIASetVertexBuffers(
		ID3D11DeviceContext* context,
		UINT startSlot,
		UINT numBuffers,
		ID3D11Buffer* const* ppVertexBuffers,
		const UINT* pStrides,
		const UINT* pOffsets)
	{
		if (ScopeRenderer::HasActiveCommandRecords() && startSlot == 0u && pStrides != nullptr) [[unlikely]] {
			ScopeRenderer::SetCurrentCommandStrideAddr(reinterpret_cast<std::uintptr_t>(pStrides));
		}
		g_origIASetVertexBuffers[Slot](context, startSlot, numBuffers, ppVertexBuffers, pStrides, pOffsets);
	}

	void __stdcall HookManager::HkClearDepthStencilView(
		ID3D11DeviceContext* context,
		ID3D11DepthStencilView* depthStencilView,
		UINT clearFlags,
		FLOAT depth,
		UINT8 stencil)
	{
		auto& renderer = ScopeRenderer::Get();
		if ((clearFlags & D3D11_CLEAR_DEPTH) != 0u && renderer.IsThermalDepthCaptureActive()) [[unlikely]] {
			renderer.OnBeforeClearDepthStencilView(context, depthStencilView);
		}
		g_origClearDepthStencilView(context, depthStencilView, clearFlags, depth, stencil);
	}

	HRESULT __stdcall HookManager::HkPresent(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags)
	{
		auto& mgr = Get();
		if (!mgr.AreD3DHooksInstalled() || swapChain != mgr.m_swapChain || (flags & DXGI_PRESENT_TEST)) {
			return g_origPresent(swapChain, syncInterval, flags);
		}
		sceneX = sceneY = 1.0f;
		{
			ScopeRenderer::Get().SyncSubmeshFiltersOnRenderThread(mgr.m_device, mgr.m_context);
		}
		const bool forcePreUI = mgr.AreD3DHooksInstalled() && mgr.m_cachedExtMods.ForcePreUI();
		if (mgr.AreD3DHooksInstalled() &&
			!forcePreUI &&
			!Gameplay::ScopeRepository::Get().GetEnableRenderBeforeUI()) {
			ScopeRenderer::Get().RenderScopePreUI(mgr.m_device, mgr.m_context, true);
		}
		ScopeRenderer::Get().NotifyFramePresented();
		UI::ImGuiManager::Get().RenderFrame(swapChain);
		return g_origPresent(swapChain, syncInterval, flags);
	}

	HRESULT __stdcall HookManager::HkResizeBuffers(
		IDXGISwapChain* swapChain,
		UINT bufferCount,
		UINT width,
		UINT height,
		DXGI_FORMAT newFormat,
		UINT swapChainFlags)
	{
		if (!Get().AreD3DHooksInstalled() || swapChain != Get().m_swapChain) {
			return g_origResizeBuffers(swapChain, bufferCount, width, height, newFormat, swapChainFlags);
		}
		UI::ImGuiManager::Get().OnBeforeResize();
		return g_origResizeBuffers(swapChain, bufferCount, width, height, newFormat, swapChainFlags);
	}

	LRESULT __stdcall HookManager::HkWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (UI::ImGuiManager::Get().HandleWndProc(hwnd, msg, wParam, lParam)) {
			return TRUE;
		}
		return ::CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
	}

	void HookManager::RefreshMenuCursorBounds(HWND hwnd) noexcept
	{
		if (!hwnd || !::IsWindow(hwnd) || ::GetForegroundWindow() != hwnd) {
			return;
		}
		RECT client{};
		POINT origin{};
		if (!::GetClientRect(hwnd, &client) || client.right <= 0 || client.bottom <= 0 || !::ClientToScreen(hwnd, &origin)) {
			return;
		}
		POINT corner{ client.right, client.bottom };
		if (!::ClientToScreen(hwnd, &corner)) {
			return;
		}
		const RECT bounds{ origin.x, origin.y, corner.x, corner.y };
		const LONG vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
		const LONG vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
		const RECT desktop{ vx, vy, vx + ::GetSystemMetrics(SM_CXVIRTUALSCREEN), vy + ::GetSystemMetrics(SM_CYVIRTUALSCREEN) };
		RECT visible{};
		if (!::IntersectRect(&visible, &bounds, &desktop)) {
			return;
		}

		std::lock_guard lock(g_cursorMutex);
		RECT prior{};
		if (!::GetClipCursor(&prior)) {
			return;
		}
		const bool opening = !g_editorCursor.Active();
		if (!opening && ::EqualRect(&visible, &prior) && ::EqualRect(g_editorCursor.Bounds(), &visible)) {
			return;
		}
		g_inCursorHook = true;
		const BOOL clipped = CallUnderlyingClip(&visible);
		g_inCursorHook = false;
		if (clipped) {
			g_editorCursor.Show(visible, prior, desktop);
		}
	}

	void HookManager::ReleaseMenuCursorBounds(bool focused) noexcept
	{
		std::lock_guard lock(g_cursorMutex);
		if (!g_editorCursor.Active()) {
			return;
		}
		RECT current{};
		::GetClipCursor(&current);
		g_inCursorHook = true;
		g_editorCursor.Hide(focused, current, [](const RECT* r) { return CallUnderlyingClip(r); });
		g_inCursorHook = false;
	}

	BOOL __stdcall HookManager::HkClipCursor(const RECT* rect)
	{
		if (g_inCursorHook || !UI::ImGuiManager::Get().IsMenuOpen()) {
			return g_origClipCursor ? g_origClipCursor(rect) : ::ClipCursor(rect);
		}
		std::lock_guard lock(g_cursorMutex);
		const HWND owner = Get().m_hwnd;
		if (g_editorCursor.Active() && owner && ::GetForegroundWindow() == owner) {
			g_editorCursor.Request(rect);
			g_inCursorHook = true;
			const BOOL ok = CallUnderlyingClip(g_editorCursor.Bounds());
			g_inCursorHook = false;
			return ok;
		}
		return g_origClipCursor ? g_origClipCursor(rect) : ::ClipCursor(rect);
	}

	BOOL __stdcall HookManager::HkSetCursorPos(int x, int y)
	{
		if (g_inCursorHook || !UI::ImGuiManager::Get().IsMenuOpen()) {
			return g_origSetCursorPos ? g_origSetCursorPos(x, y) : ::SetCursorPos(x, y);
		}
		std::lock_guard lock(g_cursorMutex);
		const HWND owner = Get().m_hwnd;
		if (g_editorCursor.Active() && owner && ::GetForegroundWindow() == owner) {
			return TRUE;
		}
		return g_origSetCursorPos ? g_origSetCursorPos(x, y) : ::SetCursorPos(x, y);
	}
}
