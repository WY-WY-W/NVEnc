// Linux VSR adapter for the existing NGX filter interface.
// SPDX-License-Identifier: MIT
#include "rgy_osdep.h"
#include "NVEncNVSDKNGX.h"

#if ENABLE_NVSDKNGX
#include <cuda.h>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include "rgy_util.h"
#include "rgy_filesystem.h"
#include "ngx/nvsdk_ngx_params.h"

#ifndef NVENC_VSR_MODEL_DIR
#define NVENC_VSR_MODEL_DIR ""
#endif

namespace {
// RTX Video VSR uses feature 16; feature 5 is the older NGX video upscaler.
constexpr auto VSR_FEATURE = static_cast<NVSDK_NGX_Feature>(16);
// NGX entry points are not thread-safe. Initialize each CUDA context once,
// and retain it until its last VSR filter has released its feature.
std::mutex ngxMutex;
struct Context {
    NVSDK_NGX_CUDADevice device{};
    unsigned users = 0;
};
std::map<CUcontext, Context> contexts;

RGY_ERR ngxError(NVSDK_NGX_Result status) {
    if (status == NVSDK_NGX_Result_Success) return RGY_ERR_NONE;
    const auto code = static_cast<unsigned>(status);
    return (code >= 0xbad00000u && code <= 0xbad00012u)
        ? static_cast<RGY_ERR>(RGY_ERR_NVSDK_NGX_Fail - (code & 0xff)) : RGY_ERR_UNKNOWN;
}

struct Image {
    CUarray array = nullptr;
    CUtexObject texture = 0;
    CUsurfObject surface = 0;
    int width = 0, height = 0;

    void clear() {
        if (texture) cuTexObjectDestroy(texture);
        if (surface) cuSurfObjectDestroy(surface);
        if (array) cuArrayDestroy(array);
        array = nullptr; texture = 0; surface = 0; width = height = 0;
    }
    RGY_ERR allocate(int w, int h, bool input) {
        clear();
        CUDA_ARRAY_DESCRIPTOR desc{};
        desc.Width = w; desc.Height = h;
        desc.Format = CU_AD_FORMAT_UNSIGNED_INT8; desc.NumChannels = 4;
        auto status = cuArrayCreate(&array, &desc);
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        CUDA_RESOURCE_DESC resource{};
        resource.resType = CU_RESOURCE_TYPE_ARRAY; resource.res.array.hArray = array;
        if (input) {
            CUDA_TEXTURE_DESC tex{};
            tex.addressMode[0] = tex.addressMode[1] = CU_TR_ADDRESS_MODE_CLAMP;
            tex.filterMode = CU_TR_FILTER_MODE_LINEAR; tex.flags = CU_TRSF_NORMALIZED_COORDINATES;
            status = cuTexObjectCreate(&texture, &resource, &tex, nullptr);
        } else {
            status = cuSurfObjectCreate(&surface, &resource);
        }
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        width = w; height = h;
        return RGY_ERR_NONE;
    }
};

struct VSR {
    void *library = nullptr;
    NVSDK_NGX_CUDADevice device{};
    CUstream stream = nullptr;
    bool initialized = false, loadAttempted = false;
    RGY_ERR loadStatus = RGY_ERR_NOT_INITIALIZED;
    NVSDK_NGX_Handle *feature = nullptr;
    NVSDK_NGX_Parameter *params = nullptr;
    Image src, dst;
    NVSDK_NGX_Result (*init)(unsigned long long, const wchar_t *, NVSDK_NGX_CUDADevice *, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo *) = nullptr;
    NVSDK_NGX_Result (*allocate)(NVSDK_NGX_Parameter **) = nullptr;
    NVSDK_NGX_Result (*destroy)(NVSDK_NGX_Parameter *) = nullptr;
    NVSDK_NGX_Result (*create)(NVSDK_NGX_CUDADevice *, NVSDK_NGX_Feature, const NVSDK_NGX_Parameter *, NVSDK_NGX_Handle **) = nullptr;
    NVSDK_NGX_Result (*release)(NVSDK_NGX_Handle *) = nullptr;
    NVSDK_NGX_Result (*evaluate)(const NVSDK_NGX_Handle *, const NVSDK_NGX_Parameter *, PFN_NVSDK_NGX_ProgressCallback) = nullptr;
    NVSDK_NGX_Result (*shutdown)(NVSDK_NGX_CUDADevice *, unsigned &) = nullptr;

    ~VSR() {
        std::lock_guard<std::mutex> lock(ngxMutex);
        if (initialized) {
            // Resources must be released in the CUDA context that owns them.
            const auto pushed = cuCtxPushCurrent(static_cast<CUcontext>(device.cudaContext)) == CUDA_SUCCESS;
            cuStreamSynchronize(stream);
            if (feature) release(feature);
            if (params) destroy(params);
            src.clear(); dst.clear();
            const auto context = static_cast<CUcontext>(device.cudaContext);
            auto& shared = contexts.at(context);
            if (--shared.users == 0) {
                unsigned remaining = 0;
                shutdown(&shared.device, remaining);
                contexts.erase(context);
            }
            if (pushed) { CUcontext previous; cuCtxPopCurrent(&previous); }
        }
        if (library) dlclose(library);
    }

    RGY_ERR load(CUcontext context) {
        library = dlopen("libnvidia-ngx.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!library) return RGY_ERR_NVSDK_NGX_PlatformError;
#define LOAD(member, name) \
        member = reinterpret_cast<decltype(member)>(dlsym(library, "NVSDK_NGX_CUDA_" name)); \
        if (!member) return RGY_ERR_NVSDK_NGX_OutOfDate
        LOAD(init, "Init_Ext1");
        LOAD(allocate, "AllocateParameters"); LOAD(destroy, "DestroyParameters");
        LOAD(create, "CreateFeature1"); LOAD(release, "ReleaseFeature");
        LOAD(evaluate, "EvaluateFeature"); LOAD(shutdown, "Shutdown1");
#undef LOAD
        const auto exe = getExeDirA();
        std::vector<std::wstring> directories;
        if (const auto dir = std::getenv("NVENC_VSR_MODEL_DIR")) directories.push_back(char_to_wstring(dir, CP_UTF8));
        directories.push_back(char_to_wstring(exe + "/../lib/nvencc/vsr", CP_UTF8));
        directories.push_back(char_to_wstring(exe, CP_UTF8));
        if (NVENC_VSR_MODEL_DIR[0]) directories.push_back(char_to_wstring(NVENC_VSR_MODEL_DIR, CP_UTF8));
        std::vector<const wchar_t *> paths;
        for (const auto& dir : directories) paths.push_back(dir.c_str());
        NVSDK_NGX_FeatureCommonInfo info{};
        info.PathListInfo.Path = paths.data(); info.PathListInfo.Length = static_cast<unsigned>(paths.size());
        device.cudaContext = context;
        auto& shared = contexts[context];
        if (shared.users == 0) {
            shared.device = device;
            const auto status = init(0, L".", &shared.device, NVSDK_NGX_Version_API, &info);
            if (status != NVSDK_NGX_Result_Success) {
                contexts.erase(context);
                return ngxError(status);
            }
        }
        ++shared.users;
        initialized = true;
        auto status = allocate(&params);
        if (status != NVSDK_NGX_Result_Success) return ngxError(status);
        return createFeature();
    }

    RGY_ERR createFeature() {
        params->Set("Input1", device.cudaContext);
        params->Set("Input2", reinterpret_cast<void *>(stream));
        return ngxError(create(&contexts.at(static_cast<CUcontext>(device.cudaContext)).device, VSR_FEATURE, params, &feature));
    }
};
}

RGY_ERR NVEncNVSDKNGXCreate(NVEncNVSDKNGXHandle *handle, NVEncNVSDKNGXFeature feature) {
    if (!handle) return RGY_ERR_NULL_PTR;
    *handle = nullptr;
    if (feature != NVSDK_NVX_VSR) return RGY_ERR_UNSUPPORTED;
    *handle = new VSR();
    return RGY_ERR_NONE;
}

void NVEncNVSDKNGXDelete(NVEncNVSDKNGXHandle handle) { delete static_cast<VSR *>(handle); }

RGY_ERR NVEncNVSDKNGXInit(NVEncNVSDKNGXHandle handle, int deviceOrdinal, void *, void *stream) {
    if (!handle) return RGY_ERR_NULL_PTR;
    std::lock_guard<std::mutex> lock(ngxMutex);
    auto vsr = static_cast<VSR *>(handle);
    CUcontext context;
    auto status = cuCtxGetCurrent(&context);
    if (status != CUDA_SUCCESS) return err_to_rgy(status);
    if (!context) return RGY_ERR_NOT_INITIALIZED;
    if (deviceOrdinal >= 0) {
        CUdevice device;
        status = cuCtxGetDevice(&device);
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        if (device != deviceOrdinal) return RGY_ERR_INVALID_PARAM;
    }
    if (!vsr->loadAttempted) {
        vsr->stream = static_cast<CUstream>(stream);
        vsr->loadAttempted = true;
        vsr->loadStatus = vsr->load(context);
    }
    if (vsr->loadStatus != RGY_ERR_NONE) return vsr->loadStatus;
    if (vsr->device.cudaContext != context) return RGY_ERR_INVALID_PARAM;
    if (vsr->feature && vsr->stream != stream) {
        status = cuStreamSynchronize(vsr->stream);
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        const auto err = ngxError(vsr->release(vsr->feature));
        if (err != RGY_ERR_NONE) return err;
        vsr->feature = nullptr;
    }
    vsr->stream = static_cast<CUstream>(stream);
    return RGY_ERR_NONE;
}

RGY_ERR NVEncNVSDKNGXProcFrame(NVEncNVSDKNGXHandle handle,
    const NVEncNVSDKNGXRect *rectDst, const NVEncNVSDKNGXRect *rectSrc,
    const NVEncNVSDKNGXParam *param, const void *src, int srcPitch,
    void *dst, int dstPitch, int srcBpp, int dstBpp) {
    if (!handle || !rectDst || !rectSrc || !param || !src || !dst) return RGY_ERR_NULL_PTR;
    std::lock_guard<std::mutex> lock(ngxMutex);
    auto vsr = static_cast<VSR *>(handle);
    if (!vsr->initialized || !vsr->params) return RGY_ERR_NOT_INITIALIZED;
    const auto prm = reinterpret_cast<const NVEncNVSDKNGXParamVSR *>(param);
    const int sw = rectSrc->right - rectSrc->left, sh = rectSrc->bottom - rectSrc->top;
    const int dw = rectDst->right - rectDst->left, dh = rectDst->bottom - rectDst->top;
    if (srcBpp != 4 || dstBpp != 4) return RGY_ERR_UNSUPPORTED;
    if (rectSrc->left || rectSrc->top || rectDst->left || rectDst->top || sw <= 0 || sh <= 0
        || dw < sw || dh < sh || srcPitch / 4 < sw || dstPitch / 4 < dw
        || !((prm->quality >= 0 && prm->quality <= 4) || (prm->quality >= 8 && prm->quality <= 19)
            || prm->quality == 21 || prm->quality == 23)
        || !(prm->modelStrength >= 0 && prm->modelStrength <= 1)
        || (prm->quality >= 8 && prm->quality <= 15 && (sw != dw || sh != dh))) return RGY_ERR_INVALID_PARAM;
    if (prm->quality == 21 || prm->quality == 23) {
        CUdevice device; int major = 0;
        auto status = cuCtxGetDevice(&device);
        if (status == CUDA_SUCCESS) status = cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, device);
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        if (major < 8) return RGY_ERR_UNSUPPORTED;
    }
    if (!vsr->feature) {
        const auto err = vsr->createFeature();
        if (err != RGY_ERR_NONE) return err;
    }
    if (vsr->src.width != sw || vsr->src.height != sh || vsr->dst.width != dw || vsr->dst.height != dh) {
        const auto status = cuStreamSynchronize(vsr->stream);
        if (status != CUDA_SUCCESS) return err_to_rgy(status);
        auto err = vsr->src.allocate(sw, sh, true);
        if (err == RGY_ERR_NONE) err = vsr->dst.allocate(dw, dh, false);
        if (err != RGY_ERR_NONE) return err;
    }
    CUDA_MEMCPY2D copy{};
    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE; copy.srcDevice = reinterpret_cast<CUdeviceptr>(src); copy.srcPitch = srcPitch;
    copy.dstMemoryType = CU_MEMORYTYPE_ARRAY; copy.dstArray = vsr->src.array;
    copy.WidthInBytes = sw * 4; copy.Height = sh;
    auto status = cuMemcpy2DAsync(&copy, vsr->stream);
    if (status != CUDA_SUCCESS) return err_to_rgy(status);
    vsr->params->Set("Input1", static_cast<void *>(&vsr->src.texture));
    vsr->params->Set("Output", static_cast<void *>(&vsr->dst.surface));
    vsr->params->Set("Rect.X", 0u); vsr->params->Set("Rect.Y", 0u);
    vsr->params->Set("Rect.W", static_cast<unsigned>(sw)); vsr->params->Set("Rect.H", static_cast<unsigned>(sh));
    vsr->params->Set("OutRect.X", 0u); vsr->params->Set("OutRect.Y", 0u);
    vsr->params->Set("OutRect.W", static_cast<unsigned>(dw)); vsr->params->Set("OutRect.H", static_cast<unsigned>(dh));
    vsr->params->Set("VSR.QualityLevel", static_cast<unsigned>(prm->quality));
    vsr->params->Set("VSR.ModelStrength", prm->modelStrength);
    const auto err = ngxError(vsr->evaluate(vsr->feature, vsr->params, nullptr));
    if (err != RGY_ERR_NONE) return err;
    copy = {};
    copy.srcMemoryType = CU_MEMORYTYPE_ARRAY; copy.srcArray = vsr->dst.array;
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE; copy.dstDevice = reinterpret_cast<CUdeviceptr>(dst); copy.dstPitch = dstPitch;
    copy.WidthInBytes = dw * 4; copy.Height = dh;
    return err_to_rgy(cuMemcpy2DAsync(&copy, vsr->stream));
}
#endif
