#include "core/Obb.h"

namespace sp::core
{
    XMFLOAT3 Obb::ToLocal(const XMFLOAT3& worldPoint) const noexcept
    {
        const XMVECTOR p = XMLoadFloat3(&worldPoint);
        const XMVECTOR c = XMLoadFloat3(&center);
        const XMVECTOR q = XMQuaternionNormalize(XMLoadFloat4(&rotation));
        const XMVECTOR qInv = XMQuaternionInverse(q);
        const XMVECTOR local = XMVector3Rotate(XMVectorSubtract(p, c), qInv);
        XMFLOAT3 out{};
        XMStoreFloat3(&out, local);
        return out;
    }

    XMFLOAT3 Obb::ToLocalDirection(const XMFLOAT3& worldDir) const noexcept
    {
        const XMVECTOR d = XMLoadFloat3(&worldDir);
        const XMVECTOR q = XMQuaternionNormalize(XMLoadFloat4(&rotation));
        const XMVECTOR qInv = XMQuaternionInverse(q);
        const XMVECTOR local = XMVector3Rotate(d, qInv);
        XMFLOAT3 out{};
        XMStoreFloat3(&out, local);
        return out;
    }
}  // namespace sp::core
