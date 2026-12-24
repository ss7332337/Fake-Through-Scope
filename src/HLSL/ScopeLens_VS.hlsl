#include "ScopeCommon.hlsli"

struct BuiltinVSInput
{
	float3 posL   : POSITION0;
	float2 uv     : TEXCOORD0;
	float3 normal : NORMAL0;
	float  partId : TEXCOORD1; // 0 = lens glass, 1 = 3D hollow eyepiece housing
};

struct BuiltinVSOutput
{
	float4 posH   : SV_POSITION;
	float4 uvPart : TEXCOORD0; // xy = [0.1] uv, z = partId, w = shadingdot
	float4 color  : COLOR1;
};

BuiltinVSOutput main(BuiltinVSInput input)
{
	BuiltinVSOutput output;
	output.posH = mul(float4(input.posL, 1.0f), g_BuiltinWorldViewProj);

	// Simple directional bevel shading for the 3D anodized eyepiece tube
	float3 lightDir = normalize(float3(-0.35f, -0.45f, 0.82f));
	float ndotl = saturate(dot(normalize(input.normal), lightDir)) * 0.65f + 0.35f;

	output.uvPart = float4(input.uv, input.partId, ndotl);
	output.color = float4(1.0f, 1.0f, 1.0f, 1.0f);
	return output;
}
