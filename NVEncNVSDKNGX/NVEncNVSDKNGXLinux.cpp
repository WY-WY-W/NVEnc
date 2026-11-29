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
struct NVEncVFXNGX {
    NVEncNVSDKNGXFeature feature;
    NvCVImage src;
    NvCVImage dst;
    std::unique_ptr<std::remove_pointer_t<NvVFX_Handle>, decltype(&NvVFX_DestroyEffect)> effect{nullptr, NvVFX_DestroyEffect};
    CUstream stream = nullptr;
    NVEncNVSDKNGXParamVSR vsr{};
    bool loaded = false;
};

NvCV_Status setTrueHDRParams(NvVFX_Handle effect, const NVEncNVSDKNGXParamTrueHDR& settings) {
    auto status = NvVFX_SetU32(effect, "Contrast", settings.contrast);
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetU32(effect, "Saturation", settings.saturation);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetU32(effect, "MiddleGray", settings.middleGray);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetU32(effect, "Luminance", settings.maxLuminance);
    }
    if (status == NVCV_SUCCESS) {
        // TrueHDRの既定値に合わせてデバンディングを有効にする。
        status = NvVFX_SetU32(effect, "DebandingOff", 0);
    }
    return status;
}
}

RGY_ERR __stdcall NVEncNVSDKNGXCreate(NVEncNVSDKNGXHandle *handle, const NVEncNVSDKNGXFeature feature) {
    if (!handle) {
        return RGY_ERR_NULL_PTR;
    }
    *handle = nullptr;
    if (feature != NVSDK_NVX_VSR && feature != NVSDK_NVX_TRUEHDR) {
        return RGY_ERR_UNSUPPORTED;
    }
    auto ngx = std::make_unique<NVEncVFXNGX>();
    ngx->feature = feature;
    const char *selector = feature == NVSDK_NVX_VSR ? "VideoSuperRes" : "TrueHDR";
    NvVFX_Handle effect = nullptr;
    const auto err = err_to_rgy(NvVFX_CreateEffect(selector, &effect));
    if (err != RGY_ERR_NONE) {
        return err;
    }
    ngx->effect.reset(effect);
    *handle = ngx.release();
    return RGY_ERR_NONE;
}

RGY_ERR __stdcall NVEncNVSDKNGXInit(NVEncNVSDKNGXHandle handle, int, void *, void *stream) {
    if (!handle) {
        return RGY_ERR_NULL_PTR;
    }
    static_cast<NVEncVFXNGX *>(handle)->stream = static_cast<CUstream>(stream);
    return RGY_ERR_NONE;
}

void __stdcall NVEncNVSDKNGXDelete(NVEncNVSDKNGXHandle handle) {
    delete static_cast<NVEncVFXNGX *>(handle);
}

RGY_ERR __stdcall NVEncNVSDKNGXProcFrame(NVEncNVSDKNGXHandle handle,
    const NVEncNVSDKNGXRect *rectDst, const NVEncNVSDKNGXRect *rectSrc,
    const NVEncNVSDKNGXParam *param, const void *srcDevPtr, int srcPitch,
    void *dstDevPtr, int dstPitch, int srcBytesPerPix, int dstBytesPerPix) {
    if (!handle || !rectSrc || !rectDst || !param || !srcDevPtr || !dstDevPtr) {
        return RGY_ERR_NULL_PTR;
    }
    // RGBA8 と RGB10A2 はどちらも 1 ピクセル 4 バイト。
    if (srcBytesPerPix != 4 || dstBytesPerPix != 4
        || rectSrc->left != 0 || rectSrc->top != 0 || rectDst->left != 0 || rectDst->top != 0) {
        return RGY_ERR_UNSUPPORTED;
    }
    if (rectSrc->right <= 0 || rectSrc->bottom <= 0 || rectDst->right <= 0 || rectDst->bottom <= 0
        || srcPitch / srcBytesPerPix < rectSrc->right || dstPitch / dstBytesPerPix < rectDst->right) {
        return RGY_ERR_INVALID_PARAM;
    }

    auto& ngx = *static_cast<NVEncVFXNGX *>(handle);
    const auto effect = ngx.effect.get();
    const bool trueHDR = ngx.feature == NVSDK_NVX_TRUEHDR;
    if (trueHDR && (rectSrc->right != rectDst->right || rectSrc->bottom != rectDst->bottom)) {
        return RGY_ERR_INVALID_PARAM;
    }
    const auto *vsr = trueHDR ? nullptr : reinterpret_cast<const NVEncNVSDKNGXParamVSR *>(param);
    const bool reload = !ngx.loaded
        || ngx.src.width != (unsigned)rectSrc->right || ngx.src.height != (unsigned)rectSrc->bottom
        || ngx.dst.width != (unsigned)rectDst->right || ngx.dst.height != (unsigned)rectDst->bottom
        || (vsr && (ngx.vsr.quality != vsr->quality || ngx.vsr.modelStrength != vsr->modelStrength));
    if (reload) {
        ngx.loaded = false;
    }

    NvCV_Status status = NvVFX_SetCudaStream(effect, NVVFX_CUDA_STREAM, ngx.stream);
    if (status == NVCV_SUCCESS) {
        status = NvCVImage_Init(&ngx.src, rectSrc->right, rectSrc->bottom, srcPitch, const_cast<void *>(srcDevPtr),
            NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU);
    }
    if (status == NVCV_SUCCESS) {
        // TrueHDR は出力画像の形式で RGB10A2 を指定する。
        status = NvCVImage_Init(&ngx.dst, rectDst->right, rectDst->bottom, dstPitch, dstDevPtr,
            trueHDR ? NVCV_RGB10A2 : NVCV_RGBA, trueHDR ? NVCV_P32 : NVCV_U8, NVCV_CHUNKY, NVCV_GPU);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetImage(effect, NVVFX_INPUT_IMAGE, &ngx.src);
    }
    if (status == NVCV_SUCCESS) {
        status = NvVFX_SetImage(effect, NVVFX_OUTPUT_IMAGE, &ngx.dst);
    }
    if (status == NVCV_SUCCESS && trueHDR) {
        status = setTrueHDRParams(effect, *reinterpret_cast<const NVEncNVSDKNGXParamTrueHDR *>(param));
    }
    if (status == NVCV_SUCCESS && reload && vsr) {
        status = NvVFX_SetU32(effect, "QualityLevel", vsr->quality);
        if (status == NVCV_SUCCESS) {
            status = NvVFX_SetF32(effect, NVVFX_STRENGTH, vsr->modelStrength);
        }
    }
    if (status == NVCV_SUCCESS && reload) {
        status = NvVFX_Load(effect);
    }
    if (status != NVCV_SUCCESS) {
        ngx.loaded = false;
        return err_to_rgy(status);
    }
    if (vsr) {
        ngx.vsr = *vsr;
    }
    ngx.loaded = true;
    // VSRは前後の色変換と同じCUDAストリームで非同期実行する。
    return err_to_rgy(NvVFX_Run(effect, trueHDR ? 0 : 1));
}
