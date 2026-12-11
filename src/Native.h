#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Native
{
    struct Method { uintptr_t rva; const char* bytes; };

    // Native Unity C++ object layout and serialized MonoTeamBtn offset verified on both 7.2 builds.
    namespace Unity72
    {
        constexpr size_t ManagedCachedPtr = 0x10;
        constexpr size_t ObjectInstanceId = 0x08;
        constexpr size_t ComponentGameObject = 0x40;
        constexpr size_t GameObjectComponents = 0x40;
        constexpr size_t GameObjectComponentCount = 0x48;
        constexpr size_t GameObjectActiveSelf = 0x1F6;
        constexpr size_t GameObjectActiveCached = 0x1F8;
        constexpr size_t GameObjectName = 0x208;
        constexpr size_t TransformChildren = 0x80;
        constexpr size_t TransformChildCount = 0x90;
        constexpr size_t TransformParent = 0xA0;
        constexpr size_t CanvasRendererColor = 0x48;
        constexpr size_t RendererSceneHandle = 0x2FC;
        constexpr size_t RendererEnabled = 0x324;
        constexpr size_t MonoBehaviourScriptingClass = 0x80;
        constexpr size_t TeamPcGroup = 0x150;
    }

    struct Profile
    {
        const wchar_t* executableName;
        uint32_t timestamp, imageSize;
        Method SetLocalPosition;
        Method StringNew;
        Method FindObject;
        Method ComponentByName;
        Method FromId;
        Method FindTransform;
        Method ReadScale;
        Method ReadLocalPosition;
        Method ReadRotation;
        Method SetScale;
        Method ReadPosition;
        Method SetPosition;
        Method ReadRect;
        Method MaskSetParamsDirty;
        Method MaskRebuild;
        Method RectMaskPerformClipping;
        Method WillRender;
        Method MainAwake;
        Method GraphicEnable;
        Method GraphicLightActivate;
        Method EffectEnable;
        Method EffectSetObject;
        Method EffectPlay;
        Method FeatureEffectMount;
        Method PrefabInstance;
        Method QuestEnable;
        Method InteeDialogAdd;
        Method InteePickupAdd;
        Method QuestOwnerReady;
        Method InteeKeyRefresh;
        Method InteeSwitchKeyRefresh;
        Method CanvasRegistry;
        Method ClipRegistry;
        Method QuestContextInit;
        size_t questOwnerField,questContextField;
        Method SmoothEnable;
        Method SmoothDisable;
        Method SmoothParent;
        Method SmoothCanvas;
        Method RectEnable;
        Method RectDisable;
        Method RectParent;
        Method RectCanvas;
        Method TransformSetParent;
        Method CanvasRendererSetColor;
        Method CanvasRendererClear;
        Method RendererUpdate;
        Method GameObjectIsActive;
        Method TypeFromName, DrawingComponentsInChildren, ComponentOfType;
        Method MonoBehaviourGetScriptName, UnityFree, ClassName, ClassParent;

        constexpr bool MatchesFingerprint(uint32_t actualTimestamp, uint32_t actualImageSize) const
        {
            return timestamp == actualTimestamp && imageSize == actualImageSize;
        }
    };

    // The Unity icalls use the E9 destination and its output-buffer ABI.
    // SHA256: 8b014f64b5dc12fbc476e0c362b053abfdd7a1378cd282e4ad81057621dbd6b5
    inline constexpr Profile CN72{
        L"YuanShen.exe", 0x6AD886FB, 0x1B65F000,
        {0x1447C10, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 36 42 01 00 48 85 C0 74 15 48"}, // SetLocalPosition
        {0x19C21C90, "56 48 83 EC 20 48 85 C9 74 17 48 89 CE E8 3E 4B 09 E8 48 89 F1 89 C2 48 83 C4 20 5E E9 3F DF 90"}, // StringNew
        {0x1464800, "40 53 48 83 EC 50 48 89 4C 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 96 E8 06 00 48 8B 08 48 85 C9"}, // FindObject
        {0x1463870, "40 53 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 23 F8 06 00 48 85 DB"}, // ComponentByName
        {0x1449F50, "48 83 EC 28 8B D1 48 8B 0D 73 FC 35 04 48 85 C9 75 14 33 D2 48 8D 4C 24 38 E8 22 00 09 00 48 8B"}, // FromId
        {0x1448CE0, "48 89 5C 24 18 57 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 AF A3 08"}, // FindTransform
        {0x1447DA0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 A6 40 01 00 48 85 C0 74 26 48"}, // ReadScale
        {0x1447BC0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 86 42 01 00 48 85 C0 74 26 48"}, // ReadLocalPosition
        {0x1447D00, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 28 E8 46 41 01 00 48 85 C0 74 1E 48"}, // ReadRotation
        {0x1448040, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 06 3E 01 00 48 85 C0 74 15 48"}, // SetScale
        {0x1454EC0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B D9 48 85 C9 74 4A E8 81 6F 00 00 48"}, // ReadPosition
        {0x1454F30, "48 89 5C 24 10 57 48 83 EC 20 F3 0F 10 02 48 8B D9 F3 0F 10 4A 04 F3 0F 11 44 24 30 F3 0F 11 4C"}, // SetPosition
        {0x1454C90, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 23 E8 B6 71 00 00 48 85 C0 74 19 48"}, // ReadRect
        {0x1A3358A0, "C6 81 30 01 00 00 01 C3"}, // MaskSetParamsDirty
        {0x1A337CD0, "56 53 48 83 EC 28 48 89 CE C6 81 50 01 00 00 00 80 B9 30 01 00 00 00 75 35 48 8B 4E 70 48 85 C9"}, // MaskRebuild
        {0x1A3192D0, "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 18 01 00 00 48 8D AC 24 80 00 00 00 44 0F 29 A5 80"}, // RectMaskPerformClipping
        {0x1A2EE4C0, "48 8B 05 39 D1 57 EB 48 8B 80 50 12 00 00 48 85 C0 74 0F 4C 8B 40 18 48 8B 50 28 48 8B 48 40 49"}, // WillRender
        {0x125EE4D0, "56 57 53 48 83 EC 20 48 89 CE 80 3D 64 F6 25 F3 00 0F 85 A1 01 00 00 48 8B 7E 50 48 8B 5E 60 48"}, // MainAwake
        {0x1A310ED0, "56 57 48 83 EC 28 48 89 CE E8 02 FB FF FF 48 8B 4E 48 48 85 C9 74 07 48 83 79 10 00 75 0C 48 89"}, // GraphicEnable
        {0x1A310FC0, "56 48 83 EC 20 48 89 CE 48 8B 01 31 D2 FF 90 C8 01 00 00 80 7E 79 00 74 12 48 8B 06 48 89 F1 31"}, // GraphicLightActivate
        {0xABF5060, "56 48 83 EC 20 48 89 CE 80 3D 4B 87 C4 FA 00 75 3B 48 89 F1 E8 B7 FE FF FF 48 8B 4E 20 48 85 C9"}, // EffectEnable
        {0xABF5210, "56 57 53 48 83 EC 40 48 89 D7 48 89 CE 80 3D 9A 85 C4 FA 00 0F 85 0E 01 00 00 48 8B 46 18 48 89"}, // EffectSetObject
        {0xABF5610, "56 57 53 48 83 EC 20 89 D3 48 89 CA 80 3D 9F 81 C4 FA 00 75 63 48 8B 42 20 48 85 C0 74 48 48 83"}, // EffectPlay
        {0x9F29D80, "41 56 56 57 55 53 48 81 EC A0 00 00 00 0F 29 B4 24 90 00 00 00 48 89 CE 80 3D 98 4E 91 FB 00 0F"}, // FeatureEffectMount
        {0xCF4E5D0, "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 68 01 00 00 4D 89 CD 4D 89 C1 41 89 D0 48 89 CA C7"}, // PrefabInstance
        {0xABC9AC0, "56 57 48 83 EC 28 48 89 CE 80 3D 88 85 C3 FA 00 0F 85 33 01 00 00 8B 86 D0 00 00 00 83 C0 FE 83"}, // QuestEnable
        {0xCF18CA0, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 56 73 92 F8 00 75 76 48 8B 4A 20 45 85 C0 78 26 48 85 C9"}, // InteeDialogAdd
        {0xCF19350, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D AE 6C 92 F8 00 75 76 48 8B 4A 28 45 85 C0 78 26 48 85 C9"}, // InteePickupAdd
        {0xAF1BF40, "41 57 41 56 41 54 56 57 55 53 48 81 EC 60 01 00 00 48 89 CE 0F 57 C0 0F 29 84 24 50 01 00 00 0F"}, // QuestOwnerReady
        {0xCF18340, "41 56 56 57 53 48 83 EC 28 48 89 CE 80 3D B1 7C 92 F8 00 0F 85 1A 02 00 00 48 8B 46 50 48 85 C0"}, // InteeKeyRefresh
        {0xCF18ED0, "56 57 53 48 83 EC 30 48 89 CF 80 3D 35 71 92 F8 00 0F 85 BF 00 00 00 48 8B 77 68 48 85 F6 74 64"}, // InteeSwitchKeyRefresh
        {0x1A3212E0, "56 48 83 EC 20 48 8B 05 14 A3 54 EB 48 8B B0 10 1E 00 00 48 85 F6 75 25 48 8B 0D 91 77 56 EB E8"}, // CanvasRegistry
        {0x1A302620, "56 57 48 83 EC 28 48 8B 05 D3 8F 56 EB 48 8B B0 00 1A 00 00 48 85 F6 75 3F 48 8B 0D 70 60 58 EB"}, // ClipRegistry
        {0x9988760, "56 57 48 83 EC 28 49 89 D0 48 89 CE 80 3D 78 08 EA FB 00 0F 85 A8 00 00 00 4D 85 C0 0F 84 C7 00"}, // QuestContextInit
        0x18,0x38,
        {0x1A335F40, "56 57 48 83 EC 28 48 89 CE C6 81 30 01 00 00 01 E8 7B CB FF FF 48 8B 05 A4 56 53 EB 48 8B B8 10"}, // SmoothEnable
        {0x1A335FD0, "56 57 48 83 EC 28 48 89 CE E8 F2 CA FF FF 48 8B 05 1B 56 53 EB 48 8B B8 10 1E 00 00 48 85 FF 75"}, // SmoothDisable
        {0x1A336150, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 D0 FF 12 E7"}, // SmoothParent
        {0x1A336050, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 D0 00 13 E7"}, // SmoothCanvas
        {0x1A318D60, "56 57 53 48 83 EC 20 48 89 CE C6 41 30 01 48 8B 05 8B 28 55 EB 48 8B B8 00 1A 00 00 48 85 FF 75"}, // RectEnable
        {0x1A318DF0, "56 57 53 48 83 EC 20 48 8B 79 28 48 85 FF 0F 84 EB 00 00 00 48 89 CE 44 8B 47 30 45 85 C0 7E 38"}, // RectDisable
        {0x1A3199F0, "C6 41 30 01 C3 66 66 2E 0F 1F 84 00 00 00 00 00 48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00"}, // RectParent
        {0x1A319A00, "48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00 48 83 EC 28 48 85 C9 74 09 48 83 C4 28 E9 9E A1"}, // RectCanvas
        {0x15D5FE0, "40 55 53 41 55 41 57 48 8D 6C 24 A8 48 81 EC 58 01 00 00 4C 8B EA 41 8B D8 48 8B 91 A0 00 00 00"}, // TransformSetParent
        {0x1190230, "F3 0F 10 1A F3 0F 10 41 48 0F 2E C3 7A 29 75 27 F3 0F 10 41 4C 0F 2E 42 04 7A 1C 75 1A F3 0F 10"}, // CanvasRendererSetColor
        {0x118F790, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 D2 48 8B D9 E8 47 01 00 00 F3 0F 10 43 48 F3 0F"}, // CanvasRendererClear
        {0x17AEE20, "40 53 48 83 EC 20 80 B9 24 03 00 00 00 48 8B D9 74 28 80 B9 25 03 00 00 00 74 1F 48 8B 49 40 48"}, // RendererUpdate
        {0x19DB5D0, "40 53 48 83 EC 20 0F B6 81 F8 01 00 00 48 8B D9 3C FF 75 57 80 B9 F6 01 00 00 00 74 0E 8B 41 0C"}, // GameObjectIsActive
        {0x7204800, "55 41 57 41 56 41 54 56 57 53 48 83 EC 40 48 8D 6C 24 40 48 C7 45 F0 FE FF FF FF 49 89 CF 80 3D CC 7B 97 FE 00 0F 84 AA"}, // TypeFromName
        {0x1A20F270, "48 83 EC 38 44 88 44 24 20 48 C7 44 24 30 00 00 00 00 C6 44 24 28 00 45 31 C0 41 B1 01 E8 DE 48 25 E7 90 48 83 C4 38 C3"}, // DrawingComponentsInChildren
        {0x14636A0, "48 89 5C 24 10 57 48 83 EC 50 48 8B F9 48 85 D2 75 04 33 DB EB 0B 48 8B CA E8 72 7A 05 FF 48 8B"}, // ComponentOfType
        {0x14CCD90, "40 55 56 41 54 41 55 48 8D 6C 24 C1 48 81 EC B8 00 00 00 4C 8B E9 45 33 E4 48 8B 0D 20 CE 2D 04"}, // MonoBehaviourGetScriptName
        {0x1A2E5A0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 1F 24 D8 03 8B DA 48 8B F9 48 85 C0 75 35 48 8B 0D 1E E1"}, // UnityFree
        {0x4BB270, "48 8B 41 70 C3"}, // ClassName
        {0x4BB2C0, "8B 81 B0 00 00 00 48 85 C0 74 0B 48 8B 0D FE D7 70 05 48 03 01 C3 31 C0 C3"}, // ClassParent
    };

    // SHA256: b3001fc110b63e0e0ce24a77386e71d0eefaffaae244ea0c72645a659cb5ea6e
    inline constexpr Profile OS72{
        L"GenshinImpact.exe", 0x6AD8992C, 0x1B690000,
        {0x1448C10, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 36 42 01 00 48 85 C0 74 15 48"}, // SetLocalPosition
        {0x19C54AD0, "56 48 83 EC 20 48 85 C9 74 17 48 89 CE E8 FE 2C 06 E8 48 89 F1 89 C2 48 83 C4 20 5E E9 7F BF 8D"}, // StringNew
        {0x1465800, "40 53 48 83 EC 50 48 89 4C 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 96 E8 06 00 48 8B 08 48 85 C9"}, // FindObject
        {0x1464870, "40 53 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 23 F8 06 00 48 85 DB"}, // ComponentByName
        {0x144AF50, "48 83 EC 28 8B D1 48 8B 0D F3 EA 35 04 48 85 C9 75 14 33 D2 48 8D 4C 24 38 E8 22 00 09 00 48 8B"}, // FromId
        {0x1449CE0, "48 89 5C 24 18 57 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 AF A3 08"}, // FindTransform
        {0x1448DA0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 A6 40 01 00 48 85 C0 74 26 48"}, // ReadScale
        {0x1448BC0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 86 42 01 00 48 85 C0 74 26 48"}, // ReadLocalPosition
        {0x1448D00, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 28 E8 46 41 01 00 48 85 C0 74 1E 48"}, // ReadRotation
        {0x1449040, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 06 3E 01 00 48 85 C0 74 15 48"}, // SetScale
        {0x1455EC0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B D9 48 85 C9 74 4A E8 81 6F 00 00 48"}, // ReadPosition
        {0x1455F30, "48 89 5C 24 10 57 48 83 EC 20 F3 0F 10 02 48 8B D9 F3 0F 10 4A 04 F3 0F 11 44 24 30 F3 0F 11 4C"}, // SetPosition
        {0x1455C90, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 23 E8 B6 71 00 00 48 85 C0 74 19 48"}, // ReadRect
        {0x1A3679E0, "C6 81 30 01 00 00 01 C3"}, // MaskSetParamsDirty
        {0x1A369E10, "56 53 48 83 EC 28 48 89 CE C6 81 50 01 00 00 00 80 B9 30 01 00 00 00 75 35 48 8B 4E 70 48 85 C9"}, // MaskRebuild
        {0x1A34B3A0, "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 18 01 00 00 48 8D AC 24 80 00 00 00 44 0F 29 A5 80"}, // RectMaskPerformClipping
        {0x1A320650, "48 8B 05 29 AE 54 EB 48 8B 80 80 12 00 00 48 85 C0 74 0F 4C 8B 40 18 48 8B 50 28 48 8B 48 40 49"}, // WillRender
        {0x12601150, "56 57 53 48 83 EC 20 48 89 CE 80 3D 69 12 21 F3 00 0F 85 A1 01 00 00 48 8B 7E 50 48 8B 5E 60 48"}, // MainAwake
        {0x1A342F90, "56 57 48 83 EC 28 48 89 CE E8 02 FB FF FF 48 8B 4E 48 48 85 C9 74 07 48 83 79 10 00 75 0C 48 89"}, // GraphicEnable
        {0x1A343080, "56 48 83 EC 20 48 89 CE 48 8B 01 31 D2 FF 90 C8 01 00 00 80 7E 79 00 74 12 48 8B 06 48 89 F1 31"}, // GraphicLightActivate
        {0xABF77F0, "56 48 83 EC 20 48 89 CE 80 3D A0 68 C3 FA 00 75 3B 48 89 F1 E8 F7 F9 FF FF 48 8B 4E 20 48 85 C9"}, // EffectEnable
        {0xABF7080, "56 57 53 48 83 EC 40 48 89 D7 48 89 CE 80 3D 02 70 C3 FA 00 0F 85 0E 01 00 00 48 8B 46 18 48 89"}, // EffectSetObject
        {0xABF7740, "56 57 53 48 83 EC 20 89 D3 48 89 CA 80 3D 4B 69 C3 FA 00 75 63 48 8B 42 20 48 85 C0 74 48 48 83"}, // EffectPlay
        {0x9F2DFE0, "41 56 56 57 55 53 48 81 EC A0 00 00 00 0F 29 B4 24 90 00 00 00 48 89 CE 80 3D DE AE 8F FB 00 0F"}, // FeatureEffectMount
        {0xCF56180, "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 68 01 00 00 4D 89 CD 4D 89 C1 41 89 D0 48 89 CA C7"}, // PrefabInstance
        {0xABCEC00, "56 57 48 83 EC 28 48 89 CE 80 3D BD 18 C2 FA 00 0F 85 33 01 00 00 8B 86 D0 00 00 00 83 C0 FE 83"}, // QuestEnable
        {0xCF21000, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 25 F5 8A F8 00 75 76 48 8B 4A 20 45 85 C0 78 26 48 85 C9"}, // InteeDialogAdd
        {0xCF21380, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D AA F1 8A F8 00 75 76 48 8B 4A 28 45 85 C0 78 26 48 85 C9"}, // InteePickupAdd
        {0xAF1F070, "41 57 41 56 41 54 56 57 55 53 48 81 EC 60 01 00 00 48 89 CE 0F 57 C0 0F 29 84 24 50 01 00 00 0F"}, // QuestOwnerReady
        {0xCF20800, "41 56 56 57 53 48 83 EC 28 48 89 CE 80 3D 1E FD 8A F8 00 0F 85 1A 02 00 00 48 8B 46 50 48 85 C0"}, // InteeKeyRefresh
        {0xCF1FE50, "56 57 53 48 83 EC 30 48 89 CF 80 3D CE 06 8B F8 00 0F 85 BF 00 00 00 48 8B 77 68 48 85 F6 74 64"}, // InteeSwitchKeyRefresh
        {0x1A353440, "56 48 83 EC 20 48 8B 05 34 80 51 EB 48 8B B0 50 1E 00 00 48 85 F6 75 25 48 8B 0D 69 56 53 EB E8"}, // CanvasRegistry
        {0x1A334710, "56 57 48 83 EC 28 48 8B 05 63 6D 53 EB 48 8B B0 A0 19 00 00 48 85 F6 75 3F 48 8B 0D 88 3F 55 EB"}, // ClipRegistry
        {0x998EF60, "56 57 48 83 EC 28 49 89 D0 48 89 CE 80 3D 29 45 E9 FB 00 0F 85 A8 00 00 00 4D 85 C0 0F 84 C7 00"}, // QuestContextInit
        0x28,0x40,
        {0x1A368080, "56 57 48 83 EC 28 48 89 CE C6 81 30 01 00 00 01 E8 6B CB FF FF 48 8B 05 E4 33 50 EB 48 8B B8 50"}, // SmoothEnable
        {0x1A368110, "56 57 48 83 EC 28 48 89 CE E8 E2 CA FF FF 48 8B 05 5B 33 50 EB 48 8B B8 50 1E 00 00 48 85 FF 75"}, // SmoothDisable
        {0x1A368290, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 90 EE 0F E7"}, // SmoothParent
        {0x1A368190, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 90 EF 0F E7"}, // SmoothCanvas
        {0x1A34AE30, "56 57 53 48 83 EC 20 48 89 CE C6 41 30 01 48 8B 05 3B 06 52 EB 48 8B B8 A0 19 00 00 48 85 FF 75"}, // RectEnable
        {0x1A34AEC0, "56 57 53 48 83 EC 20 48 8B 79 28 48 85 FF 0F 84 EB 00 00 00 48 89 CE 44 8B 47 28 45 85 C0 7E 38"}, // RectDisable
        {0x1A34BAC0, "C6 41 30 01 C3 66 66 2E 0F 1F 84 00 00 00 00 00 48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00"}, // RectParent
        {0x1A34BAD0, "48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00 48 83 EC 28 48 85 C9 74 09 48 83 C4 28 E9 6E A3"}, // RectCanvas
        {0x15D6FE0, "40 55 53 41 55 41 57 48 8D 6C 24 A8 48 81 EC 58 01 00 00 4C 8B EA 41 8B D8 48 8B 91 A0 00 00 00"}, // TransformSetParent
        {0x1191230, "F3 0F 10 1A F3 0F 10 41 48 0F 2E C3 7A 29 75 27 F3 0F 10 41 4C 0F 2E 42 04 7A 1C 75 1A F3 0F 10"}, // CanvasRendererSetColor
        {0x1190790, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 D2 48 8B D9 E8 47 01 00 00 F3 0F 10 43 48 F3 0F"}, // CanvasRendererClear
        {0x17AFE20, "40 53 48 83 EC 20 80 B9 24 03 00 00 00 48 8B D9 74 28 80 B9 25 03 00 00 00 74 1F 48 8B 49 40 48"}, // RendererUpdate
        {0x19DC5D0, "40 53 48 83 EC 20 0F B6 81 F8 01 00 00 48 8B D9 3C FF 75 57 80 B9 F6 01 00 00 00 74 0E 8B 41 0C"}, // GameObjectIsActive
        {0x72040A0, "55 41 57 41 56 41 54 56 57 53 48 83 EC 40 48 8D 6C 24 40 48 C7 45 F0 FE FF FF FF 49 89 CF 80 3D 17 8A 97 FE 00 0F 84 AA"}, // TypeFromName
        {0x1A241530, "48 83 EC 38 44 88 44 24 20 48 C7 44 24 30 00 00 00 00 C6 44 24 28 00 45 31 C0 41 B1 01 E8 1E 36 22 E7 90 48 83 C4 38 C3"}, // DrawingComponentsInChildren
        {0x14646A0, "48 89 5C 24 10 57 48 83 EC 50 48 8B F9 48 85 D2 75 04 33 DB EB 0B 48 8B CA E8 12 79 05 FF 48 8B"}, // ComponentOfType
        {0x14CDD90, "40 55 56 41 54 41 55 48 8D 6C 24 C1 48 81 EC B8 00 00 00 4C 8B E9 45 33 E4 48 8B 0D A0 BC 2D 04"}, // MonoBehaviourGetScriptName
        {0x1A2F5A0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 9F 12 D8 03 8B DA 48 8B F9 48 85 C0 75 35 48 8B 0D 1E D1"}, // UnityFree
        {0x4BC100, "48 8B 81 88 00 00 00 C3"}, // ClassName
        {0x4BC150, "8B 81 A4 00 00 00 48 85 C0 74 0B 48 8B 0D 6E C9 70 05 48 03 01 C3 31 C0 C3"}, // ClassParent
    };

    constexpr wchar_t FoldAscii(wchar_t value)
    {
        return value >= L'A' && value <= L'Z' ? value + (L'a' - L'A') : value;
    }

    constexpr bool SameExecutable(std::wstring_view lhs, std::wstring_view rhs)
    {
        if (lhs.size() != rhs.size()) return false;
        for (std::size_t i = 0; i < lhs.size(); ++i)
            if (FoldAscii(lhs[i]) != FoldAscii(rhs[i])) return false;
        return true;
    }

    constexpr const Profile* FindProfile(std::wstring_view executableName)
    {
        constexpr const Profile* profiles[]{&CN72, &OS72};
        for (const auto* profile : profiles)
            if (SameExecutable(executableName, profile->executableName)) return profile;
        return nullptr;
    }
}
