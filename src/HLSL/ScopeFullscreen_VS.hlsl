// Bufferless fullscreen triangle Vertex Shader (Draw(3, 0))
void main(
	uint vertexId : SV_VertexID,
	out float4 posH : SV_POSITION,
	out float2 uv   : TEXCOORD0)
{
	uv = float2((vertexId << 1) & 2, vertexId & 2);
	posH = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
}
