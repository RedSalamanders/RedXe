struct TraceInput
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 params : TEXCOORD0;
};

float4 PixelMain(TraceInput input) : SV_Target
{
    const uint mode = uint(input.params.y + 0.5f);
    float coverage  = 1.0f;
    if (mode == 1U)
    {
        const float dist = abs(input.params.x);
        const float aa   = clamp(fwidth(input.params.x) * 1.15f, 0.08f, 0.95f);
        coverage         = 1.0f - smoothstep(1.0f - aa, 1.0f + aa * 0.25f, dist);
    }
    else if (mode == 0U)
    {
        const float ramp = saturate(input.params.x);
        coverage         = ramp * ramp * 0.85f + ramp * 0.15f;
    }

    const float alpha = saturate(input.color.a * coverage);
    if (alpha <= 0.001f)
    {
        discard;
    }
    return float4(input.color.rgb, alpha);
}
