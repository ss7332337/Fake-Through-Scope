#pragma once

#include <MinHook.h>
#include <array>

namespace FTS::Rendering
{
	// Only remove hooks created by this installation attempt, in reverse order.
	struct HookBatch
	{
		HookBatch() = default;
		HookBatch(const HookBatch&) = delete;
		HookBatch& operator=(const HookBatch&) = delete;

		std::array<void*, 16> targets{};
		std::size_t count{};

		bool Install(void* target, void* detour, void** original, const char* name)
		{
			if (!target) return false;
			if (count == targets.size()) {
				logger::error("HookBatch capacity ({}) exceeded while installing {}", targets.size(), name);
				return false;
			}
			auto status = ::MH_CreateHook(target, detour, original);
			if (status == MH_OK) {
				status = ::MH_EnableHook(target);
				if (status == MH_OK) {
					targets[count++] = target;
					logger::info("Installed hook: {}", name);
					return true;
				}
				::MH_RemoveHook(target);
			}
			logger::warn("Hook {} unavailable (MinHook status {})", name, static_cast<int>(status));
			return false;
		}

		void Commit() noexcept { count = 0; }
		~HookBatch()
		{
			while (count) {
				if (::MH_RemoveHook(targets[--count]) != MH_OK) logger::error("Hook rollback failed");
			}
		}
	};
}
