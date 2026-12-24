#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ScopeCoexistence
{
	inline constexpr std::uint32_t kAbiVersion = 1;
	inline constexpr const wchar_t* kTtsModuleName = L"TrueThroughScope.dll";
	inline constexpr const wchar_t* kFtsModuleName = L"FakeThroughScope.dll";

	inline constexpr const char* kFnTtsQueryState = "TTS_QueryCoexistenceState";
	inline constexpr const char* kFnTtsDoesConfigMatch = "TTS_DoesConfigMatchWeapon";
	inline constexpr const char* kFnTtsQueryOriginalZoom = "TTS_QueryOriginalZoomData";

	inline constexpr const char* kFnFtsQueryState = "FTS_QueryCoexistenceState";
	inline constexpr const char* kFnFtsShouldOverrideTts = "FTS_ShouldOverrideTtsForWeapon";
	inline constexpr const char* kFnFtsResolvePassthroughCaller = "FTS_ResolvePassthroughDrawIndexedCaller";

	struct ScopeFormIdPair
	{
		const char* modFileName;     // UTF-8 ESP/ESM/ESL filename (e.g. "MyWeapon.esp")
		std::uint32_t localFormID;   // Lower 24-bit / 12-bit local FormID
		std::uint32_t reserved;
	};
	static_assert(std::is_standard_layout_v<ScopeFormIdPair>);
	static_assert(std::is_trivially_copyable_v<ScopeFormIdPair>);
	static_assert(sizeof(ScopeFormIdPair) == 16);

	struct ScopeWeaponMatchQuery
	{
		std::uint32_t structSize;
		std::uint32_t abiVersion;
		const char* weaponModName;
		std::uint32_t weaponLocalFormID;
		std::uint32_t attachedModCount;
		const ScopeFormIdPair* attachedMods;
	};
	static_assert(std::is_standard_layout_v<ScopeWeaponMatchQuery>);
	static_assert(std::is_trivially_copyable_v<ScopeWeaponMatchQuery>);
	static_assert(sizeof(ScopeWeaponMatchQuery) == 32);

	struct TtsCoexistenceSnapshot
	{
		std::uint32_t structSize;
		std::uint32_t abiVersion;
		std::uint8_t runtimeReady;
		std::uint8_t editorMenuOpen;
		std::uint8_t ownsCurrentWeapon;
		std::uint8_t apertureActive;
		std::uint32_t ownedWeaponFormID;
		std::uintptr_t ownedInstancePtr;
	};
	static_assert(std::is_standard_layout_v<TtsCoexistenceSnapshot>);
	static_assert(std::is_trivially_copyable_v<TtsCoexistenceSnapshot>);
	static_assert(sizeof(TtsCoexistenceSnapshot) == 24);

	struct FtsCoexistenceSnapshot
	{
		std::uint32_t structSize;
		std::uint32_t abiVersion;
		std::uint8_t runtimeReady;
		std::uint8_t workbenchMenuOpen;
		std::uint8_t ownsCurrentWeapon;
		std::uint8_t scopeActive;
		std::uint8_t drawInterceptActive;
		std::uint8_t reserved[3];
		std::uintptr_t ownedInstancePtr;
		std::uintptr_t syntheticZoomFormPtr;
	};
	static_assert(std::is_standard_layout_v<FtsCoexistenceSnapshot>);
	static_assert(std::is_trivially_copyable_v<FtsCoexistenceSnapshot>);
	static_assert(sizeof(FtsCoexistenceSnapshot) == 32);

	using TtsQueryStateFn = bool(__cdecl*)(TtsCoexistenceSnapshot* out) noexcept;
	using TtsDoesConfigMatchFn = bool(__cdecl*)(const ScopeWeaponMatchQuery* query) noexcept;
	using TtsQueryOriginalZoomFn = bool(__cdecl*)(const void* zoomForm, float* outFovMult, float* outOffsetXYZ) noexcept;

	using FtsQueryStateFn = bool(__cdecl*)(FtsCoexistenceSnapshot* out) noexcept;
	using FtsShouldOverrideTtsFn = bool(__cdecl*)(const ScopeWeaponMatchQuery* query) noexcept;
	using FtsResolvePassthroughCallerFn = const void*(__cdecl*)(const void* returnSite) noexcept;

	namespace Detail
	{
		struct TtsPeerCache
		{
			std::atomic<HMODULE> module{ nullptr };
			std::atomic<TtsQueryStateFn> queryState{ nullptr };
			std::atomic<TtsDoesConfigMatchFn> doesConfigMatch{ nullptr };
			std::atomic<TtsQueryOriginalZoomFn> queryOriginalZoom{ nullptr };
		};

		struct FtsPeerCache
		{
			std::atomic<HMODULE> module{ nullptr };
			std::atomic<FtsQueryStateFn> queryState{ nullptr };
			std::atomic<FtsShouldOverrideTtsFn> shouldOverrideTts{ nullptr };
			std::atomic<FtsResolvePassthroughCallerFn> resolvePassthroughCaller{ nullptr };
		};

		inline TtsPeerCache& GetTtsPeerCache() noexcept
		{
			static TtsPeerCache cache{};
			return cache;
		}

		inline FtsPeerCache& GetFtsPeerCache() noexcept
		{
			static FtsPeerCache cache{};
			return cache;
		}

		inline HMODULE RefreshTtsPeerLocked() noexcept
		{
			auto& cache = GetTtsPeerCache();
			const HMODULE mod = ::GetModuleHandleW(kTtsModuleName);
			if (mod == cache.module.load(std::memory_order_acquire)) {
				return mod;
			}
			if (!mod) {
				cache.queryState.store(nullptr, std::memory_order_release);
				cache.doesConfigMatch.store(nullptr, std::memory_order_release);
				cache.queryOriginalZoom.store(nullptr, std::memory_order_release);
				cache.module.store(nullptr, std::memory_order_release);
				return nullptr;
			}
			cache.queryState.store(
				reinterpret_cast<TtsQueryStateFn>(::GetProcAddress(mod, kFnTtsQueryState)),
				std::memory_order_release);
			cache.doesConfigMatch.store(
				reinterpret_cast<TtsDoesConfigMatchFn>(::GetProcAddress(mod, kFnTtsDoesConfigMatch)),
				std::memory_order_release);
			cache.queryOriginalZoom.store(
				reinterpret_cast<TtsQueryOriginalZoomFn>(::GetProcAddress(mod, kFnTtsQueryOriginalZoom)),
				std::memory_order_release);
			cache.module.store(mod, std::memory_order_release);
			return mod;
		}

		inline HMODULE RefreshFtsPeerLocked() noexcept
		{
			auto& cache = GetFtsPeerCache();
			const HMODULE mod = ::GetModuleHandleW(kFtsModuleName);
			if (mod == cache.module.load(std::memory_order_acquire)) {
				return mod;
			}
			if (!mod) {
				cache.queryState.store(nullptr, std::memory_order_release);
				cache.shouldOverrideTts.store(nullptr, std::memory_order_release);
				cache.resolvePassthroughCaller.store(nullptr, std::memory_order_release);
				cache.module.store(nullptr, std::memory_order_release);
				return nullptr;
			}
			cache.queryState.store(
				reinterpret_cast<FtsQueryStateFn>(::GetProcAddress(mod, kFnFtsQueryState)),
				std::memory_order_release);
			cache.shouldOverrideTts.store(
				reinterpret_cast<FtsShouldOverrideTtsFn>(::GetProcAddress(mod, kFnFtsShouldOverrideTts)),
				std::memory_order_release);
			cache.resolvePassthroughCaller.store(
				reinterpret_cast<FtsResolvePassthroughCallerFn>(::GetProcAddress(mod, kFnFtsResolvePassthroughCaller)),
				std::memory_order_release);
			cache.module.store(mod, std::memory_order_release);
			return mod;
		}
	}  // namespace Detail

	// ---- Client helpers for querying peer TrueThroughScope.dll ----

	inline void RefreshTtsPeerCache() noexcept
	{
		(void)Detail::RefreshTtsPeerLocked();
	}

	inline bool QueryPeerTtsState(TtsCoexistenceSnapshot& out) noexcept
	{
		out = {};
		out.structSize = sizeof(TtsCoexistenceSnapshot);
		out.abiVersion = kAbiVersion;
		if (!Detail::RefreshTtsPeerLocked()) {
			return false;
		}
		const auto fn = Detail::GetTtsPeerCache().queryState.load(std::memory_order_acquire);
		return fn ? fn(&out) : false;
	}

	inline bool IsPeerTtsMenuOpen() noexcept
	{
		TtsCoexistenceSnapshot snap{};
		return QueryPeerTtsState(snap) && snap.editorMenuOpen != 0;
	}

	inline bool DoesPeerTtsMatchWeapon(const ScopeWeaponMatchQuery& query) noexcept
	{
		if (!Detail::RefreshTtsPeerLocked()) {
			return false;
		}
		const auto fn = Detail::GetTtsPeerCache().doesConfigMatch.load(std::memory_order_acquire);
		return fn ? fn(&query) : false;
	}

	inline bool QueryPeerTtsOriginalZoomData(const void* zoomForm, float& outFovMult, float outOffsetXYZ[3]) noexcept
	{
		if (!zoomForm || !outOffsetXYZ || !Detail::RefreshTtsPeerLocked()) {
			return false;
		}
		const auto fn = Detail::GetTtsPeerCache().queryOriginalZoom.load(std::memory_order_acquire);
		return fn ? fn(zoomForm, &outFovMult, outOffsetXYZ) : false;
	}

	// ---- Client helpers for querying peer FakeThroughScope.dll ----

	inline void RefreshFtsPeerCache() noexcept
	{
		(void)Detail::RefreshFtsPeerLocked();
	}

	inline bool QueryPeerFtsState(FtsCoexistenceSnapshot& out) noexcept
	{
		out = {};
		out.structSize = sizeof(FtsCoexistenceSnapshot);
		out.abiVersion = kAbiVersion;
		if (!Detail::RefreshFtsPeerLocked()) {
			return false;
		}
		const auto fn = Detail::GetFtsPeerCache().queryState.load(std::memory_order_acquire);
		return fn ? fn(&out) : false;
	}

	inline bool IsPeerFtsMenuOpen() noexcept
	{
		FtsCoexistenceSnapshot snap{};
		return QueryPeerFtsState(snap) && snap.workbenchMenuOpen != 0;
	}

	inline bool IsPeerFtsSyntheticZoomForm(const void* zoomForm) noexcept
	{
		if (!zoomForm) {
			return false;
		}
		FtsCoexistenceSnapshot snap{};
		return QueryPeerFtsState(snap) &&
		       snap.syntheticZoomFormPtr != 0 &&
		       snap.syntheticZoomFormPtr == reinterpret_cast<std::uintptr_t>(zoomForm);
	}

	inline bool ShouldPeerFtsOverrideTts(const ScopeWeaponMatchQuery& query) noexcept
	{
		if (!Detail::RefreshFtsPeerLocked()) {
			return false;
		}
		const auto fn = Detail::GetFtsPeerCache().shouldOverrideTts.load(std::memory_order_acquire);
		return fn ? fn(&query) : false;
	}

	// Zero-syscall hot-path helper for D3D11 DrawIndexed caller resolution.
	// Call RefreshFtsPeerCache() once per main-thread tick to populate the cached function pointer.
	inline const void* ResolvePeerFtsPassthroughCaller(const void* returnSite) noexcept
	{
		if (!returnSite) {
			return nullptr;
		}
		const auto fn = Detail::GetFtsPeerCache().resolvePassthroughCaller.load(std::memory_order_acquire);
		return fn ? fn(returnSite) : nullptr;
	}
}  // namespace ScopeCoexistence
