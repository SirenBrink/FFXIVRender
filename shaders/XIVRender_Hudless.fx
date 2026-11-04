// REST runs this marker after scene effects and before the native HUD.
void MarkerVS(uint vertex : SV_VertexID, out float4 position : SV_Position)
{
    position = float4(vertex == 2 ? 3 : -1, vertex == 1 ? 3 : -1, 0, 1);
}

float4 MarkerPS() : SV_Target { return 0; }

technique XIVRender_Hudless <
    enabled = true;
    ui_label = "XIVRender HUD-less marker";
    ui_tooltip = "Place last in the REST UI group, after scene effects.";
>
{
    pass
    {
        VertexShader = MarkerVS;
        PixelShader = MarkerPS;
        ColorWriteMask = 0;
    }
}
