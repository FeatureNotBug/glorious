# CC0 1.0 Default Humanoid VRM Avatars

These bundled `.vrm` avatars are verified **CC0 1.0 Universal (Public Domain Dedication)**
official **VRoid Studio** humanoid sample models by **pixiv Inc.**, archived in
[madjin/vrm-samples](https://github.com/madjin/vrm-samples) (see official pixiv VRoid Studio
sample model license notice:
[VRoid Studio sample model conditions of use](https://vroid.pixiv.help/hc/en-us/articles/4402614652569-Do-VRoid-Studio-s-sample-models-come-with-conditions-of-use-)):

| File | Character / Title | Author | License (Project & VRM Meta) | Size | Mesh / Rig Stats | Source URL |
|---|---|---|---|---|---|---|
| `vita.vrm` | Vita (`AvatarSample_F`) | pixiv Inc. (VRoid Studio) | CC0 1.0 (`CC0`) | 6.31 MiB (6.61 MB) | 26,130 tris, 18,681 verts, 155 skin joints, 80 SpringBone joints, 16 MToon materials, 28 PNG textures, 15 expressions | `https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/Vita.vrm` |
| `shino.vrm` | Sendagaya Shino | pixiv Inc. (VRoid Studio) | CC0 1.0 (`CC0`) | 6.74 MiB (7.07 MB) | 31,211 tris, 22,967 verts, 148 skin joints, 79 SpringBone joints, 17 MToon materials, 30 PNG textures, 15 expressions | `https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/Sendagaya_Shino.vrm` |
| `kai.vrm` | Kai (`HairSample_Male`) | pixiv Inc. (VRoid Studio) | CC0 1.0 (`CC0`) | 6.74 MiB (7.07 MB) | 24,858 tris, 18,145 verts, 91 skin joints, 22 SpringBone joints, 14 MToon materials, 25 PNG textures, 14 expressions | `https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/HairSample_Male.vrm` |

## Notes

- Each file's embedded glTF `extensions.VRM.meta.licenseName` is `"CC0"` with
  `allowedUserName: "Everyone"` and `commercialUssageName: "Allow"`.
- Under CC0 1.0, oversized embedded 2048x2048 PNG textures were web-optimized to `<=1024px`
  (normal/matcap maps to `<=512px`, embedded thumbnail to `256x256`) with full RGBA alpha
  channels preserved losslessly, while keeping all geometry, skins, humanoid rigs, morph
  targets, MToon materials, and SpringBone physics bit-identical.
- Users may freely load any custom `.vrm` 0.x or 1.0 avatar via `--vrm <path.vrm>` on
  desktop or drag-and-drop in the web app.
