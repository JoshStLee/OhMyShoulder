#include "SkinningHook.h"
#include "SkinningDqsBytecode.h"

#include "nvse/GameAPI.h"
#include "nvse/PluginAPI.h"
#include "nvse/SafeWrite.h"
#include "third_party/Detours/detours.h"
#include <d3d9.h>
#include <mutex>
#include <vector>
#include <unordered_map>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>

#include <atomic>
#include <cstdint>

extern NVSEInterface* g_nvseInterface;

namespace {
    // FalloutNV 1.4.0.525 addresses, cross-checked against NVGX's GameNi definitions.
    constexpr UInt32 kNiD3DShaderConstantMapVtable = 0x010EF544;
    constexpr UInt32 kSetShaderConstantsSlot = 30;
    constexpr UInt32 kCreateVertexShaderAddress = 0x00BE0FE0;
    constexpr UInt32 kShaderFreeCallsite = 0x00BE0B73;
    constexpr DWORD kShaderEndToken = 0x0000FFFF;
        using ShaderFree = void(__thiscall*)(void*);
    CallDetour g_shaderFreeDetour;
    ShaderFree g_originalShaderFree{};
    bool g_shaderFreeHookInstalled = false;
    std::mutex g_patchedShadersMutex;
    std::unordered_map<void*, IDirect3DVertexShader9*> g_vanillaShaderHandles;
    using CreateVertexShader = void*(__thiscall*)(void*, char*, char*, char*, char*);
    CreateVertexShader g_originalCreateVertexShader = reinterpret_cast<CreateVertexShader>(kCreateVertexShaderAddress);

    bool GetCaptureDirectory(char* a_path, size_t a_capacity)
    {
        HMODULE module = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(&InstallVertexShaderCaptureHook), &module) ||
            !GetModuleFileNameA(module, a_path, static_cast<DWORD>(a_capacity))) {
            return false;
        }
        char* separator = strrchr(a_path, '\\');
        if (!separator) return false;
        separator[1] = '\0';
        if (strcat_s(a_path, a_capacity, "OhMyShoulder_ShaderDump\\") != 0) return false;
        if (!CreateDirectoryA(a_path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        return true;
    }

    bool CreateDqsReplacement(void* a_shader, const std::vector<DWORD>& a_originalCode)
    {
        if (!g_shaderFreeHookInstalled || !a_shader || a_originalCode.size() < 2 || a_originalCode.back() != kShaderEndToken) return false;
        if (a_originalCode.front() != 0xFFFE0300) {
            _MESSAGE("[OhMyShoulder] SKIN2001 identity patch skipped: expected vs_3_0 bytecode");
            return false;
        }

        auto* shaderBytes = static_cast<UInt8*>(a_shader);
        auto* device = *reinterpret_cast<IDirect3DDevice9**>(shaderBytes + 0x20);
        auto** liveHandle = reinterpret_cast<IDirect3DVertexShader9**>(shaderBytes + 0x34);
        if (!device) {
            _MESSAGE("[OhMyShoulder] SKIN2001 identity patch skipped: device at +0x20 is null");
            return false;
        }
        if (!*liveHandle) {
            _MESSAGE("[OhMyShoulder] SKIN2001 identity patch skipped: shader handle at +0x34 is null");
            return false;
        }


        static_assert(kSkinningDqsBytecodeSize % sizeof(DWORD) == 0);
        IDirect3DVertexShader9* replacement = nullptr;
        const HRESULT hr = device->CreateVertexShader(reinterpret_cast<const DWORD*>(kSkinningDqsBytecode), &replacement);
        if (FAILED(hr) || !replacement) {
            _MESSAGE("[OhMyShoulder] SKIN2001 identity replacement failed: CreateVertexShader returned 0x%08X", static_cast<UInt32>(hr));
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(g_patchedShadersMutex);
            g_vanillaShaderHandles.emplace(a_shader, *liveHandle);
        }
        *liveHandle = replacement;
        _MESSAGE("[OhMyShoulder] installed SKIN2001 DQS diagnostic shader (position delta x5 when debug ON); vanilla handle preserved");
        return true;
    }

    void CaptureOriginalVertexShader(const char* a_name, void* a_shader)
    {
        if (!a_shader || !a_name) return;
        const bool patchTarget = _stricmp(a_name, "SKIN2001.vso") == 0;
        const bool shoulderTarget = _stricmp(a_name, "SLS2013.vso") == 0;
        if (!patchTarget && !shoulderTarget) return;

        auto* handle = *reinterpret_cast<IDirect3DVertexShader9**>(static_cast<UInt8*>(a_shader) + 0x34);
        if (!handle) {
            _MESSAGE("[OhMyShoulder] target shader %s has no D3D9 shader handle");
            return;
        }

        UINT byteCount = 0;
        HRESULT hr = handle->GetFunction(nullptr, &byteCount);
        if (FAILED(hr) || byteCount < sizeof(DWORD) || byteCount % sizeof(DWORD) != 0) {
            _MESSAGE("[OhMyShoulder] could not read %s bytecode: GetFunction size query returned 0x%08X (%u bytes)",
                a_name, static_cast<UInt32>(hr), byteCount);
            return;
        }

        std::vector<DWORD> bytecode(byteCount / sizeof(DWORD));
        hr = handle->GetFunction(bytecode.data(), &byteCount);
        if (FAILED(hr)) {
            _MESSAGE("[OhMyShoulder] could not read %s bytecode: GetFunction returned 0x%08X", a_name, static_cast<UInt32>(hr));
            return;
        }

        if (patchTarget) CreateDqsReplacement(a_shader, bytecode);

        char directory[MAX_PATH]{};
        if (!GetCaptureDirectory(directory, sizeof(directory))) {
            _MESSAGE("[OhMyShoulder] could not create the shader capture directory");
            return;
        }
        char filePath[MAX_PATH]{};
        if (strcpy_s(filePath, directory) != 0 || strcat_s(filePath, a_name) != 0 || strcat_s(filePath, ".bin") != 0) {
            _MESSAGE("[OhMyShoulder] shader capture path was too long");
            return;
        }

        HANDLE file = CreateFileA(filePath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            _MESSAGE("[OhMyShoulder] could not write shader capture (error %lu)", GetLastError());
            return;
        }
        DWORD written = 0;
        const DWORD expected = static_cast<DWORD>(bytecode.size() * sizeof(DWORD));
        const BOOL writeOk = WriteFile(file, bytecode.data(), expected, &written, nullptr);
        CloseHandle(file);
        if (!writeOk || written != expected) {
            _MESSAGE("[OhMyShoulder] incomplete shader capture (%lu/%lu bytes)", written, expected);
            return;
        }

        _MESSAGE("[OhMyShoulder] captured original %s: %u bytes -> %s", a_name, expected, filePath);
    }

    void __fastcall FreeVertexShaderHook(void* a_shader, void*)
    {
        IDirect3DVertexShader9* vanilla = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_patchedShadersMutex);
            const auto it = g_vanillaShaderHandles.find(a_shader);
            if (it != g_vanillaShaderHandles.end()) {
                vanilla = it->second;
                g_vanillaShaderHandles.erase(it);
            }
        }
        if (g_originalShaderFree) g_originalShaderFree(a_shader);
        if (vanilla) vanilla->Release();
    }

    void* __fastcall CreateVertexShaderHook(void* a_this, void*, char* a_fileName, char* a_arg2, char* a_shaderType, char* a_shaderName)
    {
        void* shader = g_originalCreateVertexShader(a_this, a_fileName, a_arg2, a_shaderType, a_shaderName);
        CaptureOriginalVertexShader(a_shaderName, shader);
        return shader;
    }
    constexpr UInt32 kSkinShaderVtable = 0x010BB980;
    constexpr UInt32 kSetupTransformationsSlot = 24;
    constexpr UInt32 kSetupTransformationsAltSlot = 25;
    constexpr UInt32 kSetupShaderProgramsSlot = 26;
    constexpr UInt32 kSetupTransformationsAddress = kSkinShaderVtable + kSetupTransformationsSlot * sizeof(UInt32);
    constexpr UInt32 kSetupTransformationsAltAddress = kSkinShaderVtable + kSetupTransformationsAltSlot * sizeof(UInt32);
    constexpr UInt32 kSetupShaderProgramsAddress = kSkinShaderVtable + kSetupShaderProgramsSlot * sizeof(UInt32);
    constexpr UInt32 kSetShaderConstantsAddress = kNiD3DShaderConstantMapVtable + kSetShaderConstantsSlot * sizeof(UInt32);

    using SetShaderConstants = UInt32(__thiscall*)(
        void*, void*, void*, const void*, const void*, void*, const void*, const void*, const void*, const void*, UInt32, bool);

    SetShaderConstants g_originalSetShaderConstants{};
    using SetupTransformations = UInt32(__thiscall*)(void*, void*, const void*, const void*, void*, const void*, const void*, const void*, const void*);
    SetupTransformations g_originalSetupTransformations{};
    SetupTransformations g_originalSetupTransformationsAlt{};
    SetupTransformations g_originalSetupShaderPrograms{};
    std::atomic<UInt32> g_loggedTransformCalls[3]{};
    std::atomic<UInt32> g_loggedSkinnedCalls{};

    struct Quaternion { float w, x, y, z; };
    struct DQConstant { float real[4]; float dual[4]; float meta[4]; };
    constexpr UInt32 kVanillaPaletteRegister = 44;
    constexpr UInt32 kVanillaPaletteBones = 18;
    constexpr UInt32 kDqFirstRegister = 100;
    constexpr UInt32 kDqMaxBones = (256 - kDqFirstRegister) / 3;

    Quaternion RotationQuaternion(const float* m)
    {
        Quaternion q{};
        const float trace = m[0] + m[5] + m[10];
        if (trace > 0.0f) {
            const float s = std::sqrt(trace + 1.0f) * 2.0f;
            q = { 0.25f * s, (m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s };
        } else if (m[0] >= m[5] && m[0] >= m[10]) {
            const float s = std::sqrt((std::max)(0.0f, 1.0f + m[0] - m[5] - m[10])) * 2.0f;
            q = { (m[9] - m[6]) / s, 0.25f * s, (m[1] + m[4]) / s, (m[2] + m[8]) / s };
        } else if (m[5] >= m[10]) {
            const float s = std::sqrt((std::max)(0.0f, 1.0f + m[5] - m[0] - m[10])) * 2.0f;
            q = { (m[2] - m[8]) / s, (m[1] + m[4]) / s, 0.25f * s, (m[6] + m[9]) / s };
        } else {
            const float s = std::sqrt((std::max)(0.0f, 1.0f + m[10] - m[0] - m[5])) * 2.0f;
            q = { (m[4] - m[1]) / s, (m[2] + m[8]) / s, (m[6] + m[9]) / s, 0.25f * s };
        }
        const float inv = 1.0f / std::sqrt(q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z);
        q.w *= inv; q.x *= inv; q.y *= inv; q.z *= inv;
        return q;
    }

    std::atomic<UInt32> g_loggedDqUploads{};
    std::atomic<bool> g_loggedDebugConstant{};
    bool g_dqsEnabled = true;
    bool g_dqsDebugColor = false;
    bool g_dqsKeyWasDown = false;
    bool g_debugKeyWasDown = false;
    std::atomic<bool> g_loggedDebugKeyPoll{};
    constexpr UInt32 kDqsToggleScanCode = 0x2B; // backslash/pipe
    constexpr UInt32 kDebugToggleScanCode = 0x44; // F10

    bool ContainsNoCase(const char* text, const char* needle)
    {
        if (!text || !needle || !*needle) return false;
        const size_t length = std::strlen(needle);
        for (const char* p = text; *p; ++p) if (_strnicmp(p, needle, length) == 0) return true;
        return false;
    }

    bool IsTargetUpperArm(const char* name)
    {
        return ContainsNoCase(name, "L UpperArm") || ContainsNoCase(name, "R UpperArm") ||
            ContainsNoCase(name, "UpperArm.L") || ContainsNoCase(name, "UpperArm.R") ||
            ContainsNoCase(name, "L_UpperArm") || ContainsNoCase(name, "R_UpperArm");
    }

    void UploadDqPalette(void* a_shaderProgram, void* a_geometry, const void* a_skin)
    {
        if (!a_shaderProgram) return;
        const auto* program = static_cast<const UInt8*>(a_shaderProgram);
        const char* name = *reinterpret_cast<const char* const*>(program + 0x0C);
        if (!name || _stricmp(name, "SKIN2001.vso") != 0) return;
        auto* device = *reinterpret_cast<IDirect3DDevice9* const*>(program + 0x20);
        const UInt32 count = kVanillaPaletteBones;
        if (!device) {
            _MESSAGE("[OhMyShoulder] DQ palette read skipped: shader device is null");
            return;
        }
        std::array<float, kVanillaPaletteBones * 12> palette{};
        const HRESULT readHr = device->GetVertexShaderConstantF(kVanillaPaletteRegister, palette.data(), kVanillaPaletteBones * 3);
        if (FAILED(readHr)) {
            _MESSAGE("[OhMyShoulder] DQ palette read failed: GetVertexShaderConstantF returned 0x%08X", static_cast<UInt32>(readHr));
            return;
        }
        std::array<DQConstant, kDqMaxBones> constants{};
        UInt32 validBones = 0;
        UInt32 targetArmBones = 0;
        const auto* skinBytes = static_cast<const UInt8*>(a_skin);
        const UInt32 skinBoneCount = skinBytes ? *reinterpret_cast<const UInt32*>(skinBytes + 0x1C) : 0;
        auto** boneObjects = skinBytes ? *reinterpret_cast<void***>(const_cast<UInt8*>(skinBytes) + 0x14) : nullptr;
        const auto* skinMatrices = skinBytes ? *reinterpret_cast<const float* const*>(skinBytes + 0x28) : nullptr;
        for (UInt32 i = 0; i < count; ++i) {
            const float* m = palette.data() + i * 12;
            const float l0 = std::sqrt(m[0]*m[0] + m[1]*m[1] + m[2]*m[2]);
            const float l1 = std::sqrt(m[4]*m[4] + m[5]*m[5] + m[6]*m[6]);
            const float l2 = std::sqrt(m[8]*m[8] + m[9]*m[9] + m[10]*m[10]);
            const float scale = (l0 + l1 + l2) / 3.0f;
            const float determinant = m[0]*(m[5]*m[10]-m[6]*m[9]) - m[1]*(m[4]*m[10]-m[6]*m[8]) + m[2]*(m[4]*m[9]-m[5]*m[8]);
            const float tolerance = scale * scale * 1e-4f;
            const bool valid = std::isfinite(scale) && scale > 1e-6f && std::fabs(l0-scale) <= scale*1e-4f && std::fabs(l1-scale) <= scale*1e-4f && std::fabs(l2-scale) <= scale*1e-4f && std::fabs(m[0]*m[4]+m[1]*m[5]+m[2]*m[6]) <= tolerance && std::fabs(m[0]*m[8]+m[1]*m[9]+m[2]*m[10]) <= tolerance && std::fabs(m[4]*m[8]+m[5]*m[9]+m[6]*m[10]) <= tolerance && determinant > 0.0f;
            float normalized[12];
            for (int j = 0; j < 12; ++j) normalized[j] = m[j] / (scale > 1e-6f ? scale : 1.0f);
            const Quaternion q = valid ? RotationQuaternion(normalized) : Quaternion{1.0f, 0.0f, 0.0f, 0.0f};
            const float tx = valid ? m[3] : 0.0f, ty = valid ? m[7] : 0.0f, tz = valid ? m[11] : 0.0f;
            constants[i].real[0] = q.w; constants[i].real[1] = q.x; constants[i].real[2] = q.y; constants[i].real[3] = q.z;
            constants[i].dual[0] = -0.5f * (tx*q.x + ty*q.y + tz*q.z);
            constants[i].dual[1] =  0.5f * (tx*q.w + ty*q.z - tz*q.y);
            constants[i].dual[2] =  0.5f * (-tx*q.z + ty*q.w + tz*q.x);
            constants[i].dual[3] =  0.5f * (tx*q.y - ty*q.x + tz*q.w);
            constants[i].meta[0] = valid ? scale : 0.0f;
            constants[i].meta[1] = valid ? 1.0f : 0.0f;
            bool targetArm = false;
            if (skinMatrices && boneObjects) {
                for (UInt32 b = 0; b < skinBoneCount; ++b) {
                    const float* candidate = skinMatrices + b * 12;
                    bool same = true;
                    for (int j = 0; j < 12; ++j) if (std::fabs(candidate[j] - m[j]) > 0.05f) { same = false; break; }
                    if (same) {
                        const char* boneName = boneObjects[b] ? *reinterpret_cast<const char* const*>(static_cast<const UInt8*>(boneObjects[b]) + 0x08) : nullptr;
                        targetArm = IsTargetUpperArm(boneName);
                        break;
                    }
                }
            }
            constants[i].meta[2] = valid && targetArm ? 1.0f : 0.0f;
            if (targetArm) ++targetArmBones;
            if (valid) ++validBones;
        }
        if (!g_loggedDebugKeyPoll.exchange(true, std::memory_order_relaxed)) {
            _MESSAGE("[OhMyShoulder] DQS A/B toggle armed: backslash scan 2B; debug visualization F10 scan 44");
        }
        const UINT dqsVk = MapVirtualKeyA(kDqsToggleScanCode, MAPVK_VSC_TO_VK_EX);
        SHORT dqsState = GetAsyncKeyState(VK_OEM_5);
        if (dqsVk) dqsState = static_cast<SHORT>(dqsState | GetAsyncKeyState(static_cast<int>(dqsVk)));
        const bool dqsKeyDown = (dqsState & 0x8000) != 0;
        if (dqsKeyDown && !g_dqsKeyWasDown) {
            g_dqsEnabled = !g_dqsEnabled;
            _MESSAGE("[OhMyShoulder] DQS blend %s", g_dqsEnabled ? "ON" : "OFF");
        }
        g_dqsKeyWasDown = dqsKeyDown;
        const UINT debugVk = MapVirtualKeyA(kDebugToggleScanCode, MAPVK_VSC_TO_VK_EX);
        const bool debugKeyDown = debugVk && (GetAsyncKeyState(static_cast<int>(debugVk)) & 0x8000) != 0;
        if (debugKeyDown && !g_debugKeyWasDown) {
            g_dqsDebugColor = !g_dqsDebugColor;
            _MESSAGE("[OhMyShoulder] DQS displacement diagnostic %s (F10)", g_dqsDebugColor ? "ON" : "OFF");
        }
        g_debugKeyWasDown = debugKeyDown;
        const float dqsBlend[4] = { g_dqsEnabled ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
        HRESULT hr = device->SetVertexShaderConstantF(98, dqsBlend, 1);
        if (SUCCEEDED(hr)) hr = device->SetVertexShaderConstantF(kDqFirstRegister, constants[0].real, count * 3);
        const float debug[4] = { g_dqsDebugColor ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
        if (SUCCEEDED(hr)) hr = device->SetVertexShaderConstantF(99, debug, 1);
        if (SUCCEEDED(hr) && g_dqsDebugColor && !g_loggedDebugConstant.exchange(true, std::memory_order_relaxed)) {
            float debugReadback[4]{};
            const HRESULT debugReadHr = device->GetVertexShaderConstantF(99, debugReadback, 1);
            _MESSAGE("[OhMyShoulder] debug constant %s c99.x=%.1f", SUCCEEDED(debugReadHr) ? "confirmed" : "readback failed", debugReadback[0]);
        }
        if (FAILED(hr)) {
            _MESSAGE("[OhMyShoulder] DQ palette upload failed: SetVertexShaderConstantF returned 0x%08X", static_cast<UInt32>(hr));
        } else {
            const UInt32 seen = g_loggedDqUploads.fetch_add(1, std::memory_order_relaxed);
            if (seen < 8) {
                auto* liveHandle = *reinterpret_cast<IDirect3DVertexShader9**>(static_cast<UInt8*>(a_shaderProgram) + 0x34);
                IDirect3DVertexShader9* boundHandle = nullptr;
                const HRESULT boundHr = device->GetVertexShader(&boundHandle);
                const bool replacementBound = SUCCEEDED(boundHr) && boundHandle == liveHandle;
                const char* geometryName = a_geometry ? *reinterpret_cast<const char* const*>(static_cast<UInt8*>(a_geometry) + 0x08) : nullptr;
                _MESSAGE("[OhMyShoulder] DQ upload #%u: geometry=%08X name=%s shader=%08X live=%08X bound=%08X replacementBound=%u bones=%u valid=%u rejected=%u targetUpperArm=%u",
                    seen + 1, static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)), geometryName ? geometryName : "<unnamed>",
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_shaderProgram)),
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(liveHandle)),
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(boundHandle)), replacementBound ? 1 : 0,
                    count, validBones, count - validBones, targetArmBones);
                if (boundHandle) boundHandle->Release();
            }
        }
    }
    UInt32 __fastcall SetShaderConstantsHook(
        void* a_this,
        void*,
        void* a_shaderProgram,
        void* a_geometry,
        const void* a_skin,
        const void* a_partition,
        void* a_bufferData,
        const void* a_properties,
        const void* a_effects,
        const void* a_world,
        const void* a_worldBound,
        UInt32 a_pass,
        bool a_global)
    {
        if (a_skin) {
            const auto seen = g_loggedSkinnedCalls.fetch_add(1, std::memory_order_relaxed);
            if (seen < 32) {
                const char* geometryName = a_geometry ? *reinterpret_cast<const char* const*>(static_cast<UInt8*>(a_geometry) + 0x08) : nullptr;
                const char* shaderName = a_shaderProgram ? *reinterpret_cast<const char* const*>(static_cast<UInt8*>(a_shaderProgram) + 0x0C) : nullptr;
                _MESSAGE("[OhMyShoulder] skinned draw #%u: geometry=%08X name=%s shader=%s skin=%08X partition=%08X pass=%u",
                    seen + 1, static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
                    geometryName ? geometryName : "<unnamed>", shaderName ? shaderName : "<unnamed>",
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)),
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_partition)), a_pass);
            }
        }

        const UInt32 result = g_originalSetShaderConstants(
            a_this, a_shaderProgram, a_geometry, a_skin, a_partition, a_bufferData,
            a_properties, a_effects, a_world, a_worldBound, a_pass, a_global);
        if (a_skin) UploadDqPalette(a_shaderProgram, a_geometry, a_skin);
        return result;
    }

    void LogSetupCall(const char* a_method, UInt32 a_slot, void* a_geometry, const void* a_skin, const void* a_partition)
    {
        const UInt32 counterIndex = a_slot - kSetupTransformationsSlot;
        const auto seen = g_loggedTransformCalls[counterIndex].fetch_add(1, std::memory_order_relaxed);
        if (seen >= 24) {
            return;
        }

        UInt32 skinBoneCount = 0;
        UInt16 partitionBoneCount = 0;
        if (a_skin) {
            skinBoneCount = *reinterpret_cast<const UInt32*>(static_cast<const UInt8*>(a_skin) + 0x1C);
        }
        if (a_partition) {
            partitionBoneCount = *reinterpret_cast<const UInt16*>(static_cast<const UInt8*>(a_partition) + 0x20);
        }
        _MESSAGE("[OhMyShoulder] SkinShader slot %u (%s) #%u: geometry=%08X skin=%08X bones=%u partition=%08X partitionBones=%u",
            a_slot, a_method, seen + 1,
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)), skinBoneCount,
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_partition)), partitionBoneCount);
    }

    UInt32 __fastcall SetupTransformationsHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupTransformations", kSetupTransformationsSlot, a_geometry, a_skin, a_partition);
        return g_originalSetupTransformations(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
    }

    UInt32 __fastcall SetupTransformationsAltHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupTransformationsAlt", kSetupTransformationsAltSlot, a_geometry, a_skin, a_partition);
        const UInt32 result = g_originalSetupTransformationsAlt(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
        static std::atomic<UInt32> loggedMatrixSnapshots{};
        if (a_skin) {
            const auto* skinBytes = static_cast<const UInt8*>(a_skin);
            const UInt32 boneCount = *reinterpret_cast<const UInt32*>(skinBytes + 0x1C);
            const UInt32 boneRegisters = *reinterpret_cast<const UInt32*>(skinBytes + 0x20);
            const UInt32 boneSize = *reinterpret_cast<const UInt32*>(skinBytes + 0x24);
            const auto* matrices = *reinterpret_cast<const float* const*>(skinBytes + 0x28);
            if (matrices && boneCount) {
                const auto seen = loggedMatrixSnapshots.fetch_add(1, std::memory_order_relaxed);
                if (seen < 8) {
                    _MESSAGE("[OhMyShoulder] post-SetupTransformationsAlt bones: geometry=%08X skin=%08X count=%u registers=%u boneSize=%u matrices=%08X first3x4=[%.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f] result=%u",
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)), boneCount, boneRegisters, boneSize,
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(matrices)),
                        matrices[0], matrices[1], matrices[2], matrices[3],
                        matrices[4], matrices[5], matrices[6], matrices[7],
                        matrices[8], matrices[9], matrices[10], matrices[11], result);
                }
            }
        }
        return result;
    }

    UInt32 __fastcall SetupShaderProgramsHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupShaderPrograms", kSetupShaderProgramsSlot, a_geometry, a_skin, a_partition);
        return g_originalSetupShaderPrograms(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
    }
    bool IsGameCodeAddress(UInt32 a_address)
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleA(nullptr));
        if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(reinterpret_cast<const UInt8*>(dos) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            return false;
        }
        const UInt32 begin = reinterpret_cast<UInt32>(dos);
        const UInt32 end = begin + nt->OptionalHeader.SizeOfImage;
        return a_address >= begin && a_address < end;
    }
}

void InstallVertexShaderCaptureHook()
{
#if !defined(NOGORE)
    if (!g_nvseInterface || g_nvseInterface->runtimeVersion != RUNTIME_VERSION_1_4_0_525) {
        _MESSAGE("[OhMyShoulder] original vertex shader capture skipped: only FalloutNV 1.4.0.525 is supported");
        return;
    }

    if (*reinterpret_cast<const UInt8*>(kShaderFreeCallsite) != 0xE8) {
        _MESSAGE("[OhMyShoulder] SKIN2001 replacement skipped: shader free callsite %08X is not a call", kShaderFreeCallsite);
        return;
    }
    g_shaderFreeDetour.WriteRelCall(kShaderFreeCallsite, reinterpret_cast<UInt32>(&FreeVertexShaderHook));
    g_originalShaderFree = reinterpret_cast<ShaderFree>(g_shaderFreeDetour.GetOverwrittenAddr());
    if (!g_originalShaderFree) {
        _MESSAGE("[OhMyShoulder] SKIN2001 replacement skipped: could not chain the vanilla shader free path");
        return;
    }
    g_shaderFreeHookInstalled = true;
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    const LONG attachResult = DetourAttach(reinterpret_cast<PVOID*>(&g_originalCreateVertexShader),
        reinterpret_cast<PVOID>(&CreateVertexShaderHook));
    const LONG commitResult = attachResult == NO_ERROR ? DetourTransactionCommit() : DetourTransactionAbort();
    if (attachResult != NO_ERROR || commitResult != NO_ERROR) {
        _MESSAGE("[OhMyShoulder] original vertex shader capture hook failed (attach=%ld commit=%ld)", attachResult, commitResult);
        return;
    }
    _MESSAGE("[OhMyShoulder] hooked the game's CreateVertexShader at %08X to capture original D3D9 bytecode", kCreateVertexShaderAddress);
#endif
}
void InstallSkinningHook()
{
    static bool installed = false;
    if (installed) {
        return;
    }

#if defined(NOGORE)
    _MESSAGE("[OhMyShoulder] initial skinning probe is disabled for the NoGore executable; its addresses need separate verification");
    return;
#else
    if (!g_nvseInterface || g_nvseInterface->runtimeVersion != RUNTIME_VERSION_1_4_0_525) {
        _MESSAGE("[OhMyShoulder] skinning probe skipped: this build only has verified addresses for FalloutNV 1.4.0.525");
        return;
    }

    const UInt32 original = *reinterpret_cast<const UInt32*>(kSetShaderConstantsAddress);
    if (!original || !IsGameCodeAddress(original)) {
        _MESSAGE("[OhMyShoulder] skinning probe skipped: NiD3DShaderConstantMap vtable slot verification failed (got %08X)", original);
        return;
    }

    g_originalSetShaderConstants = reinterpret_cast<SetShaderConstants>(
        DetourVtable(kSetShaderConstantsAddress, reinterpret_cast<UInt32>(&SetShaderConstantsHook)));
    if (!g_originalSetShaderConstants) {
        _MESSAGE("[OhMyShoulder] skinning probe failed: could not save the original SetShaderConstants function");
        return;
    }

    const UInt32 setupSlots[] = { kSetupTransformationsSlot, kSetupTransformationsAltSlot, kSetupShaderProgramsSlot };
    const UInt32 setupAddresses[] = { kSetupTransformationsAddress, kSetupTransformationsAltAddress, kSetupShaderProgramsAddress };
    const UInt32 setupHooks[] = {
        reinterpret_cast<UInt32>(&SetupTransformationsHook),
        reinterpret_cast<UInt32>(&SetupTransformationsAltHook),
        reinterpret_cast<UInt32>(&SetupShaderProgramsHook)
    };
    SetupTransformations* setupOriginals[] = {
        &g_originalSetupTransformations, &g_originalSetupTransformationsAlt, &g_originalSetupShaderPrograms
    };
    const char* setupNames[] = { "SetupTransformations", "SetupTransformationsAlt", "SetupShaderPrograms" };
    for (UInt32 i = 0; i < 3; ++i) {
        const UInt32 target = *reinterpret_cast<const UInt32*>(setupAddresses[i]);
        if (!target || !IsGameCodeAddress(target)) {
            _MESSAGE("[OhMyShoulder] SkinShader::%s probe skipped: slot verification failed (got %08X)", setupNames[i], target);
            continue;
        }
        *setupOriginals[i] = reinterpret_cast<SetupTransformations>(DetourVtable(setupAddresses[i], setupHooks[i]));
        _MESSAGE("[OhMyShoulder] installed the SkinShader::%s probe: vtable=%08X slot=%u original=%08X",
            setupNames[i], kSkinShaderVtable, setupSlots[i],
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(*setupOriginals[i])));
    }
    installed = true;
    _MESSAGE("[OhMyShoulder] installed the SetShaderConstants probe: vtable=%08X slot=%u original=%08X",
        kNiD3DShaderConstantMapVtable, kSetShaderConstantsSlot,
        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(g_originalSetShaderConstants)));
#endif
}