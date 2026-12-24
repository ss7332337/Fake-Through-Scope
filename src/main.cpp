#include "compat/RELIDManager.h"
#include "foundation/RuntimeSupport.h"
#include "gameplay/ScopedMeshModifier.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/ThermalActorTracker.h"
#include "gameplay/WeaponStateTracker.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/HookManager.h"
#include "rendering/ScopeRenderer.h"
#include "ui/ImGuiManager.h"

#include <MinHook.h>
#include <filesystem>

namespace
{
	bool InitializeLogging()
	{
		static const bool initialized = []() {
			try {
#ifndef NDEBUG
				auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
				auto path = logger::log_directory();
				if (!path) {
					return false;
				}
				std::error_code ec;
				std::filesystem::create_directories(*path, ec);
				*path /= std::format("{}.log", Version::PROJECT);
				auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
#endif
				auto log = std::make_shared<spdlog::logger>("global log"s, std::move(sink));
#ifndef NDEBUG
				log->set_level(spdlog::level::trace);
#else
				log->set_level(spdlog::level::info);
				log->flush_on(spdlog::level::info);
#endif
				spdlog::set_default_logger(std::move(log));
				spdlog::set_pattern("%s(%#): [%^%l%$] %v"s);

				logger::info("=== {} v{}.{}.{} ===",
					Version::PROJECT, Version::MAJOR, Version::MINOR, Version::PATCH);
				return true;
			} catch (...) {
				return false;
			}
		}();
		return initialized;
	}

	bool ValidateRuntime(const F4SE::QueryInterface* f4se)
	{
		if (!InitializeLogging() || !f4se) {
			return false;
		}
		const auto ver = f4se->RuntimeVersion();
		const FTS::Foundation::RuntimeVersion tuple{
			static_cast<std::uint16_t>(ver[0]),
			static_cast<std::uint16_t>(ver[1]),
			static_cast<std::uint16_t>(ver[2]),
			static_cast<std::uint16_t>(ver[3])
		};
		if (!FTS::Foundation::IsSupportedRuntime(tuple, f4se->IsEditor())) {
			logger::critical(
				"Unsupported Fallout 4 runtime {} (editor={}); supported runtimes: OG 1.10.163.0, NG 1.10.984.0, AE 1.11.240.0. Aborting load safely.",
				ver.string(), f4se->IsEditor());
			return false;
		}
		return true;
	}

	// Backward-compatible Papyrus native function for legacy animation-flavor switch scripts (e.g. QMW / Tooun)
	bool PapyrusOnChangeAnimFlavor(std::monostate, RE::BGSKeyword*)
	{
		FTS::Gameplay::WeaponStateTracker::Get().MarkDirty();
		return true;
	}

	bool RegisterPapyrusFunctions(RE::BSScript::IVirtualMachine* vm)
	{
		if (!vm) {
			return false;
		}
		vm->BindNativeMethod("FakeThroughScope"sv, "OnChangeAnimFlavor"sv, PapyrusOnChangeAnimFlavor);
		return true;
	}

	void HandleF4SEMessage(F4SE::MessagingInterface::Message* msg)
	{
		if (!msg) {
			return;
		}
		switch (msg->type) {
		case F4SE::MessagingInterface::kGameDataReady:
			if (!msg->data) {
				return;
			}
			if (!FTS::Rendering::HookManager::Get().InstallEngineHooks()) {
				logger::critical("Required engine hooks failed. Scope processing disabled.");
				return;
			}
			logger::info("GameDataReady: loading FTS configs and installing event sinks");
			FTS::Gameplay::ScopeRepository::Get().LoadAll();
			FTS::Gameplay::WeaponStateTracker::Get().InitializeEventSinks();
			if (!FTS::Rendering::HookManager::Get().InstallD3DHooks()) logger::warn("D3D hooks unavailable at GameDataReady");
			break;

		case F4SE::MessagingInterface::kPreSaveGame:
			FTS::Gameplay::ZoomDataController::Get().RestoreOriginal();
			FTS::Gameplay::ScopedMeshModifier::Get().RestoreBaselineState();
			break;

		case F4SE::MessagingInterface::kPreLoadGame:
			FTS::UI::ImGuiManager::Get().CloseMenu();
			FTS::Gameplay::ScopeStanceMachine::Get().SetInGame(false);
			FTS::Gameplay::WeaponStateTracker::Get().ResetForGameLoad();
			FTS::Gameplay::ZoomDataController::Get().RestoreOriginal();
			FTS::Gameplay::ThermalActorTracker::Get().Reset();
			FTS::Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
			FTS::Rendering::ScopeRenderer::Get().ClearGeometryCaches();
			break;

		case F4SE::MessagingInterface::kPostLoadGame:
			FTS::UI::ImGuiManager::Get().CloseMenu();
			FTS::Gameplay::WeaponStateTracker::Get().InitializeEventSinks();
			FTS::Gameplay::WeaponStateTracker::Get().MarkDirty();
			FTS::Gameplay::ScopeStanceMachine::Get().SetInGame(msg->data != nullptr);
			break;

		case F4SE::MessagingInterface::kNewGame:
			FTS::UI::ImGuiManager::Get().CloseMenu();
			FTS::Gameplay::WeaponStateTracker::Get().InitializeEventSinks();
			FTS::Gameplay::WeaponStateTracker::Get().ResetForGameLoad();
			FTS::Gameplay::ThermalActorTracker::Get().Reset();
			FTS::Rendering::ScopeRenderer::Get().ClearThermalSnapshot();
			FTS::Rendering::ScopeRenderer::Get().ClearGeometryCaches();
			FTS::Gameplay::ScopeStanceMachine::Get().SetInGame(true);
			break;

		default:
			break;
		}
	}
}

// Retained for OG 1.10.163 F4SE loader compatibility. NG/AE loaders read F4SEPlugin_Version and enter F4SEPlugin_Load directly.
F4SE_EXPORT bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface* f4se, F4SE::PluginInfo* info)
{
	if (!info) {
		return false;
	}
	info->infoVersion = F4SE::PluginInfo::kVersion;
	info->name = Version::PROJECT.data();
	info->version = Version::VERSION.pack();
	return ValidateRuntime(f4se);
}

F4SE_EXPORT bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* f4se)
{
	// Unified admission gate (always executes on OG, NG, and AE)
	if (!ValidateRuntime(f4se)) {
		return false;
	}

	F4SE::Init(f4se, F4SE::InitInfo{
		.log = false,
		.trampoline = true,
		.trampolineSize = 256,
		.hook = false
	});

	const MH_STATUS mhStatus = ::MH_Initialize();
	if (mhStatus != MH_OK && mhStatus != MH_ERROR_ALREADY_INITIALIZED) {
		logger::critical("MinHook initialization failed (status={})", static_cast<int>(mhStatus));
		return false;
	}

	if (!FTS::Compat::RELIDManager::Get().Initialize()) {
		return false;
	}

	auto& hooks = FTS::Rendering::HookManager::Get();
	hooks.SetMainThreadTickCallback([]() {
		FTS::Gameplay::ScopeStanceMachine::Get().TickMainThread();
	});

	const auto* messaging = F4SE::GetMessagingInterface();
	if (!messaging || !messaging->RegisterListener(HandleF4SEMessage)) {
		logger::critical("Failed to register F4SE messaging listener");
		return false;
	}

	if (const auto* papyrus = F4SE::GetPapyrusInterface()) {
		papyrus->Register(RegisterPapyrusFunctions);
	}
	logger::info("FakeThroughScope loaded successfully on {}", FTS::Compat::RELIDManager::Get().GetProfileName());
	return true;
}

F4SE_EXPORT constinit auto F4SEPlugin_Version = []() noexcept {
	F4SE::PluginVersionData data{};
	data.AuthorName(Version::AUTHOR);
	data.PluginName(Version::PROJECT);
	data.PluginVersion(Version::VERSION);

	data.addressIndependence = 0;
	data.structureIndependence = 0;
	data.UsesSigScanning(false);
	data.HasNoStructUse(false);

	data.CompatibleVersions({
		F4SE::RUNTIME_1_10_163,
		F4SE::RUNTIME_1_10_984,
		F4SE::RUNTIME_1_11_240
	});
	return data;
}();
