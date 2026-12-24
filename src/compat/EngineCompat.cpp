#include "compat/EngineCompat.h"
#include "compat/RELIDManager.h"
#include "foundation/FovProjectionMath.h"
#include "foundation/ThermalNucMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace FTS::Compat
{
	RE::BSInputEventReceiver* AsInputEventReceiver(RE::PlayerCamera* camera) noexcept
	{
		return camera ? static_cast<RE::BSInputEventReceiver*>(camera) : nullptr;
	}

	RE::BSTEventSink<RE::BSAnimationGraphEvent>* AsAnimGraphSink(RE::Actor* actor) noexcept
	{
		return actor ? static_cast<RE::BSTEventSink<RE::BSAnimationGraphEvent>*>(actor) : nullptr;
	}

	RE::TESForm* LookupFormInMod(std::string_view modFileName, std::uint32_t localFormID)
	{
		if (modFileName.empty() || localFormID == 0) {
			return nullptr;
		}
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) {
			return nullptr;
		}
		return dh->LookupForm(localFormID & 0x00FFFFFFu, modFileName);
	}

	bool ReadAnimGraphBool(RE::Actor* actor, const RE::BSFixedString& variableName, bool& outValue)
	{
		if (!actor || variableName.empty()) {
			return false;
		}
		return actor->GetGraphVariableImplBool(variableName, outValue);
	}

	bool ReadAnimGraphInt(RE::Actor* actor, const RE::BSFixedString& variableName, std::int32_t& outValue)
	{
		if (!actor || variableName.empty()) {
			return false;
		}
		return actor->GetGraphVariableImplInt(variableName, outValue);
	}

	TriShapeHardwareBinding ExtractHardwareBinding(const RE::BSTriShape* shape) noexcept
	{
		TriShapeHardwareBinding result{};
		if (!shape || const_cast<RE::BSTriShape*>(shape)->IsDynamicTriShape() != nullptr || !shape->rendererData || shape->numTriangles == 0) {
			return result;
		}

		const auto* gpuShape = static_cast<const RE::BSGraphics::TriShape*>(shape->rendererData);
		if (!gpuShape || !gpuShape->vertexBuffer || !gpuShape->indexBuffer) {
			return result;
		}

		auto descCopy = gpuShape->vertexDesc;
		if (!descCopy.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)) {
			return result;
		}

		result.vertexBuffer = reinterpret_cast<ID3D11Buffer*>(gpuShape->vertexBuffer->buffer);
		result.indexBuffer = reinterpret_cast<ID3D11Buffer*>(gpuShape->indexBuffer->buffer);
		result.vertexOffset = gpuShape->vertexBuffer->dataOffset;
		result.vertexStride = descCopy.GetSize();
		result.numVertices = shape->numVertices;
		result.indexOffset = gpuShape->indexBuffer->dataOffset;
		result.indexCount = shape->numTriangles * 3u;
		result.fullPrecisionPos = descCopy.HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC);
		return result;
	}

	bool IsActorGeometryStreaming(const RE::BSGeometry* geom) noexcept
	{
		if (!geom || geom->GetAppCulled()) {
			return false;
		}
		auto* shape = const_cast<RE::BSGeometry*>(geom)->IsTriShape();
		if (!shape || shape->numTriangles == 0 || shape->numVertices == 0) {
			return false;
		}
		if (!geom->rendererData) {
			return true;
		}
		const auto* gpuShape = static_cast<const RE::BSGraphics::TriShape*>(geom->rendererData);
		if (!gpuShape->indexBuffer || !gpuShape->indexBuffer->buffer || gpuShape->indexBuffer->pendingRequests.load_unchecked() != 0u) {
			return true;
		}
		const bool isDynamic = (const_cast<RE::BSTriShape*>(shape)->IsDynamicTriShape() != nullptr);
		if (!isDynamic && (!gpuShape->vertexBuffer || !gpuShape->vertexBuffer->buffer || gpuShape->vertexBuffer->pendingRequests.load_unchecked() != 0u)) {
			return true;
		}
		return false;
	}

	void ExtractActorThermalSpans(const RE::BSGeometry* geom, std::vector<ActorThermalIbSpan>& outSpans)
	{
		if (!geom || !geom->rendererData) {
			return;
		}
		auto* shape = const_cast<RE::BSGeometry*>(geom)->IsTriShape();
		if (!shape || shape->numTriangles > (std::numeric_limits<std::uint32_t>::max)() / 6u) {
			return;
		}

		const bool isDynamic = (const_cast<RE::BSTriShape*>(shape)->IsDynamicTriShape() != nullptr);

		// Both BSTriShape and BSDynamicTriShape share the exact same BSGraphics::TriShape prefix
		// (vertexDesc, vertexBuffer, indexBuffer) for their static/base GPU allocations.
		// Note: BSDynamicTriShape FaceGen heads split morphed positions/normals into DynamicTriShapeDrawData
		// (VB1) so gpuShape->vertexBuffer (VB0) often omits VF_VERTEX or may even be null.
		const auto* gpuShape = static_cast<const RE::BSGraphics::TriShape*>(shape->rendererData);
		if (!gpuShape) {
			return;
		}
		const bool hasGpuIbBytes = (gpuShape->indexBuffer && gpuShape->indexBuffer->dataSize >= 6u);
		if (shape->numTriangles == 0u && !hasGpuIbBytes) {
			return;
		}
		if (!isDynamic && (!gpuShape->vertexBuffer || !gpuShape->vertexBuffer->buffer)) {
			return;
		}

		auto descCopy = gpuShape->vertexDesc;
		if (!isDynamic && !descCopy.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX) && descCopy.desc != shape->vertexDesc.desc) {
			return;
		}
		std::uint32_t stride = descCopy.GetSize();
		if (stride == 0u) {
			stride = shape->vertexDesc.GetSize();
		}
		if (!isDynamic && stride == 0u) {
			return;
		}

		const bool isSkinned =
			(shape->skinInstance.get() != nullptr) ||
			shape->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED) ||
			isDynamic;

		const auto pushIb = [&](const RE::BSGraphics::IndexBuffer* ib) {
			if (!ib || !ib->buffer || ib->pendingRequests.load_unchecked() != 0u) {
				return;
			}
			const std::uint32_t triByteSize = shape->numTriangles * 6u;
			// ib->dataSize is this mesh's exact sub-allocation byte size in the shared index buffer.
			// Comparing exact byte ranges covers all LODs/segments and both R16_UINT / R32_UINT IBs cleanly.
			const std::uint32_t byteSize = (ib->dataSize >= 6u) ? ib->dataSize : triByteSize;
			if (byteSize < 6u || (ib->dataOffset % 2u) != 0u) {
				return;
			}
			ActorThermalIbSpan span{};
			span.indexBuffer = reinterpret_cast<ID3D11Buffer*>(ib->buffer);
			span.vertexBuffer = (gpuShape->vertexBuffer && gpuShape->vertexBuffer->buffer)
				? reinterpret_cast<ID3D11Buffer*>(gpuShape->vertexBuffer->buffer)
				: nullptr;
			span.indexByteOffset = ib->dataOffset;
			span.indexByteSize = byteSize;
			span.indexCount = byteSize / 2u;
			span.vertexByteOffset = gpuShape->vertexBuffer ? gpuShape->vertexBuffer->dataOffset : 0u;
			span.vertexByteSize = gpuShape->vertexBuffer ? gpuShape->vertexBuffer->dataSize : 0u;
			span.vertexStride = stride;
			span.numVertices = shape->numVertices;
			span.isSkinned = isSkinned;
			span.isDynamic = isDynamic;
			outSpans.push_back(span);
		};

		pushIb(gpuShape->indexBuffer);
		if (const auto* customIb = shape->GetCustomIndexBuffer(); customIb && customIb != gpuShape->indexBuffer) {
			pushIb(customIb);
		}
	}

	void ExtractActorCommandBufferSpans(const RE::BSGeometry* geom, std::vector<ActorCommandBufferSpan>& outSpans) noexcept
	{
		if (!geom) {
			return;
		}
		const RE::NiProperty* rawProp = geom->properties[1].get();
		if (!rawProp) {
			return;
		}
		static const auto lightingVt = RE::BSLightingShaderProperty::VTABLE[0].address();
		if (*reinterpret_cast<const std::uintptr_t*>(rawProp) != lightingVt) {
			return;
		}
		const auto* lightProp = static_cast<const RE::BSLightingShaderProperty*>(rawProp);
		auto walkPassList = [&](const RE::BSRenderPass* head) noexcept {
			unsigned guard = 0;
			for (const RE::BSRenderPass* p = head; p && ++guard <= 16u; p = p->propertyNext) {
				if (p->geometry != geom || !p->commandBuffer) {
					continue;
				}
				const auto* cmd = reinterpret_cast<const std::byte*>(p->commandBuffer);
				std::uint32_t cb0 = 0;
				std::uint32_t cb1 = 0;
				std::uint8_t n5 = 0;
				std::uint8_t n6 = 0;
				std::memcpy(&cb0, cmd + 0x00, sizeof(cb0));
				std::memcpy(&n5, cmd + 0x05, sizeof(n5));
				std::memcpy(&n6, cmd + 0x06, sizeof(n6));
				std::memcpy(&cb1, cmd + 0x08, sizeof(cb1));
				if (cb0 > 65536u || cb1 > 65536u) {
					continue;
				}
				const auto begin = reinterpret_cast<std::uintptr_t>(cmd);
				const auto end = begin + 0x88ull + cb0 + cb1 + 24ull * n5 + 16ull * n6 + 0x100ull;
				outSpans.push_back({ begin, end });
			}
		};
		walkPassList(lightProp->renderPassList.passList);
		walkPassList(lightProp->forwardPassList.passList);
	}

	void SampleExteriorSunAndWeatherLwir(
		bool& outIsExterior,
		std::array<float, 4>& outSunDirWeight,
		float& outAtmExtinction) noexcept
	{
		outIsExterior = false;
		outSunDirWeight = { 0.0f, 0.0f, 1.0f, 0.0f };
		outAtmExtinction = 1.0f;

		if (const auto* player = RE::PlayerCharacter::GetSingleton()) {
			if (const auto* cell = player->parentCell) {
				outIsExterior = cell->IsExterior();
			}
		}
		if (!outIsExterior) {
			return;
		}

		// 1. Exterior solar direction & daytime thermal loading weight [0.0.09]
		outSunDirWeight = { 0.35f, -0.45f, 0.82f, 0.06f };
		if (const auto addr = FTS_RELADDR(kPtr_DrawWorldShadowNode); addr != 0) {
			auto* scene = *reinterpret_cast<RE::ShadowSceneNode* const*>(addr);
			auto* bsSun = scene ? scene->sunLight : nullptr;
			auto* niLight = bsSun ? bsSun->GetSourceLight() : nullptr;
			if (niLight) {
				const auto* dirLight = static_cast<const RE::NiDirectionalLight*>(niLight);
				const auto& dir = dirLight->direction;
				const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
				const float lum = (niLight->diff.r * 0.299f + niLight->diff.g * 0.587f + niLight->diff.b * 0.114f) * niLight->dimmer;
				if (len > 0.01f && std::isfinite(len + lum)) {
					const float sx = -dir.x / len;
					const float sy = -dir.y / len;
					const float sz = -dir.z / len;
					const float dayWeight = std::clamp(sz * 1.5f, 0.0f, 1.0f) * std::clamp(lum, 0.0f, 1.0f) * 0.09f;
					outSunDirWeight = { sx, sy, sz, dayWeight };
				}
			}
		}

		// 2. Rain / snow / dense fog LWIR water-vapor atmospheric extinction [1.0.4.5]
		float precipWeight = 0.0f;
		float fogWeight = 0.0f;
		if (const auto* sky = RE::Sky::GetSingleton()) {
			if (std::isfinite(sky->lastExtWetness)) {
				precipWeight = std::clamp(sky->lastExtWetness, 0.0f, 1.0f);
			}
			const auto weatherRainFactor = [](const RE::TESWeather* w) noexcept -> float {
				if (!w) return 0.0f;
				const auto flags = static_cast<std::uint8_t>(
					w->weatherData[std::to_underlying(RE::TESWeather::WeatherData::kFlags)]);
				if (flags & static_cast<std::uint8_t>(RE::TESWeather::WeatherDataFlags::kRainy)) return 1.0f;
				if (flags & static_cast<std::uint8_t>(RE::TESWeather::WeatherDataFlags::kSnow)) return 0.75f;
				return 0.0f;
			};
			const float pct = std::isfinite(sky->currentWeatherPct) ? std::clamp(sky->currentWeatherPct, 0.0f, 1.0f) : 1.0f;
			const float blendedPrecip =
				weatherRainFactor(sky->lastWeather) * (1.0f - pct) + weatherRainFactor(sky->currentWeather) * pct;
			precipWeight = std::max(precipWeight, blendedPrecip);

			const float fogFar = sky->fogDistances[std::to_underlying(RE::Sky::FogDistance::kFar)];
			if (std::isfinite(fogFar) && fogFar > 100.0f) {
				fogWeight = std::clamp((45000.0f - fogFar) / 38000.0f, 0.0f, 1.0f);
			}
		}
		outAtmExtinction = Foundation::Thermal::ComputeLwirWaterVaporExtinction(true, precipWeight, fogWeight);
	}

	void QueryWorldDepthAndJitterUV(
		float viewportWidth,
		float viewportHeight,
		float& outJitterU,
		float& outJitterV,
		float& outProjA,
		float& outProjB) noexcept
	{
		outJitterU = 0.0f;
		outJitterV = 0.0f;
		outProjA = 1.0005f;
		outProjB = -14.0f;

		if (const auto* worldCam = RE::Main::WorldRootCamera()) {
			const auto& [fLeft, fRight, fTop, fBottom, n, f, fOrtho] = worldCam->viewFrustum;
			(void)fLeft; (void)fRight; (void)fTop; (void)fBottom; (void)fOrtho;
			if (std::isfinite(n) && std::isfinite(f) && n > 0.01f && f > n + 1.0f) {
				const float invSpan = 1.0f / (f - n);
				outProjA = f * invSpan;
				outProjB = -(n * f) * invSpan;
			}
		}

		if (viewportWidth > 16.0f && viewportHeight > 16.0f) {
			if (const auto* gfxState = RE::BSGraphics::State::GetSingleton()) {
				const float ox = gfxState->offsetX;
				const float oy = gfxState->offsetY;
				if (std::isfinite(ox) && std::isfinite(oy) && std::abs(ox) <= 4.0f && std::abs(oy) <= 4.0f) {
					outJitterU = ox / viewportWidth;
					outJitterV = oy / viewportHeight;
				}
			}
		}
	}

	Foundation::Fo4Mat3 ToFo4Mat3(const RE::NiMatrix3& mat) noexcept
	{
		return { {
			{ mat.entry[0][0], mat.entry[0][1], mat.entry[0][2] },
			{ mat.entry[1][0], mat.entry[1][1], mat.entry[1][2] },
			{ mat.entry[2][0], mat.entry[2][1], mat.entry[2][2] }
		} };
	}

	RE::NiMatrix3 ToNiMatrix3(const Foundation::Fo4Mat3& mat) noexcept
	{
		return RE::NiMatrix3(
			mat.row[0].x, mat.row[0].y, mat.row[0].z, 0.0f,
			mat.row[1].x, mat.row[1].y, mat.row[1].z, 0.0f,
			mat.row[2].x, mat.row[2].y, mat.row[2].z, 0.0f);
	}

	Foundation::Fo4Transform ToFo4Transform(const RE::NiTransform& tf) noexcept
	{
		return {
			ToFo4Mat3(tf.rotate),
			{ tf.translate.x, tf.translate.y, tf.translate.z },
			tf.scale
		};
	}

	RE::NiPoint3 TransformLocalToWorld(const RE::NiTransform& worldTf, const RE::NiPoint3& localPt) noexcept
	{
		const auto p = Foundation::TransformLocalPointToWorldFO4(
			ToFo4Transform(worldTf),
			{ localPt.x, localPt.y, localPt.z });
		return { p.x, p.y, p.z };
	}

	RE::NiPoint3 TransformWorldToLocal(const RE::NiTransform& worldTf, const RE::NiPoint3& worldPt) noexcept
	{
		const auto p = Foundation::TransformWorldPointToLocalFO4(
			ToFo4Transform(worldTf),
			{ worldPt.x, worldPt.y, worldPt.z });
		return { p.x, p.y, p.z };
	}

	RE::NiTransform ComposeNiTransformsFO4(const RE::NiTransform& parentWorld, const RE::NiTransform& childLocal) noexcept
	{
		const auto composed = Foundation::ComposeTransformsFO4(
			ToFo4Transform(parentWorld),
			ToFo4Transform(childLocal));
		return RE::NiTransform(
			ToNiMatrix3(composed.rotate),
			RE::NiPoint3{ composed.translate.x, composed.translate.y, composed.translate.z },
			composed.scale);
	}

	RE::NiMatrix3 ComposeNiRotateEulerFO4(const RE::NiMatrix3& baseLocalRot, float pitchDeg, float yawDeg, float rollDeg) noexcept
	{
		const auto delta = Foundation::MakeEulerXYZRowMatrix(pitchDeg, yawDeg, rollDeg);
		const auto composed = Foundation::MultiplyMat3FO4(delta, ToFo4Mat3(baseLocalRot));
		return ToNiMatrix3(composed);
	}

	const RE::NiCamera* GetFirstPersonRenderCamera() noexcept
	{
		if (const auto addr = FTS_RELADDR(kDrawWorld1stPersonCamera); addr != 0) {
			return *reinterpret_cast<const RE::NiCamera* const*>(addr);
		}
		return nullptr;
	}

	void GetTriShapeWorldBound(const RE::BSTriShape* shape, RE::NiPoint3& outWorldCenter, float& outWorldRadius) noexcept
	{
		if (!shape) {
			outWorldCenter = {};
			outWorldRadius = 0.0f;
			return;
		}
		if (shape->modelBound.fRadius > 0.01f) {
			outWorldCenter = TransformLocalToWorld(shape->world, shape->modelBound.center);
			const float scale = shape->world.scale > 0.01f ? shape->world.scale : 1.0f;
			outWorldRadius = shape->modelBound.fRadius * scale;
			return;
		}
		outWorldCenter = shape->worldBound.center;
		outWorldRadius = shape->worldBound.fRadius;
	}

	void CloseScopeMenuIfOpen(bool rescueStaleScopedAds)
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui || !ui->GetMenuOpen("ScopeMenu"sv)) {
			return;
		}
		if (auto* msgQueue = RE::UIMessageQueue::GetSingleton()) {
			msgQueue->AddMessage("ScopeMenu"sv, RE::UI_MESSAGE_TYPE::kHide);
		}
		// Only exit stale vanilla scoped-ADS once on initial bind transition (e.g. creating a patch live while
		// inside vanilla ScopeMenu), never every frame in a loop if a third-party HUD mod keeps ScopeMenu open.
		if (rescueStaleScopedAds) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				if (player->gunState == RE::GUN_STATE::kSighted || player->gunState == RE::GUN_STATE::kFireSighted) {
					player->SetInIronSightsImpl(false);
				}
			}
		}
	}

	void GetFirstPersonCameraBasis(
		const RE::NiAVObject* fpCameraNode,
		Foundation::Vec3& outPos,
		Foundation::Vec3& outRight,
		Foundation::Vec3& outForward,
		Foundation::Vec3& outUp) noexcept
	{
		auto* worldCam = RE::Main::WorldRootCamera();
		if (fpCameraNode) {
			outPos = {
				fpCameraNode->world.translate.x,
				fpCameraNode->world.translate.y,
				fpCameraNode->world.translate.z
			};
		} else if (worldCam) {
			outPos = {
				worldCam->world.translate.x,
				worldCam->world.translate.y,
				worldCam->world.translate.z
			};
		} else {
			outPos = { 0.0f, 0.0f, 0.0f };
		}

		const RE::NiCamera* rotCam = worldCam ? worldCam : GetFirstPersonRenderCamera();
		if (rotCam) {
			// Verified Creation Engine NiCamera world.rotate layout: Row 0 = Forward, Row 1 = Up, Row 2 = Right
			const auto& r = rotCam->world.rotate;
			outForward = Foundation::Normalize({ r.entry[0][0], r.entry[0][1], r.entry[0][2] });
			outUp      = Foundation::Normalize({ r.entry[1][0], r.entry[1][1], r.entry[1][2] });
			outRight   = Foundation::Normalize({ r.entry[2][0], r.entry[2][1], r.entry[2][2] });
		} else if (fpCameraNode) {
			// Fallback 1st-person NIF bone rows: Row 0 = Right (+X), Row 1 = Forward (+Y), Row 2 = Up (+Z)
			const auto& r = fpCameraNode->world.rotate;
			outRight   = Foundation::Normalize({ r.entry[0][0], r.entry[0][1], r.entry[0][2] });
			outForward = Foundation::Normalize({ r.entry[1][0], r.entry[1][1], r.entry[1][2] });
			outUp      = Foundation::Normalize({ r.entry[2][0], r.entry[2][1], r.entry[2][2] });
		} else {
			outRight   = { 1.0f, 0.0f, 0.0f };
			outForward = { 0.0f, 1.0f, 0.0f };
			outUp      = { 0.0f, 0.0f, 1.0f };
		}
	}

	LiveCameraFovState QueryLiveCameraFovState(
		const RE::PlayerCamera* playerCamera,
		float fallbackAspectRatio) noexcept
	{
		LiveCameraFovState state{};
		state.liveAspectRatio = Foundation::SanitizeAspectRatio(fallbackAspectRatio);

		// 1. Live World camera frustum & AdjustedWorldFOV (symmetric half-extents cancel TAA/DLSS/FSR projection jitter)
		bool gotWorldFromFrustum = false;
		if (const auto* worldCam = RE::Main::WorldRootCamera()) {
			const auto& fr = worldCam->viewFrustum;
			const float halfW = 0.5f * (fr.right - fr.left);
			const float halfH = 0.5f * (fr.top - fr.bottom);
			if (!fr.ortho &&
				std::isfinite(halfW) && halfW > 0.05f && halfW < 12.0f &&
				std::isfinite(halfH) && halfH > 0.03f && halfH < 12.0f) {
				state.tanHalfWorldH = halfW;
				state.worldFovDegrees = Foundation::DegreesFromHalfFovTangent(halfW);
				state.liveAspectRatio = Foundation::SanitizeAspectRatio(halfW / halfH, state.liveAspectRatio);
				gotWorldFromFrustum = true;
			}
		}

		if (!gotWorldFromFrustum) {
			float worldDeg = Foundation::kReferenceFovDegrees;
			if (const auto addr = FTS_RELADDR(kAdjustedWorldFOV); addr != 0) {
				const float val = *reinterpret_cast<const float*>(addr);
				if (std::isfinite(val) && val >= 10.0f && val <= 165.0f) {
					worldDeg = val;
				}
			} else if (playerCamera) {
				worldDeg = Foundation::SanitizeFovDegrees(playerCamera->worldFOV + playerCamera->fovAdjustCurrent);
			}
			state.worldFovDegrees = Foundation::SanitizeFovDegrees(worldDeg);
			state.tanHalfWorldH = Foundation::HalfFovTangentFromDegrees(state.worldFovDegrees);
		}

		// 2. Live First-Person weapon camera FOV (DrawWorld::fAdjustedFirstPersonFOV; never add world fovAdjustCurrent blindly)
		float fppDeg = playerCamera
			? Foundation::SanitizeFovDegrees(playerCamera->firstPersonFOV)
			: Foundation::kReferenceFovDegrees;
		if (const auto addr = FTS_RELADDR(kAdjustedFirstPersonFOV); addr != 0) {
			const float val = *reinterpret_cast<const float*>(addr);
			if (std::isfinite(val) && val >= 10.0f && val <= 165.0f) {
				fppDeg = val;
			}
		}
		state.firstPersonFovDegrees = Foundation::SanitizeFovDegrees(fppDeg);
		state.tanHalfFppH = Foundation::HalfFovTangentFromDegrees(state.firstPersonFovDegrees);
		return state;
	}
}
