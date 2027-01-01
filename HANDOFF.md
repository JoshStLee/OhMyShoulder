# OhMyShoulder handoff

## Current state

OhMyShoulder is a standalone xNVSE plugin project targeting Fallout: New Vegas runtime `1.4.0.525`. Uncommitted source now contains a first D3D9 `vs_3_0` DQS shader for `SKIN2001`, plus CPU matrix-to-dual-quaternion conversion now reads back the active vanilla c44-c97 palette and uploads matching partition-local DQs at c100+. The shader computes four-influence DQS position with scale, blends with LBS using c98.x, and retains LBS tangent/binormal/normal paths. CPU conversion marks nonuniform scale, shear, and reflections invalid; any invalid nonzero influence makes that vertex use vanilla LBS. The replacement preserves the vanilla handle in a plugin-owned map and releases it through the shader free hook. Diagnostics distinguish device and shader handle failures. This is not built or run yet.

The first project commit is `8085bf4` (`Initialize OhMyShoulder NVSE plugin project`). A second commit adds this handoff.

## User constraints

- Keep NVGX feature compatibility out of scope. The plugin may replace the vanilla skin vertex shader and conflict with NVGX's skin feature; the user plans to discuss that with Jyggalag.
- Do not build or copy a DLL. The user builds it themselves. If they later ask for a build, target `E:\Games\MO2 FNV\mods\OhMyShoulder - Body Deformation mod\nvse\plugins`.
- The user prefers running the game and checking logs for runtime results. Avoid another broad hook-probing cycle; the relevant hook and shader captures are already confirmed.

## Confirmed render path

- `CreateVertexShader` is at `0x00BE0FE0` for the supported runtime. OhMyShoulder installs a Detours hook in `NVSEPlugin_Load`, calls the original factory, reads the returned `IDirect3DVertexShader9` from the NVGX-verified object offset `+0x34`, and calls `GetFunction` to save the original bytecode.
- The prior capture build wrote shaders beside the plugin DLL to `OhMyShoulder_ShaderDump`. Under MO2, its files are in `E:\Games\MO2 FNV\overwrite\NVSE\plugins\OhMyShoulder_ShaderDump`. They are not committed. Current source now captures only `SKIN2001.vso` for the replacement baseline.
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

The current `CreateVertexShader` hook replaces only `SKIN2001.vso` with the embedded DQS shader bytecode. It stores the vanilla handle in a plugin-owned map keyed by shader object and changes `ShaderHandle` (`+0x34`); it does not use object offset `+0x1C` for backup. A callsite hook at `0x00BE0B73` chains vanilla shader destruction and releases the saved vanilla handle for objects patched by this plugin. The bounded `SetupTransformationsAlt` and `SetShaderConstants` logs remain.

## Patch plan #2 groundwork

The current captured `SKIN2001.vso.bin` is also in MO2 Overwrite (`E:\Games\MO2 FNV\overwrite\NVSE\plugins\OhMyShoulder_ShaderDump\SKIN2001.vso.bin`). D3DX disassembly confirms it is `vs_3_0`, declares 12 temp registers implicitly through its current usage, uses c44-c97 for the 18-bone palette, and spends about 104 instruction slots. The shader has four repeated indexed three-row bone reads for tangent, binormal, normal, then position. Position LBS is assembled in `r0.xyz` immediately before the model-view-projection `dp4`s.

The D3D9 HLSL source is `SkinningDQS.hlsl`; it compiles with the Windows SDK x86 `fxc` to vs_3_0 at about 288 instruction slots. Embedded bytecode is in `SkinningDqsBytecode.h`. c44-c97 remain the vanilla partition-local matrix palette; after vanilla constants are set, the plugin reads those 18 matrices back and derives matching DQs. c98.x is blend strength, and c100 onward stores 3 float4s per bone (real, dual, scale/valid metadata). The install log marks the fivefold position-delta diagnostic build. A bounded upload log also samples the currently bound D3D9 vertex-shader handle and reports whether it matches the replacement; a positive match confirms binding, while a mismatch at this hook point may precede the later bind. Press `\\` / `|` (physical scan code `0x2B` mapped through the active Windows keyboard layout plus `VK_OEM_5`) to toggle vertex diagnostics: valid vertices show red with brightness proportional to the LBS-to-DQS position delta; blue marks vertices falling back due to invalid transforms. Debug mode also exaggerates valid DQS-minus-LBS displacement fivefold so the test remains visible if the pixel shader ignores COLOR0. The log confirms c99.x readback when debug mode is enabled. The plugin has not been built or run with this logging change; check for `DQ palette upload #1 confirmed` before treating upload as verified.
## Build status

The latest game log (2027-01-01 14:34) confirms `GetVertexShaderConstantF(c44, 54)` and DQ uploads for the patched SKIN2001 handle: 18/18 transforms valid, c98 plus c100-c153 uploaded, no reported failures. The accompanying raised-arms screenshot looks anatomically smooth, but it has no same-pose vanilla comparison, so visual benefit remains undetermined.

Latest log (15:37) confirms the DQS replacement handle is actually bound during palette updates (`replacementBound=1` for all eight logged calls), and diagnostic mode is ON with `c99.x=1.0`. The user still reports no visible diagnostic deformation; next isolate shader execution with a known constant position offset while debug is on, then assess whether DQS-LBS delta is near zero.

The user-built capture DLL and identity replacement ran successfully. DQS HLSL compiled to embedded vs_3_0 bytecode, but the plugin has not been built or run with it. The user builds the DLL themselves.