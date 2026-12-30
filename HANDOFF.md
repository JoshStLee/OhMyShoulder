# OhMyShoulder handoff

## Current state

OhMyShoulder is a standalone xNVSE plugin project. The active work is on Fallout: New Vegas runtime `1.4.0.525`. There is **no DQS shader patch yet**. The plugin currently hooks vanilla shader creation and saves the original D3D9 vertex-shader bytecode; it still returns the original shader object unchanged.

The first project commit is `8085bf4` (`Initialize OhMyShoulder NVSE plugin project`). A second commit adds this handoff.

## User constraints

- Keep NVGX feature compatibility out of scope. The plugin may replace the vanilla skin vertex shader and conflict with NVGX's skin feature; the user plans to discuss that with Jyggalag.
- Do not build or copy a DLL. The user builds it themselves. If they later ask for a build, target `E:\Games\MO2 FNV\mods\OhMyShoulder - Body Deformation mod\nvse\plugins`.
- The user prefers running the game and checking logs for runtime results. Avoid another broad hook-probing cycle; the relevant hook and shader captures are already confirmed.

## Confirmed render path

- `CreateVertexShader` is at `0x00BE0FE0` for the supported runtime. OhMyShoulder installs a Detours hook in `NVSEPlugin_Load`, calls the original factory, reads the returned `IDirect3DVertexShader9` from the NVGX-verified object offset `+0x34`, and calls `GetFunction` to save the original bytecode.
- Captures are written beside the plugin DLL to `OhMyShoulder_ShaderDump`. Under MO2, this run's files are in `E:\Games\MO2 FNV\overwrite\NVSE\plugins\OhMyShoulder_ShaderDump`. They are not committed.
- The user's long run captured 465 unique shaders (about 412 KB); 26 are `SKIN*.vso` programs. All 26 are `vs_3_0`.
- Thirteen skin variants declare `BLENDWEIGHT`/`BLENDINDICES`: `SKIN2001`, `2003`, `2005`, `2007`, `2009`, `2011`, `2013`, `2015`, `2017`, `2019`, `2021`, `2023`, and `2025`.
- `SKIN2001.vso` is a good initial patch target. Its inputs include position `v0`, tangent `v1`, binormal `v2`, normal `v3`, blend weights `v7`, and blend indices `v8`. Its bone palette starts at `c44` and occupies 54 float4 registers (18 bones × 3 rows); D3DX disassembly reports about 104 instruction slots. `SKIN2003` is about 115 slots. The disassembly was performed from the captured binaries with `d3dx9_43.dll`.

The raw captures and latest user log are outside this repository. The game log is `E:\Games\Steam\steamapps\common\Fallout New Vegas\OhMyShoulder.log`.

## Skin palette findings

`SkinShader` vtable is `0x010BB980`. Slot 25 (`SetupTransformationsAlt`, original target `0x00B7A2C0`) is the setup method observed in-game. It receives non-null geometry, skin, and partition pointers. Slot 24 and slot 26 did not run in the observed sample.

Layouts cross-checked against NVGX's `src/NewVegas/nvse/GameNi.h`:

- `NiSkinInstance::BoneObjects`: `+0x14`
- `NiSkinInstance::Bones`: `+0x1C`
- `NiSkinInstance::BoneRegisters`: `+0x20`
- `NiSkinInstance::BoneSize`: `+0x24`
- `NiSkinInstance::BoneMatrixes`: `+0x28`
- `NiSkinPartition::Partition::pBones`: `+0x04` (UInt16 indices into the skin's bone array)
- `NiSkinPartition::Partition::Bones`: `+0x20`

The runtime palette uses 48 bytes per bone: three float4 rows, matching the shader's 3-register-per-bone layout. Some `Bones` values are zero on entry to `SetupTransformationsAlt` and populated after the original call. The earlier `SetShaderConstants` vtable probe (map vtable `0x010EF544`, slot 30) observed a null partition in its sampled calls; use `SetupTransformationsAlt` for partition context.

## Porting direction

Skyrim Better Deformation's shader patcher edits D3D11 DXBC. Do not try to reuse that bytecode patcher for New Vegas. Port the technique to D3D9 `vs_3_0`: preserve the original shader's non-skinning work, add the DQS/LBS blend around its weighted bone transform, create a replacement `IDirect3DVertexShader9`, and switch the live shader handle. Start with `SKIN2001` and verify the zero-strength path matches vanilla before generalizing to the other skinned SKIN variants.

The current capture hook is the insertion point for shader recognition and replacement. If replacing `NiD3DVertexShader::ShaderHandle`, inspect handle ownership/lifetime and the `ShaderHandleBackup` field (`+0x1C`) before changing it; NVGX stores the vanilla handle there. The current `SkinningHook.cpp` also retains the old bounded setup/constant-map logs, which can be removed or repurposed as implementation replaces them.

## Build status

No build was run for the shader-capture changes. Project XML parsing succeeded. The user built and ran the capture DLL themselves; the latest log confirms the hook and captures worked.