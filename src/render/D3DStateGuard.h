#pragma once
// Saves and restores the D3D11 state changed by the Shadow Projector passes:
//   - 8 RTVs + DSV (the opaque pass uses MRT; restoring only slot 0 would
//     unbind slots 1..7);
//   - N viewports (up to 16);
//   - VS/PS/GS/HS/DS (the pass turns GS/HS/DS off before drawing);
//   - SRVs t0..t5, samplers s0/s1 and constant buffer b0 of the PS; CB b0 of the VS;
//   - vertex buffers 0 and 1.
//
// Usage: { D3DStateGuard guard(ctx); ...binds and Draw...; } The destructor restores
// everything, including on early return.

#include <d3d11.h>
#include <wrl/client.h>

namespace sp::render
{
    class D3DStateGuard
    {
    public:
        explicit D3DStateGuard(ID3D11DeviceContext* a_ctx) :
            ctx_(a_ctx)
        {
            if (!ctx_)
            {
                return;
            }
            ctx_->OMGetBlendState(blend_.GetAddressOf(), blendFactor_, &sampleMask_);
            ctx_->OMGetDepthStencilState(depthState_.GetAddressOf(), &stencilRef_);
            ctx_->RSGetState(raster_.GetAddressOf());
            ctx_->OMGetRenderTargets(kRtvCount, rtvs_[0].GetAddressOf(), dsv_.GetAddressOf());

            viewportCount_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            ctx_->RSGetViewports(&viewportCount_, viewports_);

            ctx_->PSGetShaderResources(0, kSrvCount, psSrvs_[0].GetAddressOf());
            ctx_->PSGetSamplers(0, kSamplerCount, psSamplers_[0].GetAddressOf());
            ctx_->PSGetConstantBuffers(0, 1, psCb_.GetAddressOf());
            ctx_->VSGetConstantBuffers(0, 1, vsCb_.GetAddressOf());

            ctx_->VSGetShader(vs_.GetAddressOf(), nullptr, nullptr);
            ctx_->PSGetShader(ps_.GetAddressOf(), nullptr, nullptr);
            ctx_->GSGetShader(gs_.GetAddressOf(), nullptr, nullptr);
            ctx_->HSGetShader(hs_.GetAddressOf(), nullptr, nullptr);
            ctx_->DSGetShader(ds_.GetAddressOf(), nullptr, nullptr);

            ctx_->IAGetInputLayout(layout_.GetAddressOf());
            ctx_->IAGetPrimitiveTopology(&topology_);
            ctx_->IAGetVertexBuffers(0, kVbCount, vb_[0].GetAddressOf(), vbStride_, vbOffset_);
            ctx_->IAGetIndexBuffer(ib_.GetAddressOf(), &ibFormat_, &ibOffset_);
        }

        ~D3DStateGuard()
        {
            if (!ctx_)
            {
                return;
            }
            // Nothing may be bound for reading and writing at the same time, not even briefly:
            // D3D would unbind one side. Release our targets, restore the SRVs and only then
            // restore the game's targets.
            ctx_->OMSetRenderTargets(0, nullptr, nullptr);
            ID3D11ShaderResourceView* srvs[kSrvCount];
            for (UINT i = 0; i < kSrvCount; ++i)
            {
                srvs[i] = psSrvs_[i].Get();
            }
            ctx_->PSSetShaderResources(0, kSrvCount, srvs);

            ID3D11RenderTargetView* rtvs[kRtvCount];
            for (UINT i = 0; i < kRtvCount; ++i)
            {
                rtvs[i] = rtvs_[i].Get();
            }
            ctx_->OMSetRenderTargets(kRtvCount, rtvs, dsv_.Get());

            ctx_->OMSetBlendState(blend_.Get(), blendFactor_, sampleMask_);
            ctx_->OMSetDepthStencilState(depthState_.Get(), stencilRef_);
            ctx_->RSSetState(raster_.Get());
            if (viewportCount_ > 0)
            {
                ctx_->RSSetViewports(viewportCount_, viewports_);
            }

            ID3D11SamplerState* samplers[kSamplerCount]{ psSamplers_[0].Get(), psSamplers_[1].Get() };
            ctx_->PSSetSamplers(0, kSamplerCount, samplers);
            ID3D11Buffer* psCb = psCb_.Get();
            ctx_->PSSetConstantBuffers(0, 1, &psCb);
            ID3D11Buffer* vsCb = vsCb_.Get();
            ctx_->VSSetConstantBuffers(0, 1, &vsCb);

            ctx_->VSSetShader(vs_.Get(), nullptr, 0);
            ctx_->PSSetShader(ps_.Get(), nullptr, 0);
            ctx_->GSSetShader(gs_.Get(), nullptr, 0);
            ctx_->HSSetShader(hs_.Get(), nullptr, 0);
            ctx_->DSSetShader(ds_.Get(), nullptr, 0);

            ctx_->IASetInputLayout(layout_.Get());
            ctx_->IASetPrimitiveTopology(topology_);
            ID3D11Buffer* vb[kVbCount]{ vb_[0].Get(), vb_[1].Get() };
            ctx_->IASetVertexBuffers(0, kVbCount, vb, vbStride_, vbOffset_);
            ctx_->IASetIndexBuffer(ib_.Get(), ibFormat_, ibOffset_);
        }

        D3DStateGuard(const D3DStateGuard&) = delete;
        D3DStateGuard& operator=(const D3DStateGuard&) = delete;

    private:
        static constexpr UINT kRtvCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;  // 8
        static constexpr UINT kSrvCount = 6;
        static constexpr UINT kSamplerCount = 2;
        static constexpr UINT kVbCount = 2;

        static_assert(sizeof(Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>) == sizeof(void*),
            "ComPtr precisa ter o layout de um ponteiro cru para os Get em array");

        ID3D11DeviceContext* ctx_ = nullptr;

        Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
        FLOAT blendFactor_[4]{};
        UINT sampleMask_ = 0xFFFFFFFF;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState_;
        UINT stencilRef_ = 0;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;

        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtvs_[kRtvCount];
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv_;

        UINT viewportCount_ = 0;
        D3D11_VIEWPORT viewports_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};

        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> psSrvs_[kSrvCount];
        Microsoft::WRL::ComPtr<ID3D11SamplerState> psSamplers_[kSamplerCount];
        Microsoft::WRL::ComPtr<ID3D11Buffer> psCb_;
        Microsoft::WRL::ComPtr<ID3D11Buffer> vsCb_;

        Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
        Microsoft::WRL::ComPtr<ID3D11GeometryShader> gs_;
        Microsoft::WRL::ComPtr<ID3D11HullShader> hs_;
        Microsoft::WRL::ComPtr<ID3D11DomainShader> ds_;

        Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
        D3D11_PRIMITIVE_TOPOLOGY topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        Microsoft::WRL::ComPtr<ID3D11Buffer> vb_[kVbCount];
        UINT vbStride_[kVbCount]{};
        UINT vbOffset_[kVbCount]{};
        Microsoft::WRL::ComPtr<ID3D11Buffer> ib_;
        DXGI_FORMAT ibFormat_ = DXGI_FORMAT_UNKNOWN;
        UINT ibOffset_ = 0;
    };
}  // namespace sp::render
