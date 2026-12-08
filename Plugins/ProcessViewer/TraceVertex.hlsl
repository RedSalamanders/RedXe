cbuffer TraceConstants : register(b0)
{
    float4 targetSize;
};

struct TraceInput
{
    float2 pos : POSITION;
    float4 color : COLOR0;
    float2 params : TEXCOORD0;
};

struct TraceOutput
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 params : TEXCOORD0;
};

float4 ToClip(float2 pixel)
{
    return float4(pixel.x * (2.0f / max(targetSize.x, 1.0f)) - 1.0f,
                  1.0f - pixel.y * (2.0f / max(targetSize.y, 1.0f)), 0.0f, 1.0f);
}

TraceOutput VertexMain(TraceInput input)
{
    TraceOutput output;
    output.position = ToClip(input.pos);
    output.color    = input.color;
    output.params   = input.params;
    return output;
}
