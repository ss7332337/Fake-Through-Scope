#ifndef FTS_SCOPE_COMMON_HLSLI
#define FTS_SCOPE_COMMON_HLSLI

// Flag bit definitions (must match FTS::Rendering::ScopeShaderFlags in ScopeShaderTypes.h)
static const uint FTS_FLAG_ENABLE_MERGE          = 1u << 0;
static const uint FTS_FLAG_IS_CIRCLE             = 1u << 1;
static const uint FTS_FLAG_ENABLE_NV             = 1u << 2;
static const uint FTS_FLAG_SCALE_RETICLE_ZOOM    = 1u << 3;
static const uint FTS_FLAG_CHROMATIC_ABERRATION  = 1u << 4;
static const uint FTS_FLAG_USE_LOCAL_UV_MASK     = 1u << 5;
static const uint FTS_FLAG_ENABLE_ZMOVE          = 1u << 6;
static const uint FTS_FLAG_HDR_LINEAR_OUTPUT     = 1u << 7;
static const uint FTS_FLAG_RETICLE_IS_SRGB       = 1u << 8;
static const uint FTS_FLAG_ENABLE_THERMAL        = 1u << 9;
static const uint FTS_FLAG_THERMAL_WORLD_DEPTH   = 1u << 10;
static const uint FTS_FLAG_THERMAL_HAS_ACTORS    = 1u << 11;
static const uint FTS_FLAG_THERMAL_NUC_ACTIVE    = 1u << 12;
static const uint FTS_FLAG_THERMAL_NUC_FROZEN    = 1u << 13;
static const uint FTS_FLAG_THERMAL_CAN_GATHER    = 1u << 14;

cbuffer ScopeFrameCB : register(b5)
{
	// 0x00
	float2 g_ScreenSize;
	float2 g_InvScreenSize;
	// 0x10
	float2 g_RegionOriginUV;
	float2 g_RegionInvExtentUV;
	// 0x20
	float2 g_ScopeCenterUV;
	float2 g_ReticleOffsetUV;
	// 0x30
	float  g_Zoom;
	float  g_ReticleScale;
	float  g_CamDepth;
	float  g_AspectRatio;
	// 0x40
	float  g_ParallaxRadius;
	float  g_ParallaxSoftness;
	float  g_ParallaxStrength;
	float  g_ParallaxMaxTravel;
	// 0x50
	float2 g_EyeOffsetUV;
	float  g_ChromaticStrength;
	float  g_DistortionStrength;
	// 0x60
	float  g_NvIntensity;
	float  g_VignetteStrength;
	float  g_LensRadiusUV;
	float  g_ZMoveFactor;
	// 0x70
	uint   g_Flags;
	uint   g_Mode;
	float2 g_ScopeOffsetUV;
	// 0x80
	float4 g_ScopeRectUV;
	// 0x90.0xCF
	row_major float4x4 g_BuiltinWorldViewProj;
	// 0xD0
	float4 g_RimColor;
	// 0xE0
	float  g_TransitionAlpha;
	float  g_AuthoredZoom;
	float  g_ThermalColdPivot;
	float  g_ThermalOutlineStrength;
	// 0xF0
	float4 g_ThermalViewport;
	// 0x100
	float4 g_ThermalDepthParams;
	// 0x110
	float2 g_ThermalJitterUV;
	float  g_ThermalTime;
	float  g_ThermalDrift;
	// 0x120
	float4 g_ThermalSunDirWeight;
	// 0x130
	float  g_ThermalContrast;
	float  g_ThermalNoise;
	float  g_ThermalHalo;
	float  g_ThermalSharpness;
	// 0x140
	uint   g_ThermalPalette;
	uint   g_ThermalSensorGrid;
	float  g_ThermalNucProgress;
	float  g_ThermalAtmExtinction;
	float4 g_TemporalRegion; // xy: offset in scene copy, z: side in pixels, w: history weight
	int4   g_TemporalHistory; // xy: current to previous pixel offset, z: previous side, w: 0 resolved, 1 external, 2 pre-upscale
	int4   g_Reconstruction; // xy: capture offset, z: phase, w: valid phases. Mode 2: Q16 jitter xy, grid scale, 0
};

SamplerState g_SamLinearClamp : register(s0);
SamplerState g_SamReticle     : register(s1);

Texture2D<float4> g_SceneCopyTex           : register(t4);
Texture2D<float4> g_ReticleTex             : register(t5);
Texture2D<float>  g_ThermalActorDepthTex   : register(t6);
Texture2D<uint2>  g_ThermalActorStencilTex : register(t7);
Texture2D<float>  g_ThermalWorldDepthTex   : register(t8);

float2 AspectCorrectDelta(float2 deltaUV)
{
	return float2(deltaUV.x * g_AspectRatio, deltaUV.y);
}

float2 MapScreenToRegionUV(float2 screenUV)
{
	return saturate((screenUV - g_RegionOriginUV) * g_RegionInvExtentUV);
}

Texture2D<float4> g_HistoryTex : register(t9);

float3 SampleSceneColor(float2 screenUV)
{
	// Only sample the rectangle written this frame. Large/off-axis lenses keep the
	// original scene outside it, with a small feather instead of a hard seam.
	float2 local = (screenUV - g_RegionOriginUV) * g_ScreenSize - g_TemporalRegion.xy;
	float2 edge = min(local, g_TemporalRegion.z - local);
	float margin = min(edge.x, edge.y);
	float3 color = 0.0f;
	[branch] if (margin < 4.5f)
		color = g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(screenUV), 0).rgb;
	[branch] if (margin > 0.5f)
	{
		uint w, h;
		g_HistoryTex.GetDimensions(w, h);
		float scale = g_TemporalHistory.w == 2 ? g_Reconstruction.z : (g_Reconstruction.w > 0 ? 2.0f : 1.0f);
		float3 filtered = g_HistoryTex.SampleLevel(g_SamLinearClamp, local * scale / float2(w, h), 0).rgb;
		color = lerp(color, filtered, saturate((margin - 0.5f) * 0.25f));
	}
	return color;
}

float3 SampleMagnifiedScene(float2 screenUV)
{
	if (g_DistortionStrength != 0.0f)
	{
		float2 rel = AspectCorrectDelta(screenUV - g_ScopeCenterUV);
		float r2 = dot(rel, rel);
		float distort = 1.0f + g_DistortionStrength * r2;
		screenUV = g_ScopeCenterUV + (screenUV - g_ScopeCenterUV) * distort;
	}

	float safeZoom = max(g_Zoom, 0.1f);
	float2 zoomedScreenUV = g_ScopeCenterUV + (screenUV - g_ScopeCenterUV) / safeZoom;

	float3 sceneRgb;
	if ((g_Flags & FTS_FLAG_CHROMATIC_ABERRATION) != 0u && g_ChromaticStrength > 0.0f)
	{
		float2 radial = zoomedScreenUV - g_ScopeCenterUV;
		float2 caShift = radial * g_ChromaticStrength;
		float r = SampleSceneColor(zoomedScreenUV - caShift).r;
		float g = SampleSceneColor(zoomedScreenUV).g;
		float b = SampleSceneColor(zoomedScreenUV + caShift).b;
		sceneRgb = float3(r, g, b);
	}
	else
	{
		sceneRgb = SampleSceneColor(zoomedScreenUV);
	}

	return sceneRgb;
}

float ComputeEyeboxShadow(float2 screenUV)
{
	float2 pupilCenterUV = g_ScopeCenterUV + float2(g_EyeOffsetUV.x / max(g_AspectRatio, 0.01f), g_EyeOffsetUV.y);
	float2 delta = AspectCorrectDelta(screenUV - pupilCenterUV);
	float dist = length(delta) / max(g_LensRadiusUV, 1e-4f);

	float safeRadius = max(g_ParallaxRadius, 0.05f);
	float softness = max(g_ParallaxSoftness, 0.02f);
	float eyebox = 1.0f - smoothstep(safeRadius - softness, safeRadius + softness, dist * g_ParallaxStrength);

	// Subtle optical edge vignette relative to physical lens center
	float lensDist = length(AspectCorrectDelta(screenUV - g_ScopeCenterUV)) / max(g_LensRadiusUV, 1e-4f);
	float edgeVignette = 1.0f - g_VignetteStrength * smoothstep(0.65f, 1.02f, lensDist);

	return saturate(eyebox * edgeVignette);
}

float4 ApplyNightVision(float3 rgb, float2 screenUV)
{
	float lum = max(dot(max(rgb, 0.0f), float3(0.2126f, 0.7152f, 0.0722f)), 1e-4f);
	float compressed = lum / (lum + 0.35f);
	float3 phosphorTint = float3(0.08f, 1.0f, 0.18f);
	if ((g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) != 0u)
	{
		phosphorTint = pow(phosphorTint, 2.2f);
	}
	float3 phosphor = phosphorTint * compressed * g_NvIntensity;

	float scanline = frac(screenUV.y * max(g_ScreenSize.y, 240.0f) * 0.25f) < 0.5f ? 0.90f : 1.0f;
	float3 outRgb = phosphor * scanline;
	if ((g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) == 0u)
	{
		outRgb = saturate(outRgb);
	}
	return float4(max(outRgb, 0.0f), 1.0f);
}

// Fused LWIR thermal vision:
// - Dual-depth occlusion + 4x4 GatherRed subpixel contour AA
// - 8-bit private stencil decoding (BioPartTier, Mechanical, Barrel Heat, Cooling)
// - Depth-reconstructed 3D surface normals, sky cold band & rain/fog extinction
// - Microbolometer sensor grid, Germanium halo, drift/FPN/NETD, NUC & 5 palettes
float ThermalHash11(float p)
{
	p = frac(p * 0.1031f);
	p *= p + 33.33f;
	p *= p + p;
	return frac(p);
}

float ThermalHash21(float2 p)
{
	float3 p3 = frac(float3(p.xyx) * 0.1031f);
	p3 += dot(p3, p3.yzx + 33.33f);
	return frac((p3.x + p3.y) * p3.z);
}

float2 ComputeZoomedScreenUV(float2 screenUV)
{
	if (g_DistortionStrength != 0.0f)
	{
		float2 rel = AspectCorrectDelta(screenUV - g_ScopeCenterUV);
		float r2 = dot(rel, rel);
		float distort = 1.0f + g_DistortionStrength * r2;
		screenUV = g_ScopeCenterUV + (screenUV - g_ScopeCenterUV) * distort;
	}
	float safeZoom = max(g_Zoom, 0.1f);
	return saturate(g_ScopeCenterUV + (screenUV - g_ScopeCenterUV) / safeZoom);
}

float ThermalActorVisibleAt(int2 px, int2 extent)
{
	if (any(px < 0) || any(px >= extent)) return 0.0f;
	float actorZ = g_ThermalActorDepthTex.Load(int3(px, 0));
	float worldZ = g_ThermalWorldDepthTex.Load(int3(px, 0));
	float minWorldZ = g_ThermalDepthParams.z - 1e-4f;
	float depthEps = max(2.5e-5f * max(1.0f - worldZ, 0.002f), 2.5e-6f);
	return (worldZ >= minWorldZ && actorZ < 0.99995f && worldZ < 0.99995f && actorZ <= worldZ + depthEps) ? 1.0f : 0.0f;
}

float4 ThermalActorBlock(int2 top, int2 extent, float2 invExtent, bool useGather)
{
	float4 result = float4(0.0f, 0.0f, 0.0f, 0.0f);
	[branch] if (!useGather)
	{
		result = float4(
			ThermalActorVisibleAt(top, extent),
			ThermalActorVisibleAt(top + int2(1, 0), extent),
			ThermalActorVisibleAt(top + int2(0, 1), extent),
			ThermalActorVisibleAt(top + int2(1, 1), extent));
	}
	else
	{
		float2 uv = (float2(top) + 1.0f) * invExtent;
		float4 actorZ = g_ThermalActorDepthTex.GatherRed(g_SamLinearClamp, uv).wzxy;
		[branch] if (!all(actorZ >= 0.99995f))
		{
			float4 worldZ = g_ThermalWorldDepthTex.GatherRed(g_SamLinearClamp, uv).wzxy;
			float minWorldZ = g_ThermalDepthParams.z - 1e-4f;
			float4 depthEps = max(2.5e-5f * max(1.0f - worldZ, 0.002f), 2.5e-6f);
			result = float4(
				(worldZ.x >= minWorldZ && actorZ.x < 0.99995f && worldZ.x < 0.99995f && actorZ.x <= worldZ.x + depthEps.x) ? 1.0f : 0.0f,
				(worldZ.y >= minWorldZ && actorZ.y < 0.99995f && worldZ.y < 0.99995f && actorZ.y <= worldZ.y + depthEps.y) ? 1.0f : 0.0f,
				(worldZ.z >= minWorldZ && actorZ.z < 0.99995f && worldZ.z < 0.99995f && actorZ.z <= worldZ.z + depthEps.z) ? 1.0f : 0.0f,
				(worldZ.w >= minWorldZ && actorZ.w < 0.99995f && worldZ.w < 0.99995f && actorZ.w <= worldZ.w + depthEps.w) ? 1.0f : 0.0f);
		}
	}
	return result;
}

float Bilinear4(float4 v, float2 f)
{
	return lerp(lerp(v.x, v.y, f.x), lerp(v.z, v.w, f.x), f.y);
}

float EvaluateVisibleActorCoverage(float2 zoomedUV, int2 extent, float2 invExtent)
{
	float2 pos = g_ThermalViewport.xy + (zoomedUV + g_ThermalJitterUV) * g_ThermalViewport.zw - 0.5f;
	int2 cell = int2(floor(pos));
	bool useGather = ((g_Flags & FTS_FLAG_THERMAL_CAN_GATHER) != 0u) && all(cell >= 1) && all(cell + 2 < extent);

	float4 tl = ThermalActorBlock(cell - 1, extent, invExtent, useGather);
	float4 tr = ThermalActorBlock(cell + int2(1, -1), extent, invExtent, useGather);
	float4 bl = ThermalActorBlock(cell + int2(-1, 1), extent, invExtent, useGather);
	float4 br = ThermalActorBlock(cell + 1, extent, invExtent, useGather);
	float4 row0 = float4(tl.xy, tr.xy);
	float4 row1 = float4(tl.zw, tr.zw);
	float4 row2 = float4(bl.xy, br.xy);
	float4 row3 = float4(bl.zw, br.zw);
	float2 f = frac(pos);
	float pointCoverage = Bilinear4(float4(row1.yz, row2.yz), f);

	float4 columns = row0 + row1 + row2 + row3;
	float2 gradient = float2(columns.w - columns.x, dot(row3 - row0, 1.0f));
	float major = max(abs(gradient.x), abs(gradient.y));
	float coverage = pointCoverage;
	[branch] if (major > 0.0f)
	{
		float crossings = 0.0f;
		if (abs(gradient.y) >= abs(gradient.x))
		{
			crossings = dot(abs(row1 - row0) + abs(row2 - row1) + abs(row3 - row2), 1.0f);
		}
		else
		{
			crossings = dot(abs(row0.yzw - row0.xyz) + abs(row1.yzw - row1.xyz) +
			                abs(row2.yzw - row2.xyz) + abs(row3.yzw - row3.xyz), 1.0f);
		}
		if (crossings <= major)
		{
			float4 upper = columns - row3;
			float4 lower = columns - row0;
			float4 area = float4(dot(upper.xyz, 1.0f), dot(upper.yzw, 1.0f), dot(lower.xyz, 1.0f), dot(lower.yzw, 1.0f));
			float2 n = normalize(gradient);
			float dist = (Bilinear4(area, f) / 3.0f - 1.5f) * max(abs(n.x), abs(n.y));
			float2 srcPixel = g_ThermalViewport.zw / (max(g_ScreenSize, float2(64.0f, 64.0f)) * max(g_Zoom, 0.25f));
			float footprint = max(0.70f, dot(abs(n), srcPixel));
			coverage = saturate(0.5f + dist / footprint);
		}
	}
	return coverage;
}

uint SampleDominantActorStencil(float2 zoomedUV, int2 extent)
{
	float2 pos = g_ThermalViewport.xy + (zoomedUV + g_ThermalJitterUV) * g_ThermalViewport.zw - 0.5f;
	int2 c = clamp(int2(floor(pos)), int2(0, 0), extent - 1);
	int2 offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
	uint bestSt = 0u;
	float bestDepth = 2.0f;
	[unroll] for (int i = 0; i < 4; ++i)
	{
		int2 p = clamp(c + offsets[i], int2(0, 0), extent - 1);
		if (ThermalActorVisibleAt(p, extent) > 0.5f)
		{
			float az = g_ThermalActorDepthTex.Load(int3(p, 0));
			uint st = g_ThermalActorStencilTex.Load(int3(p, 0)).g;
			if (st > 0u && az < bestDepth)
			{
				bestDepth = az;
				bestSt = st;
			}
		}
	}
	return bestSt;
}

float ReconstructLinearDistance(float rawDepth)
{
	float zNdc = saturate((rawDepth - g_ThermalDepthParams.z) * g_ThermalDepthParams.w);
	float denom = max(g_ThermalDepthParams.x - zNdc, 1e-6f);
	float d = (g_ThermalDepthParams.y < -1e-4f)
		? (-g_ThermalDepthParams.y / denom)
		: (14.0f / max(1.0f - zNdc, 1e-5f));
	return clamp(d, 0.0f, 200000.0f);
}

float3 EvaluateThermalSample(
	float2 zoomedUV,
	bool hasWorldDepth,
	bool hasActors,
	int2 depthExtent,
	float2 invDepthExtent,
	out float outActorCoverage)
{
	outActorCoverage = 0.0f;
	const float3 kLuma = float3(0.2126f, 0.7152f, 0.0722f);
	float3 rgbC = g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(zoomedUV), 0.0f).rgb;
	float2 colorStep = g_InvScreenSize * 1.25f;
	float lumC = dot(max(rgbC, 0.0f), kLuma);
	float lumR = dot(max(g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(saturate(zoomedUV + float2(colorStep.x, 0.0f))), 0.0f).rgb, 0.0f), kLuma);
	float lumL = dot(max(g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(saturate(zoomedUV - float2(colorStep.x, 0.0f))), 0.0f).rgb, 0.0f), kLuma);
	float lumD = dot(max(g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(saturate(zoomedUV + float2(0.0f, colorStep.y))), 0.0f).rgb, 0.0f), kLuma);
	float lumU = dot(max(g_SceneCopyTex.SampleLevel(g_SamLinearClamp, MapScreenToRegionUV(saturate(zoomedUV - float2(0.0f, colorStep.y))), 0.0f).rgb, 0.0f), kLuma);
	float lumAvg = 0.25f * (lumR + lumL + lumD + lumU);
	float microInertia = clamp((lumC - lumAvg) * 0.36f, -0.035f, 0.035f);

	// Fallback when main world depth is unavailable (e.g. menu preview)
	if (!hasWorldDepth)
	{
		float edge = saturate((abs(lumC - lumR) + abs(lumC - lumD)) * 2.2f);
		float fallbackT = lerp(0.24f, 0.44f, saturate(sqrt(saturate(lumC)) * 0.9f)) + edge * 0.08f;
		return float3(fallbackT, edge, 0.0f);
	}

	int2 px = clamp(int2(floor(g_ThermalViewport.xy + (zoomedUV + g_ThermalJitterUV) * g_ThermalViewport.zw)), int2(0, 0), depthExtent - 1);
	float worldZ = g_ThermalWorldDepthTex.Load(int3(px, 0));

	float atmExt = clamp(g_ThermalAtmExtinction, 1.0f, 4.5f);
	float humidityVeil = saturate((atmExt - 1.0f) / 3.2f);

	// 1. Deep cosmic sky + horizon atmospheric water-vapor band (prevents daytime bright sky from glowing white-hot)
	if (worldZ >= 0.99995f)
	{
		float elev = saturate((0.55f - zoomedUV.y) * 2.0f);
		float horizon = pow(1.0f - elev, 2.4f);
		float clearSky = lerp(0.045f, 0.225f, horizon);
		float skyTemp = lerp(clearSky, 0.248f, humidityVeil * 0.78f);
		return float3(skyTemp, 0.0f, 0.0f);
	}

	// 2. First-person foreground weapon / front sight post occlusion (z < world vpMinDepth)
	if (worldZ < g_ThermalDepthParams.z - 1e-4f)
	{
		return float3(0.255f + microInertia * 0.6f, 0.0f, 0.0f);
	}

	// 3. Reconstruct 3D depth-gradient silhouette & view-space normal (works even in pitch-black night)
	int2 pxR = clamp(px + int2(1, 0), int2(0, 0), depthExtent - 1);
	int2 pxL = clamp(px + int2(-1, 0), int2(0, 0), depthExtent - 1);
	int2 pxD = clamp(px + int2(0, 1), int2(0, 0), depthExtent - 1);
	int2 pxU = clamp(px + int2(0, -1), int2(0, 0), depthExtent - 1);

	float zR = g_ThermalWorldDepthTex.Load(int3(pxR, 0));
	float zL = g_ThermalWorldDepthTex.Load(int3(pxL, 0));
	float zD = g_ThermalWorldDepthTex.Load(int3(pxD, 0));
	float zU = g_ThermalWorldDepthTex.Load(int3(pxU, 0));

	float dC = ReconstructLinearDistance(worldZ);
	float dR = ReconstructLinearDistance(zR);
	float dL = ReconstructLinearDistance(zL);
	float dD = ReconstructLinearDistance(zD);
	float dU = ReconstructLinearDistance(zU);

	// Pick smaller side difference at silhouettes so object edges don't spike normals
	float dzdx = (abs(dR - dC) < abs(dC - dL)) ? (dR - dC) : (dC - dL);
	float dzdy = (abs(dD - dC) < abs(dC - dU)) ? (dD - dC) : (dC - dU);
	float pixelWorldSpan = max(dC * (1.25f / max(g_ThermalViewport.w, 64.0f)), 0.05f);
	float3 nView = normalize(float3(-dzdx, -dzdy, pixelWorldSpan));
	float ndotv = saturate(nView.z);
	float limbEmissivity = 1.0f - 0.36f * pow(1.0f - ndotv, 2.8f);

	float depthScale = max(1.0f - worldZ, 1e-4f);
	float geoEdge = saturate((abs(worldZ - zR) + abs(worldZ - zD)) / depthScale * 0.85f);

	float atmTransmit = exp(-dC * 0.000018f * atmExt);
	float humidPathFloor = lerp(0.255f, 0.268f, humidityVeil);

	// Daytime solar warming modulated by upward/facing depth normal
	float solarWarmth = g_ThermalSunDirWeight.w * saturate(0.55f - nView.y * 0.45f);
	float coldAmbient = 0.265f + solarWarmth + (limbEmissivity - 0.85f) * 0.11f + microInertia;

	// High-energy HDR fire / explosion / plasma emitters (only on true HDR float targets so LDR white walls never trigger)
	float emitEnergy = 0.0f;
	if ((g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) != 0u)
	{
		float peakHdr = max(rgbC.r, max(rgbC.g, rgbC.b));
		emitEnergy = saturate((peakHdr - 1.35f) * 0.55f);
	}

	float bgTemp = lerp(humidPathFloor, coldAmbient + emitEnergy * 1.45f, atmTransmit);
	float bgHotspot = saturate(emitEnergy * 1.35f);
	float bgCalibrated = (bgTemp < 0.12f)
		? saturate(bgTemp * 1.55f)
		: saturate(0.20f + (bgTemp - 0.22f) * 0.72f);

	if (!hasActors)
	{
		return float3(bgCalibrated, geoEdge, bgHotspot);
	}

	float cov = EvaluateVisibleActorCoverage(zoomedUV, depthExtent, invDepthExtent);
	outActorCoverage = cov;
	if (cov <= 0.001f)
	{
		return float3(bgCalibrated, geoEdge, bgHotspot);
	}

	uint st = SampleDominantActorStencil(zoomedUV, depthExtent);
	float actorTemp = bgTemp;
	float actorHotspot = bgHotspot;

	if (st >= 128u)
	{
		uint bioSlot = (st - 128u) >> 2u;
		uint bioTier = (st - 128u) & 3u;
		float bioHeat = (float(max(bioSlot, 1u)) / 31.0f) * 1.25f;
		float insulation = 0.84f;
		if (bioTier == 1u) insulation = 1.00f;      // BareSkin
		else if (bioTier == 2u) insulation = 1.06f; // EyeCore
		else if (bioTier == 3u) insulation = 0.60f; // HairOrHeadgear / outer armor plates

		float excessHeat = 0.70f * bioHeat * insulation * limbEmissivity;
		float rawBio = coldAmbient + excessHeat + microInertia * 0.95f + emitEnergy * 1.25f;
		float bioPathWeight = saturate(atmTransmit * (0.65f + 0.20f * humidityVeil) + (0.35f - 0.25f * humidityVeil));
		actorTemp = lerp(humidPathFloor, rawBio, bioPathWeight);
		actorHotspot = saturate((actorTemp - 0.82f) * 2.4f + emitEnergy * 1.2f);
	}
	else if (st >= 32u && st <= 95u)
	{
		float mechHeat = float(st - 32u) / 63.0f;
		float rawMech = 0.245f + 0.34f * mechHeat * limbEmissivity + microInertia + emitEnergy * 1.85f;
		actorTemp = lerp(humidPathFloor, rawMech, atmTransmit);
		actorHotspot = saturate(emitEnergy * 1.7f + (actorTemp - 0.78f) * 2.2f);
	}
	else if (st >= 5u && st <= 15u)
	{
		float weaponHeat = float(st - 4u) / 11.0f;
		float rawWeapon = coldAmbient + 0.020f + weaponHeat * 0.82f * limbEmissivity + emitEnergy * 1.55f;
		actorTemp = lerp(humidPathFloor, rawWeapon, atmTransmit);
		actorHotspot = saturate(emitEnergy * 1.4f + max(weaponHeat - 0.32f, 0.0f) * 1.35f);
	}
	else if (st == 4u)
	{
		// Cold held firearm silhouette in front of warm torso
		actorTemp = lerp(humidPathFloor, coldAmbient + 0.012f, atmTransmit);
		actorHotspot = bgHotspot;
	}
	else if (st == 2u)
	{
		actorTemp = lerp(humidPathFloor - 0.005f, coldAmbient - 0.015f, atmTransmit);
		actorHotspot = bgHotspot;
	}

	float finalTemp = lerp(bgTemp, actorTemp, cov);
	float calibratedTemp = (finalTemp < 0.12f)
		? saturate(finalTemp * 1.55f)
		: saturate(0.20f + (finalTemp - 0.22f) * 0.72f);
	float finalHot = lerp(bgHotspot, actorHotspot, cov);
	return float3(calibratedTemp, geoEdge, finalHot);
}

float3 MapThermalPalette(float t, float hotspot, uint palette)
{
	t = saturate(t);
	if (palette == 1u)
	{
		// Black-Hot
		float inv = pow(max(saturate(1.0f - t), 1e-5f), 0.92f);
		return float3(inv, inv, inv * 0.98f);
	}
	if (palette == 2u)
	{
		// Ironbow
		float3 c = lerp(float3(0.02f, 0.01f, 0.08f), float3(0.36f, 0.04f, 0.48f), saturate(t / 0.25f));
		c = lerp(c, float3(0.82f, 0.12f, 0.16f), saturate((t - 0.25f) / 0.25f));
		c = lerp(c, float3(0.98f, 0.52f, 0.04f), saturate((t - 0.50f) / 0.22f));
		c = lerp(c, float3(1.00f, 0.92f, 0.28f), saturate((t - 0.72f) / 0.18f));
		c = lerp(c, float3(1.00f, 1.00f, 1.00f), saturate((t - 0.90f) / 0.10f));
		return c;
	}
	if (palette == 3u)
	{
		// Green Phosphor
		float3 c = lerp(float3(0.01f, 0.03f, 0.015f), float3(0.08f, 0.42f, 0.14f), saturate(t / 0.40f));
		c = lerp(c, float3(0.28f, 0.88f, 0.34f), saturate((t - 0.40f) / 0.35f));
		c = lerp(c, float3(0.86f, 1.00f, 0.84f), saturate((t - 0.75f) / 0.25f));
		return c;
	}
	if (palette == 4u)
	{
		// Arctic / Predator
		float3 c = lerp(float3(0.02f, 0.04f, 0.18f), float3(0.04f, 0.45f, 0.78f), saturate(t / 0.30f));
		c = lerp(c, float3(0.10f, 0.86f, 0.62f), saturate((t - 0.30f) / 0.24f));
		c = lerp(c, float3(0.98f, 0.88f, 0.12f), saturate((t - 0.54f) / 0.20f));
		c = lerp(c, float3(1.00f, 0.22f, 0.05f), saturate((t - 0.74f) / 0.16f));
		c = lerp(c, float3(1.00f, 0.96f, 0.90f), saturate((t - 0.90f) / 0.10f));
		return c;
	}
	// White-Hot (0, military standard)
	float wh = pow(max(t, 1e-5f), 0.95f);
	return float3(wh, wh, wh * 0.99f);
}

float3 ApplyThermalVisionFTS(float2 screenUV)
{
	float aspect = max(g_AspectRatio, 0.25f);
	float2 nativeRes = max(g_ScreenSize, float2(64.0f, 64.0f));
	float2 gridRes = nativeRes;
	float apertureH = (g_Mode == 3u) ? max(g_ScopeRectUV.w, 0.12f) : max(2.0f * g_LensRadiusUV, 0.12f);
	if (g_ThermalSensorGrid == 1u)
	{
		float lines = 480.0f / apertureH;
		gridRes = float2(lines * aspect, lines); // 640x480 HD microbolometer across lens aperture
	}
	else if (g_ThermalSensorGrid == 2u)
	{
		float lines = 240.0f / apertureH;
		gridRes = float2(lines * aspect, lines); // 320x240 Tactical microbolometer across lens aperture
	}

	float2 sensorScreenUV = screenUV;
	if (g_ThermalSensorGrid != 0u)
	{
		float2 cellCoord = screenUV * gridRes;
		float2 cellIndex = floor(cellCoord);
		float2 cellFrac = frac(cellCoord);
		float fillSharp = lerp(1.2f, 4.5f, saturate(g_ThermalSharpness));
		float2 softFrac = saturate((cellFrac - 0.5f) * fillSharp + 0.5f);
		sensorScreenUV = saturate((cellIndex + softFrac) / gridRes);
	}

	float2 zoomedUV = ComputeZoomedScreenUV(sensorScreenUV);
	bool hasWorldDepth = (g_Flags & FTS_FLAG_THERMAL_WORLD_DEPTH) != 0u;
	bool hasActors = hasWorldDepth && ((g_Flags & FTS_FLAG_THERMAL_HAS_ACTORS) != 0u);

	uint dw = 1u, dh = 1u;
	if (hasWorldDepth)
	{
		g_ThermalWorldDepthTex.GetDimensions(dw, dh);
	}
	int2 depthExtent = int2(max(dw, 1u), max(dh, 1u));
	float2 invDepthExtent = 1.0f / float2(depthExtent);

	float centerCov = 0.0f;
	float3 centerSig = EvaluateThermalSample(zoomedUV, hasWorldDepth, hasActors, depthExtent, invDepthExtent, centerCov);

	float2 stepUV = 1.85f / (min(gridRes, nativeRes) * max(g_Zoom, 0.25f));
	float covR = 0.0f, covL = 0.0f, covD = 0.0f, covU = 0.0f;
	float3 tapR = EvaluateThermalSample(saturate(zoomedUV + float2(stepUV.x, 0.0f)), hasWorldDepth, hasActors, depthExtent, invDepthExtent, covR);
	float3 tapL = EvaluateThermalSample(saturate(zoomedUV - float2(stepUV.x, 0.0f)), hasWorldDepth, hasActors, depthExtent, invDepthExtent, covL);
	float3 tapD = EvaluateThermalSample(saturate(zoomedUV + float2(0.0f, stepUV.y)), hasWorldDepth, hasActors, depthExtent, invDepthExtent, covD);
	float3 tapU = EvaluateThermalSample(saturate(zoomedUV - float2(0.0f, stepUV.y)), hasWorldDepth, hasActors, depthExtent, invDepthExtent, covU);

	float tempSignal = centerSig.x;
	float edgeSignal = centerSig.y;
	float hotspotSignal = centerSig.z;

	float neighborHot = 0.25f * (
		max(tapR.z, saturate((tapR.x - 0.72f) * 2.5f)) +
		max(tapL.z, saturate((tapL.x - 0.72f) * 2.5f)) +
		max(tapD.z, saturate((tapD.x - 0.72f) * 2.5f)) +
		max(tapU.z, saturate((tapU.x - 0.72f) * 2.5f)));
	float neighborTemp = 0.25f * (tapR.x + tapL.x + tapD.x + tapU.x);
	float haloGlow = neighborHot * g_ThermalHalo * 0.32f;
	float microUnsharp = (tempSignal - neighborTemp) * (0.25f + 0.35f * saturate(g_ThermalSharpness));
	tempSignal = saturate(tempSignal + haloGlow + microUnsharp + edgeSignal * 0.055f);
	hotspotSignal = saturate(max(hotspotSignal, neighborHot * g_ThermalHalo * 0.85f));

	// Contrast stretch around cold ambient pivot with smooth highlight shoulder rolloff
	// (preserves skin vs clothing separation, 3D limb darkening, and sub-texel silhouette anti-aliasing)
	float pivot = clamp(g_ThermalColdPivot, 0.15f, 0.45f);
	float rawStretch = (tempSignal - pivot) * max(g_ThermalContrast, 0.25f) + pivot;
	if (rawStretch > 0.78f)
	{
		float over = rawStretch - 0.78f;
		rawStretch = 0.78f + 0.22f * (over / (over + 0.24f));
	}
	tempSignal = saturate(rawStretch);

	// Pre-NUC dark-current thermal drift: FPN readout stripes & housing corner glow
	float drift = saturate(g_ThermalDrift);
	float fpnDriftScale = 1.0f + drift * 0.95f;
	float2 lensRel = AspectCorrectDelta(screenUV - g_ScopeCenterUV) / max(g_LensRadiusUV, 1e-4f);
	float cornerWarmth = saturate(dot(lensRel, lensRel) * 0.55f - 0.18f) * drift * 0.055f;

	float2 sensorCell = floor(screenUV * gridRes);
	float rowFpn = (ThermalHash11(sensorCell.y + 13.7f) - 0.5f) * 0.55f * fpnDriftScale;
	float colFpn = (ThermalHash11(sensorCell.x + 197.3f) - 0.5f) * 0.42f * fpnDriftScale;
	float netd = (ThermalHash21(sensorCell + frac(g_ThermalTime * 0.37f) * 419.3f) - 0.5f);
	float noiseWeight = g_ThermalNoise * (1.0f - 0.65f * saturate((tempSignal - 0.75f) * 4.0f));
	tempSignal = saturate(tempSignal + cornerWarmth + (rowFpn + colFpn + netd) * noiseWeight);

	// Mechanical NUC calibration blackbody shutter blade
	if ((g_Flags & FTS_FLAG_THERMAL_NUC_ACTIVE) != 0u && g_ThermalNucProgress > 0.001f)
	{
		float shutterEnvelope = sin(saturate(g_ThermalNucProgress) * 3.14159265f);
		bool flagClosed = (g_Flags & FTS_FLAG_THERMAL_NUC_FROZEN) != 0u;
		float flagMask = flagClosed ? max(shutterEnvelope, 0.94f) : shutterEnvelope;
		tempSignal = lerp(tempSignal, 0.46f, saturate(flagMask * 0.92f));
		hotspotSignal *= (1.0f - saturate(flagMask));
	}

	float3 mapped = MapThermalPalette(tempSignal, hotspotSignal, g_ThermalPalette);

	// Optional inner contour outline on hot targets
	if (g_ThermalOutlineStrength > 0.001f && hasActors && centerCov > 0.05f)
	{
		float innerMin = min(min(covR, covL), min(covD, covU));
		float outline = saturate(1.25f * (centerCov - innerMin));
		float3 outlineRgb = (g_ThermalPalette == 1u) ? float3(0.08f, 0.08f, 0.10f) : float3(1.0f, 0.95f, 0.75f);
		mapped = lerp(mapped, outlineRgb, outline * saturate(g_ThermalOutlineStrength));
	}

	if ((g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) != 0u)
	{
		mapped = pow(max(mapped, 0.0f), 2.2f);
	}
	return max(mapped, 0.0f);
}

float4 CompositeReticle(float3 baseColor, float2 screenUV)
{
	// Apply reticle zeroing offset in isotropic, lens-radius-normalized space so horizontal/vertical offsets
	// stay 1:1 across 16:9 / 16:10 / 21:9 / 32:9 aspect ratios and across all firstPersonFOV settings.
	float lensScale = max(g_LensRadiusUV, 1e-4f) / 0.19f;
	float2 rel = AspectCorrectDelta(screenUV - g_ScopeCenterUV) - (g_ReticleOffsetUV * lensScale);

	float effScale = max(g_ReticleScale, 0.05f);
	if ((g_Flags & FTS_FLAG_SCALE_RETICLE_ZOOM) != 0u)
	{
		effScale *= max(g_AuthoredZoom, 1.0f) * 0.5f;
	}

	float2 retUV = (rel / (max(g_LensRadiusUV, 1e-4f) * 2.0f)) * (4.0f / effScale) + float2(0.5f, 0.5f);
	if (any(retUV < 0.0f) || any(retUV > 1.0f))
	{
		return float4(baseColor, 1.0f);
	}

	float4 retSample = g_ReticleTex.Sample(g_SamReticle, retUV);
	float3 retRgb = retSample.rgb;
	const bool linearOut = (g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) != 0u;
	const bool reticleSrgb = (g_Flags & FTS_FLAG_RETICLE_IS_SRGB) != 0u;
	if (linearOut && !reticleSrgb)
	{
		retRgb = pow(max(retRgb, 0.0f), 2.2f);
	}
	else if (!linearOut && reticleSrgb)
	{
		retRgb = pow(max(retRgb, 0.0f), 1.0f / 2.2f);
	}
	float3 outRgb = lerp(baseColor, retRgb, retSample.a);
	return float4(outRgb, 1.0f);
}

float4 Evaluate3DLensGlassPixel(float2 svPosXY, float fadeAlpha)
{
	float2 screenUV = svPosXY * g_InvScreenSize;
	float3 sceneColor;
	if ((g_Flags & FTS_FLAG_ENABLE_THERMAL) != 0u)
	{
		sceneColor = ApplyThermalVisionFTS(screenUV);
	}
	else
	{
		sceneColor = SampleMagnifiedScene(screenUV);
		if ((g_Flags & FTS_FLAG_ENABLE_NV) != 0u)
		{
			sceneColor = ApplyNightVision(sceneColor, screenUV).rgb;
		}
	}

	float4 withReticle = CompositeReticle(sceneColor, screenUV);
	float eyeboxMask = ComputeEyeboxShadow(screenUV);

	const float glassOpacity = (g_Mode != 0u) ? saturate(fadeAlpha * 2.8f) : fadeAlpha;
	const float opticalBrightness = (g_Mode != 0u) ? smoothstep(0.0f, 0.70f, fadeAlpha) : 1.0f;
	return float4(withReticle.rgb * (eyeboxMask * opticalBrightness), glassOpacity);
}

#endif
