// -----------------------------------------------------------------------------------------
// QSVEnc/NVEnc by rigaya
// -----------------------------------------------------------------------------------------
// The MIT License
//
// Copyright (c) 2024 rigaya
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
//
// -------------------------------------------------------------------------------------------

#include <memory>
#include "rgy_osdep.h"
#include "NVEncNVSDKNGX.h"
#include "nvVideoEffects.h"

namespace {
struct NVEncVFXVSR {
    NvCVImage src;
    NvCVImage dst;
    std::unique_ptr<std::remove_pointer_t<NvVFX_Handle>, decltype(&NvVFX_DestroyEffect)> effect{nullptr, NvVFX_DestroyEffect};
    CUstream stream = nullptr;
    NVEncNVSDKNGXParamVSR settings{};
    bool loaded = false;
};
}

RGY_ERR __stdcall NVEncNVSDKNGXCreate(NVEncNVSDKNGXHandle *handle, const NVEncNVSDKNGXFeature feature) {
    if (!handle) {
        return RGY_ERR_NULL_PTR;
    }
    *handle = nullptr;
    if (feature != NVSDK_NVX_VSR) {
        return RGY_ERR_UNSUPPORTED;
    }
    auto vsr = std::make_unique<NVEncVFXVSR>();
    NvVFX_Handle effect = nullptr;
    const auto err = err_to_rgy(NvVFX_CreateEffect("VideoSuperRes", &effect));
    if (err != RGY_ERR_NONE) {
        return err;
    }
    vsr->effect.reset(effect);
    *handle = vsr.release();
    return RGY_ERR_NONE;
}

RGY_ERR __stdcall NVEncNVSDKNGXInit(NVEncNVSDKNGXHandle handle, int, void *, void *stream) {
    if (!handle) {
        return RGY_ERR_NULL_PTR;
    }
    static_cast<NVEncVFXVSR *>(handle)->stream = static_cast<CUstream>(stream);
    return RGY_ERR_NONE;
}

void __stdcall NVEncNVSDKNGXDelete(NVEncNVSDKNGXHandle handle) {
    delete static_cast<NVEncVFXVSR *>(handle);
}

RGY_ERR __stdcall NVEncNVSDKNGXProcFrame(NVEncNVSDKNGXHandle handle,
    const NVEncNVSDKNGXRect *rectDst, const NVEncNVSDKNGXRect *rectSrc,
    const NVEncNVSDKNGXParam *param, const void *srcDevPtr, int srcPitch,
    void *dstDevPtr, int dstPitch, int srcBytesPerPix, int dstBytesPerPix) {
    if (!handle || !rectSrc || !rectDst || !param || !srcDevPtr || !dstDevPtr) {
        return RGY_ERR_NULL_PTR;
    }
    // VFX 1.3 の VideoSuperRes は GPU 上の RGBA8 をそのまま使用できる。
    if (srcBytesPerPix != 4 || dstBytesPerPix != 4
        || rectSrc->left != 0 || rectSrc->top != 0 || rectDst->left != 0 || rectDst->top != 0) {
        return RGY_ERR_UNSUPPORTED;
    }
    if (rectSrc->right <= 0 || rectSrc->bottom <= 0 || rectDst->right <= 0 || rectDst->bottom <= 0
        || srcPitch / srcBytesPerPix < rectSrc->right || dstPitch / dstBytesPerPix < rectDst->right) {
        return RGY_ERR_INVALID_PARAM;
    }

    auto& vsr = *static_cast<NVEncVFXVSR *>(handle);
    const auto& settings = *reinterpret_cast<const NVEncNVSDKNGXParamVSR *>(param);
    const auto effect = vsr.effect.get();
    const bool reload = !vsr.loaded
        || vsr.src.width != (unsigned)rectSrc->right || vsr.src.height != (unsigned)rectSrc->bottom
        || vsr.dst.width != (unsigned)rectDst->right || vsr.dst.height != (unsigned)rectDst->bottom
        || vsr.settings.quality != settings.quality || vsr.settings.modelStrength != settings.modelStrength;
    if (reload) {
        vsr.loaded = false;
    }

    NvCV_Status status = NvVFX_SetCudaStream(effect, NVVFX_CUDA_STREAM, vsr.stream);
    if (status == NVCV_SUCCESS) {
        status = NvCVImage_Init(&vsr.src, rectSrc->right, rectSrc->bottom, srcPitch, const_cast<void *>(srcDevPtr),
            NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU);
    }
    if (status == NVCV_SUCCESS) {
        status = NvCVImage_Init(&vsr.dst, rectDst->right, rectDst->bottom, dstPitch, dstDevPtr,
            NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetImage(effect, NVVFX_INPUT_IMAGE, &vsr.src);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetImage(effect, NVVFX_OUTPUT_IMAGE, &vsr.dst);
    }
    if (status != NVCV_SUCCESS) {
        vsr.loaded = false;
        return err_to_rgy(status);
    }

    if (reload) {
        status = NvVFX_SetU32(effect, "QualityLevel", settings.quality);
        if (status == NVCV_SUCCESS) {
            status = NvVFX_SetF32(effect, NVVFX_STRENGTH, settings.modelStrength);
        }
        if (status == NVCV_SUCCESS) {
            status = NvVFX_Load(effect);
        }
        if (status != NVCV_SUCCESS) {
            return err_to_rgy(status);
        }
        vsr.settings = settings;
        vsr.loaded = true;
    }
    return err_to_rgy(NvVFX_Run(effect, 0));
}
