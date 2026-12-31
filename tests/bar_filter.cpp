// Draws a synthetic story scene through the real hooks and reads it back.
// Run beside loader_fixture.cpp built as MyMerryMaybe_WIN_Master.dll. Needs a GPU.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#define private public
#include "../src/mod.cpp"
#undef private

using namespace mmmfix;

#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

constexpr UINT W = 1920, H = 1080;
ID3D11Device* device = nullptr;
ID3D11DeviceContext* immediate = nullptr;

ID3D11ShaderResourceView* Texture(UINT width, UINT height, UINT color) {
    std::vector<UINT> pixels(static_cast<size_t>(width) * height, color);
    D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA data{pixels.data(), width * 4, 0};
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
    CHECK(SUCCEEDED(device->CreateShaderResourceView(texture, nullptr, &view)));
    texture->Release();
    return view;
}

int main() {
    g_logging.store(false);
    g_nativeWindows = std::getenv("TEST_NATIVE_PATH") != nullptr;
    g_aspectMode.store(1);
    CHECK(LoadLibraryW(L"MyMerryMaybe_WIN_Master.dll"));
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &device, nullptr, &immediate)));
    auto* renderer = new OverlayRenderer;
    renderer->device_ = device; device->AddRef();
    renderer->context_ = immediate; immediate->AddRef();
    CHECK(renderer->CreatePermanentResources());
    CHECK(g_barMaskPixelShader.load());

    static const char source[] =
        "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };"
        "V VS(float2 p : POSITION) { V o; o.p = float4(p, 0, 1); o.uv = p * 0.5 + 0.5; return o; }"
        "Texture2D t : register(t0); SamplerState s : register(s0);"
        "float4 PS(V i) : SV_Target { return t.Sample(s, i.uv); }";
    ID3DBlob *vsBlob = nullptr, *psBlob = nullptr;
    CHECK(renderer->CompileShader(source, "VS", "vs_4_0", &vsBlob));
    CHECK(renderer->CompileShader(source, "PS", "ps_4_0", &psBlob));
    ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11InputLayout* layout = nullptr;
    CHECK(SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)));
    CHECK(SUCCEEDED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)));
    D3D11_INPUT_ELEMENT_DESC element{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    CHECK(SUCCEEDED(device->CreateInputLayout(&element, 1, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &layout)));

    // Quad 0 covers the target; quad 1 is a sprite from inside the left bar
    // (x=96) to inside the picture (x=960); quad 2 is the 4:3 picture.
    const float vertices[][2] = {{-1,1},{1,1},{-1,-1},{1,-1},  {-0.9f,0.5f},{0,0.5f},{-0.9f,-0.5f},{0,-0.5f},
                                 {-0.75f,1},{0.75f,1},{-0.75f,-1},{0.75f,-1}};
    const UINT16 indices[] = {0,1,2, 2,1,3};
    D3D11_BUFFER_DESC vbDesc{sizeof(vertices), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_BUFFER_DESC ibDesc{sizeof(indices), D3D11_USAGE_DEFAULT, D3D11_BIND_INDEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA vbData{vertices, 0, 0}, ibData{indices, 0, 0};
    ID3D11Buffer *vb = nullptr, *ib = nullptr;
    CHECK(SUCCEEDED(device->CreateBuffer(&vbDesc, &vbData, &vb)));
    CHECK(SUCCEEDED(device->CreateBuffer(&ibDesc, &ibData, &ib)));

    D3D11_TEXTURE2D_DESC desc{W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *target = nullptr, *readback = nullptr;
    ID3D11RenderTargetView* targetView = nullptr;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)));
    CHECK(SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &targetView)));
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)));

    ID3D11ShaderResourceView* picture = Texture(64, 64, 0xff406080);  // r=80 g=60 b=40 (hex)
    ID3D11ShaderResourceView* sprite = Texture(4096, 192, 0xff0000ff); // opaque red
    ID3D11ShaderResourceView* faintSprite = Texture(4096, 192, 0x800000ff);
    ID3D11ShaderResourceView* filter = Texture(W, H, 0x80ffffff);      // half white
    ID3D11ShaderResourceView* blueFilter = Texture(W, H, 0x80ff0000);

    ID3D11DeviceContext* deferred = nullptr;
    CHECK(SUCCEEDED(device->CreateDeferredContext(0, &deferred)));
    HookContext(deferred);

    using Pixel = std::array<int, 3>;
    auto frame = [&](ID3D11ShaderResourceView* spriteView, ID3D11ShaderResourceView* before,
                     ID3D11ShaderResourceView* afterSprites, bool presentMidway = false) {
        g_storyPillarboxActive.store(true);
        const float black[4]{0, 0, 0, 1};
        const D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
        const UINT stride = 8, offset = 0;
        deferred->ClearRenderTargetView(targetView, black);
        deferred->OMSetRenderTargets(1, &targetView, nullptr);
        deferred->RSSetViewports(1, &viewport);
        deferred->RSSetState(renderer->rasterizerState_);
        deferred->OMSetBlendState(renderer->blendState_, nullptr, 0xffffffff);
        deferred->OMSetDepthStencilState(renderer->depthState_, 0);
        deferred->IASetInputLayout(layout);
        deferred->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        deferred->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
        deferred->VSSetShader(vs, nullptr, 0);
        deferred->PSSetShader(ps, nullptr, 0);
        deferred->PSSetSamplers(0, 1, &renderer->sampler_);
        // The background uses the port's non-indexed path.
        deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        deferred->PSSetShaderResources(0, 1, &picture);
        deferred->Draw(4, 8);
        deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (before) { deferred->PSSetShaderResources(0, 1, &before); deferred->DrawIndexed(6, 0, 0); }
        if (spriteView) { deferred->PSSetShaderResources(0, 1, &spriteView); deferred->DrawIndexed(6, 0, 4); }
        if (presentMidway) EndImmediateBarCoverage();
        if (afterSprites) { deferred->PSSetShaderResources(0, 1, &afterSprites); deferred->DrawIndexed(6, 0, 0); }
        ID3D11CommandList* list = nullptr;
        CHECK(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)));
        immediate->ExecuteCommandList(list, FALSE);
        list->Release();
        immediate->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        CHECK(SUCCEEDED(immediate->Map(readback, 0, D3D11_MAP_READ, 0, &mapped)));
        auto at = [&](UINT x, UINT y) {
            const auto* p = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch + x * 4;
            return Pixel{p[0], p[1], p[2]};
        };
        // Empty bar, sprite in bar, sprite in picture, picture, other bar.
        std::array<Pixel, 5> result{at(40, 540), at(160, 540), at(600, 540), at(1400, 540), at(1850, 540)};
        immediate->Unmap(readback, 0);
        for (auto& p : result) std::printf("[%d,%d,%d] ", p[0], p[1], p[2]);
        std::puts("");
        return result;
    };
    const Pixel black{0, 0, 0};
    auto close = [](const Pixel& a, const Pixel& b) {
        for (int i = 0; i < 3; ++i) if (std::abs(a[i] - b[i]) > 2) return false;
        return true;
    };

    auto r = frame(sprite, filter, filter);
    CHECK(r[0] == black && r[4] == black);           // bars stay black
    CHECK(close(r[1], {255, 128, 128}));              // sprite over the bar is tinted
    CHECK(close(r[1], r[2]));                         // with no seam at the picture edge
    CHECK(r[3][0] > 200);                             // the picture keeps both filters

    r = frame(sprite, nullptr, blueFilter, true);     // another colour; Present mid-recording
    CHECK(r[0] == black && r[4] == black && close(r[1], {127, 0, 128}) && close(r[1], r[2]));

    r = frame(faintSprite, nullptr, filter);          // a fading sprite is not darkened
    CHECK(r[0] == black && close(r[1], {192, 128, 128}));

    r = frame(nullptr, nullptr, filter);              // last frame's sprite is forgotten
    CHECK(r[0] == black && r[1] == black && r[4] == black);

    r = frame(sprite, nullptr, nullptr);              // no filter: scene is unchanged
    CHECK(close(r[0], black) && close(r[1], {255, 0, 0}) && close(r[3], {0x80, 0x60, 0x40}));

    // Flashback: a specially shaded background, sprite, untextured full-screen
    // tint, then a vignette drawn with the message panel's ordinary shaders.
    {
        static const char effectSource[] =
            "struct I { float3 p : POSITION; float4 c : COLOR; float2 uv : TEXCOORD0; };"
            "struct O { float4 p : SV_Position; float4 c : COLOR0; float2 uv : TEXCOORD0; };"
            "O PlainVS(I i) { O o; o.p = float4(i.p, 1); o.c = i.c; o.uv = i.uv; return o; }"
            "O SepiaVS(I i) { O o; o.p = float4(i.p, 1); o.c = i.c.bgra * 0.5 + i.c * 0.5; o.uv = i.uv; return o; }"
            "struct F { float4 p : SV_Position; float4 c : COLOR0; };"
            "F FillVS(float3 p : POSITION, float4 c : COLOR) { F o; o.p = float4(p, 1); o.c = c; return o; }"
            "Texture2D t : register(t0); SamplerState s : register(s0);"
            "float4 PlainPS(O i) : SV_Target { return t.Sample(s, i.uv) * i.c; }"
            "float4 FillPS(F i) : SV_Target { return i.c; }";
        auto vertexShader = [&](const char* entry, ID3DBlob** blob) {
            ID3D11VertexShader* shader = nullptr;
            CHECK(renderer->CompileShader(effectSource, entry, "vs_4_0", blob));
            CHECK(SUCCEEDED(device->CreateVertexShader((*blob)->GetBufferPointer(), (*blob)->GetBufferSize(), nullptr, &shader)));
            return shader;
        };
        auto pixelShader = [&](const char* entry) {
            ID3DBlob* blob = nullptr; ID3D11PixelShader* shader = nullptr;
            CHECK(renderer->CompileShader(effectSource, entry, "ps_4_0", &blob));
            CHECK(SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader)));
            return shader;
        };
        ID3DBlob *plainBlob = nullptr, *sepiaBlob = nullptr, *fillBlob = nullptr;
        auto *plainVs = vertexShader("PlainVS", &plainBlob), *sepiaVs = vertexShader("SepiaVS", &sepiaBlob),
             *fillVs = vertexShader("FillVS", &fillBlob);
        auto *plainPs = pixelShader("PlainPS"), *fillPs = pixelShader("FillPS");
        D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        ID3D11InputLayout *plainLayout = nullptr, *fillLayout = nullptr;
        CHECK(SUCCEEDED(device->CreateInputLayout(elements, 3, plainBlob->GetBufferPointer(), plainBlob->GetBufferSize(), &plainLayout)));
        CHECK(SUCCEEDED(device->CreateInputLayout(elements, 2, fillBlob->GetBufferPointer(), fillBlob->GetBufferSize(), &fillLayout)));
        // Textured quad (16:9 crop of a 4:3 image), then the tint at byte 256.
        float data[128]{};
        const float corners[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
        for (int i = 0; i < 4; ++i) {
            const float x = corners[i][0], y = corners[i][1];
            const float quad[9]{x, y, 0, 1, 1, 1, 1, x * 0.5f + 0.5f, 0.5f - y * 0.375f};
            const float tint[7]{x, y, 0, 0, 1, 0, 0.5f};
            std::memcpy(data + i * 9, quad, sizeof(quad));
            std::memcpy(data + 64 + i * 7, tint, sizeof(tint));
        }
        // The mod only records large streaming buffers, like the engine's.
        D3D11_BUFFER_DESC dynamicDesc{131072, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        ID3D11Buffer* effectVb = nullptr;
        CHECK(SUCCEEDED(device->CreateBuffer(&dynamicDesc, nullptr, &effectVb)));
        // Vignette: left/right 1/8 of the picture half white, clear elsewhere.
        auto image = [&](bool vignette) {
            std::vector<UINT> pixels(1920 * 1440, 0xde406080); // alpha 222, as in real backgrounds
            if (vignette) for (UINT i = 0; i < pixels.size(); ++i)
                pixels[i] = i % 1920 < 240 || i % 1920 >= 1680 ? 0x80ffffff : 0x00ffffff;
            D3D11_TEXTURE2D_DESC d{1920, 1440, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            D3D11_SUBRESOURCE_DATA init{pixels.data(), 1920 * 4, 0};
            ID3D11Texture2D* texture = nullptr; ID3D11ShaderResourceView* view = nullptr;
            CHECK(SUCCEEDED(device->CreateTexture2D(&d, &init, &texture)));
            TagStoryTexture(texture, d, pixels.data(), 1920 * 4, "test");
            CHECK(StoryTextureKind(texture) == (vignette ? kStoryTextureOverlay : kStoryTextureOther));
            CHECK(SUCCEEDED(device->CreateShaderResourceView(texture, nullptr, &view)));
            texture->Release();
            return view;
        };
        auto *background = image(false), *vignette = image(true);
        ID3D11ShaderResourceView* panel = Texture(4096, 464, 0x00000000);

        auto flashback = [&](ID3D11ShaderResourceView* last) {
            const float black4[4]{0, 0, 0, 1};
            const D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
            D3D11_MAPPED_SUBRESOURCE mapped{};
            CHECK(SUCCEEDED(deferred->Map(effectVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
            std::memcpy(mapped.pData, data, sizeof(data));
            deferred->Unmap(effectVb, 0);
            deferred->ClearRenderTargetView(targetView, black4);
            deferred->OMSetRenderTargets(1, &targetView, nullptr);
            deferred->RSSetViewports(1, &viewport);
            deferred->RSSetState(renderer->rasterizerState_);
            deferred->OMSetBlendState(renderer->blendState_, nullptr, 0xffffffff);
            deferred->OMSetDepthStencilState(renderer->depthState_, 0);
            deferred->PSSetSamplers(0, 1, &renderer->sampler_);
            auto quad = [&](ID3D11VertexShader* v, ID3D11PixelShader* p, ID3D11InputLayout* l, UINT stride, UINT offset) {
                deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                deferred->IASetInputLayout(l);
                deferred->IASetVertexBuffers(0, 1, &effectVb, &stride, &offset);
                deferred->VSSetShader(v, nullptr, 0);
                deferred->PSSetShader(p, nullptr, 0);
                deferred->Draw(4, 0);
            };
            deferred->PSSetShaderResources(0, 1, &background);
            quad(sepiaVs, plainPs, plainLayout, 36, 0);
            const UINT stride = 8, offset = 0;
            deferred->PSSetShaderResources(0, 1, &sprite);
            deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            deferred->IASetInputLayout(layout);
            deferred->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            deferred->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
            deferred->VSSetShader(vs, nullptr, 0);
            deferred->PSSetShader(ps, nullptr, 0);
            deferred->DrawIndexed(6, 0, 4);
            quad(fillVs, fillPs, fillLayout, 28, 256);   // stale sprite texture stays bound
            deferred->PSSetShaderResources(0, 1, &last);
            quad(plainVs, plainPs, plainLayout, 36, 0);
            deferred->PSSetShaderResources(0, 1, &panel);
            quad(plainVs, plainPs, plainLayout, 36, 0);
            ID3D11CommandList* list = nullptr;
            CHECK(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)));
            immediate->ExecuteCommandList(list, FALSE);
            list->Release();
            // What HookPresent resets on Wine.
            g_backgroundCleared.store(false); g_lastBackgroundAdjusted.store(false);
            g_messageUiSeen.store(false); g_frameBackgroundVertexShader.store(nullptr);
            immediate->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE read{};
            CHECK(SUCCEEDED(immediate->Map(readback, 0, D3D11_MAP_READ, 0, &read)));
            auto at = [&](UINT x) {
                const auto* p = static_cast<const BYTE*>(read.pData) + 540 * read.RowPitch + x * 4;
                return Pixel{p[0], p[1], p[2]};
            };
            // Empty bar, sprite in bar, sprite under vignette, sprite in the
            // clear middle, picture middle, picture under vignette, other bar.
            std::array<Pixel, 7> out{at(40), at(160), at(300), at(700), at(1300), at(1600), at(1850)};
            immediate->Unmap(readback, 0);
            for (auto& p : out) std::printf("[%d,%d,%d] ", p[0], p[1], p[2]);
            std::puts("(flashback)");
            return out;
        };
        // A frame holding nothing but the fill, as while the next scene loads.
        // Whatever texture the last draw left bound must not change the result.
        ID3D11ShaderResourceView* font = Texture(4096, 7546, 0xffffffff);
        auto fillOnly = [&](ID3D11ShaderResourceView* stale) {
            const float black4[4]{0, 0, 0, 1};
            const D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
            const UINT stride = 28, offset = 256;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            CHECK(SUCCEEDED(deferred->Map(effectVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
            std::memcpy(mapped.pData, data, sizeof(data));
            deferred->Unmap(effectVb, 0);
            // The CPU copy of the vertices may still hold another frame.
            static const BYTE outdated[131072]{};
            SaveBufferSnapshot(effectVb, outdated, sizeof(outdated));
            deferred->ClearRenderTargetView(targetView, black4);
            deferred->OMSetRenderTargets(1, &targetView, nullptr);
            deferred->RSSetViewports(1, &viewport);
            deferred->RSSetState(renderer->rasterizerState_);
            deferred->OMSetBlendState(renderer->blendState_, nullptr, 0xffffffff);
            deferred->OMSetDepthStencilState(renderer->depthState_, 0);
            deferred->PSSetShaderResources(0, 1, &stale);
            deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            deferred->IASetInputLayout(fillLayout);
            deferred->IASetVertexBuffers(0, 1, &effectVb, &stride, &offset);
            deferred->VSSetShader(fillVs, nullptr, 0);
            deferred->PSSetShader(fillPs, nullptr, 0);
            deferred->Draw(4, 0);
            ID3D11CommandList* list = nullptr;
            CHECK(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)));
            immediate->ExecuteCommandList(list, FALSE);
            list->Release();
            g_backgroundCleared.store(false); g_lastBackgroundAdjusted.store(false);
            g_messageUiSeen.store(false); g_frameBackgroundVertexShader.store(nullptr);
            immediate->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE read{};
            CHECK(SUCCEEDED(immediate->Map(readback, 0, D3D11_MAP_READ, 0, &read)));
            const Pixel tint{0, 128, 0};
            bool good = true;
            for (UINT x : {40u, 236u, 244u, 600u, 960u, 1500u, 1676u, 1684u, 1880u}) {
                const auto* p = static_cast<const BYTE*>(read.pData) + 540 * read.RowPitch + x * 4;
                const Pixel got{p[0], p[1], p[2]};
                std::printf("[%d,%d,%d] ", p[0], p[1], p[2]);
                good = good && (x > 240 && x < 1680 ? close(got, tint) : got == black);
            }
            std::puts("(fill only)");
            immediate->Unmap(readback, 0);
            return good;
        };
        for (auto* stale : {background, panel, font, sprite, filter}) CHECK(fillOnly(stale));

        // Sun ray: a slanted strip starting over the left bar and a sprite
        // reaching into it. Positions follow the game's logged geometry, but the
        // strip is wider so that it can be sampled.
        ID3D11ShaderResourceView* rayTexture = Texture(512, 923, 0x80ffffff);
        auto rays = [&](float u0, float u1, bool mirrored) {
            const float m = mirrored ? -1.0f : 1.0f;
            const float strip[4][4] = {{-1.275f, 1.08f, u0, 0.00217f}, {-0.573f, -1.08f, u0, 0.99675f},
                                       {-1.075f, 1.08f, u1, 0.00217f}, {-0.373f, -1.08f, u1, 0.99675f}};
            float ray[36];
            for (int i = 0; i < 4; ++i) {
                const float v[9]{strip[i][0] * m, strip[i][1], 0, 1, 1, 1, 1, strip[i][2], strip[i][3]};
                std::memcpy(ray + i * 9, v, sizeof(v));
            }
            const float black4[4]{0, 0, 0, 1};
            const D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
            D3D11_MAPPED_SUBRESOURCE mapped{};
            CHECK(SUCCEEDED(deferred->Map(effectVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
            std::memcpy(mapped.pData, ray, sizeof(ray));
            deferred->Unmap(effectVb, 0);
            deferred->ClearRenderTargetView(targetView, black4);
            deferred->OMSetRenderTargets(1, &targetView, nullptr);
            deferred->RSSetViewports(1, &viewport);
            deferred->RSSetState(renderer->rasterizerState_);
            deferred->OMSetBlendState(renderer->blendState_, nullptr, 0xffffffff);
            deferred->OMSetDepthStencilState(renderer->depthState_, 0);
            deferred->PSSetSamplers(0, 1, &renderer->sampler_);
            UINT stride = 8, offset = 0;
            deferred->PSSetShaderResources(0, 1, &sprite);
            deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            deferred->IASetInputLayout(layout);
            deferred->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            deferred->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
            deferred->VSSetShader(vs, nullptr, 0);
            deferred->PSSetShader(ps, nullptr, 0);
            deferred->DrawIndexed(6, 0, 4);
            stride = 36;
            deferred->PSSetShaderResources(0, 1, &rayTexture);
            deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            deferred->IASetInputLayout(plainLayout);
            deferred->IASetVertexBuffers(0, 1, &effectVb, &stride, &offset);
            deferred->VSSetShader(plainVs, nullptr, 0);
            deferred->PSSetShader(plainPs, nullptr, 0);
            deferred->Draw(4, 0);
            ID3D11CommandList* list = nullptr;
            CHECK(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)));
            immediate->ExecuteCommandList(list, FALSE);
            list->Release();
            g_backgroundCleared.store(false); g_lastBackgroundAdjusted.store(false);
            g_messageUiSeen.store(false); g_frameBackgroundVertexShader.store(nullptr);
            immediate->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE read{};
            CHECK(SUCCEEDED(immediate->Map(readback, 0, D3D11_MAP_READ, 0, &read)));
            auto at = [&](UINT x, UINT y) {
                const auto* p = static_cast<const BYTE*>(read.pData) + y * read.RowPitch + (mirrored ? W - 1 - x : x) * 4;
                return Pixel{p[0], p[1], p[2]};
            };
            // The moved strip spans about x=36..228 at y=60, 139..331 at y=240,
            // 174..366 at y=300 (over the sprite) and 579..771 at y=1000, where
            // it would have been at 339..531.
            std::array<Pixel, 5> out{at(100, 60), at(200, 240), at(400, 1000), at(650, 1000), at(200, 300)};
            immediate->Unmap(readback, 0);
            for (auto& p : out) std::printf("[%d,%d,%d] ", p[0], p[1], p[2]);
            std::puts("(rays)");
            return out;
        };
        g_storyPillarboxActive.store(true);
        const Pixel lit{128, 128, 128};
        auto y = rays(0.51953f, 0.70703f, false);
        CHECK(y[0] == black && y[1] == black);        // nothing on the bar
        CHECK(y[2] == black && close(y[3], lit));     // moved by one bar width
        CHECK(close(y[4], {255, 128, 128}));          // and visible on a sprite over the bar
        y = rays(0.51953f, 0.70703f, true);           // from the right-hand corner
        CHECK(y[0] == black && y[1] == black && y[2] == black && close(y[3], lit));
        y = rays(0.1f, 0.3f, false);                  // another part of the texture is not moved
        CHECK(y[0] == black && close(y[2], lit) && y[3] == black);

        // Rain: one triangle list over the whole screen, behind or in front of
        // the sprite.
        ID3D11ShaderResourceView* rainTexture = Texture(512, 512, 0x80ffffff);
        auto rain = [&](bool behind) {
            float drops[54];
            const int order[6]{0, 1, 2, 2, 1, 3};
            for (int i = 0; i < 6; ++i) std::memcpy(drops + i * 9, data + order[i] * 9, 9 * sizeof(float));
            const float black4[4]{0, 0, 0, 1};
            const D3D11_VIEWPORT viewport{0, 0, W, H, 0, 1};
            D3D11_MAPPED_SUBRESOURCE mapped{};
            CHECK(SUCCEEDED(deferred->Map(effectVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)));
            std::memcpy(mapped.pData, drops, sizeof(drops));
            deferred->Unmap(effectVb, 0);
            deferred->ClearRenderTargetView(targetView, black4);
            deferred->OMSetRenderTargets(1, &targetView, nullptr);
            deferred->RSSetViewports(1, &viewport);
            deferred->RSSetState(renderer->rasterizerState_);
            deferred->OMSetBlendState(renderer->blendState_, nullptr, 0xffffffff);
            deferred->OMSetDepthStencilState(renderer->depthState_, 0);
            deferred->PSSetSamplers(0, 1, &renderer->sampler_);
            deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            for (bool drawRain : {behind, !behind}) {
                const UINT stride = drawRain ? 36 : 8, offset = 0;
                deferred->PSSetShaderResources(0, 1, drawRain ? &rainTexture : &sprite);
                deferred->IASetInputLayout(drawRain ? plainLayout : layout);
                deferred->IASetVertexBuffers(0, 1, drawRain ? &effectVb : &vb, &stride, &offset);
                deferred->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
                deferred->VSSetShader(drawRain ? plainVs : vs, nullptr, 0);
                deferred->PSSetShader(drawRain ? plainPs : ps, nullptr, 0);
                if (drawRain) deferred->Draw(6, 0);
                else deferred->DrawIndexed(6, 0, 4);
            }
            ID3D11CommandList* list = nullptr;
            CHECK(SUCCEEDED(deferred->FinishCommandList(FALSE, &list)));
            immediate->ExecuteCommandList(list, FALSE);
            list->Release();
            g_backgroundCleared.store(false); g_lastBackgroundAdjusted.store(false);
            g_messageUiSeen.store(false); g_frameBackgroundVertexShader.store(nullptr);
            immediate->CopyResource(readback, target);
            D3D11_MAPPED_SUBRESOURCE read{};
            CHECK(SUCCEEDED(immediate->Map(readback, 0, D3D11_MAP_READ, 0, &read)));
            auto at = [&](UINT x) {
                const auto* p = static_cast<const BYTE*>(read.pData) + 540 * read.RowPitch + x * 4;
                return Pixel{p[0], p[1], p[2]};
            };
            // Empty bar, sprite over the bar, picture, other bar.
            std::array<Pixel, 4> out{at(40), at(160), at(1300), at(1850)};
            immediate->Unmap(readback, 0);
            for (auto& p : out) std::printf("[%d,%d,%d] ", p[0], p[1], p[2]);
            std::puts("(rain)");
            return out;
        };
        auto w = rain(true);
        CHECK(w[0] == black && w[3] == black && close(w[1], {255, 0, 0}) && close(w[2], lit));
        w = rain(false);
        CHECK(w[0] == black && w[3] == black && close(w[1], {255, 128, 128}) && close(w[2], lit));

        // First frame teaches the panel's shaders.
        flashback(vignette);
        auto f = flashback(vignette);
        CHECK(f[0] == black && f[6] == black);
        CHECK(close(f[3], {127, 128, 0}));           // tint only
        CHECK(close(f[2], {192, 192, 128}));          // tint and vignette
        CHECK(close(f[1], f[2]));                     // no seam where the sprite leaves the picture
        CHECK(f[5][2] > f[4][2] + 60);                // vignette fits the 4:3 picture
        f = flashback(background);                    // opaque second image, as in a crossfade
        CHECK(f[0] == black && f[6] == black && f[4][0] > 110 && f[4][2] > 45 && close(f[1], {127, 128, 0}));
    }

    g_aspectMode.store(0);                            // 16:9 mode keeps the full-width filter
    r = frame(sprite, nullptr, filter);
    CHECK(close(r[0], {128, 128, 128}));
    std::puts("Filters stay off the bars; sprites over the bars keep their tint");
    std::fflush(stdout);
    ExitProcess(0);
}
