#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Native
{
    struct Method { uintptr_t rva; const char* bytes; };

    // Native Unity C++ object layout and serialized MonoTeamBtn offset verified on both 7.3 builds.
    namespace Unity73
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
    // SHA256: b77b586ddc5d69ec7f1f70db3c44dcf18fe2a59842f7277427215a4c99f7645e
    inline constexpr Profile CN73{
        L"YuanShen.exe", 0x6B0FE040, 0x164BE000,
        {0x4D37D0, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 26 94 FF FF 48 85 C0 74 15 48"}, // SetLocalPosition
        {0x14C13930, "48 85 C9 0F 85 D7 FC 87 EB 31 C0 C3 0F 1F 40 00 55 41 57 41 56 41 54 56 57 53 48 83 EC 70 48 8D"}, // StringNew
        {0x4CA590, "40 53 48 83 EC 50 48 89 4C 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 76 E5 B6 00 48 8B 08 48 85 C9"}, // FindObject
        {0x4CABC0, "40 53 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 43 DF B6 00 48 85 DB"}, // ComponentByName
        {0xFC1470, "48 83 EC 28 8B D1 48 8B 0D 63 73 66 04 48 85 C9 75 14 33 D2 48 8D 4C 24 38 E8 82 E3 07 00 48 8B"}, // FromId
        {0x4CF520, "48 89 5C 24 18 57 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 DF 95 B6"}, // FindTransform
        {0x4CE810, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 E6 E3 FF FF 48 85 C0 74 26 48"}, // ReadScale
        {0x4CE860, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 96 E3 FF FF 48 85 C0 74 26 48"}, // ReadLocalPosition
        {0x4CE7C0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 28 E8 36 E4 FF FF 48 85 C0 74 1E 48"}, // ReadRotation
        {0x4CE780, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 76 E4 FF FF 48 85 C0 74 15 48"}, // SetScale
        {0x4CEEB0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B D9 48 85 C9 74 4A E8 41 DD FF FF 48"}, // ReadPosition
        {0x4CF660, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B F2 48 8B D9 48 85 C9 0F 84 96 00 00 00 E8 8D"}, // SetPosition
        {0x4CE8B0, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 23 E8 46 E3 FF FF 48 85 C0 74 19 48"}, // ReadRect
        {0x151CA8A0, "C6 81 30 01 00 00 01 C3"}, // MaskSetParamsDirty
        {0x151CCA00, "41 57 41 56 56 57 55 53 48 83 EC 28 48 89 CE C6 81 50 01 00 00 00 80 B9 30 01 00 00 00 75 23 48"}, // MaskRebuild
        {0x151B1BD0, "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 08 01 00 00 48 8D AC 24 80 00 00 00 48 C7 45 78 FE"}, // RectMaskPerformClipping
        {0x151873F0, "48 8B 05 99 64 56 F0 48 8B 80 B0 16 00 00 48 85 C0 74 0F 4C 8B 40 18 48 8B 50 28 48 8B 48 40 49"}, // WillRender
        {0xEB6FE30, "56 57 53 48 83 EC 20 48 89 CE 80 3D B1 72 AE F6 01 0F 84 0B 02 00 00 48 8B 56 50 48 8B 4E 60 48"}, // MainAwake
        {0x151A8FF0, "56 57 48 83 EC 28 48 89 CE E8 12 FB FF FF 48 8B 4E 48 48 85 C9 74 72 48 83 79 10 00 74 6B 48 89"}, // GraphicEnable
        {0x151A90D0, "56 48 83 EC 20 48 89 CE 48 8B 01 31 D2 FF 90 C8 01 00 00 80 7E 79 01 74 3A 80 7E 7A 01 74 48 B9"}, // GraphicLightActivate
        {0x9897370, "56 48 83 EC 20 48 89 CE 80 3D 98 59 E4 FB 01 74 3D 48 89 F1 E8 67 00 00 00 48 8B 4E 20 48 85 C9"}, // EffectEnable
        {0x9897880, "56 57 53 48 83 EC 40 80 3D 91 54 E4 FB 01 0F 84 FA 00 00 00 48 8B 41 18 49 89 D0 49 09 C0 74 15"}, // EffectSetObject
        {0x98979D0, "56 57 53 48 83 EC 20 89 D3 48 89 CA 80 3D 3D 53 E4 FB 01 74 53 48 8B 42 20 48 85 C0 74 42 48 83"}, // EffectPlay
        {0xF867570, "41 57 41 56 41 55 41 54 56 57 53 48 81 EC A0 00 00 00 0F 29 B4 24 90 00 00 00 48 89 CE 80 3D AD"}, // FeatureEffectMount
        {0xB2E21D0, "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC E8 01 00 00 40 8A AC 24 50 02 00 00 31 C0 89 44 24"}, // PrefabInstance
        {0x987B580, "56 57 48 83 EC 28 80 3D 3F E9 E0 FB 01 74 1B 8B 81 D0 00 00 00 83 C0 FE 83 F8 04 76 39 80 79 68"}, // QuestEnable
        {0xB2B9E60, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 25 0A 43 FA 01 74 5B 48 8B 4A 20 45 85 C0 79 76 48 85 C9"}, // InteeDialogAdd
        {0xB2BB860, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 3A F0 42 FA 01 74 5B 48 8B 4A 28 45 85 C0 79 76 48 85 C9"}, // InteePickupAdd
        {0xFCFDD20, "41 57 41 56 56 57 55 53 48 81 EC 48 01 00 00 48 89 CE 0F 57 C0 0F 29 84 24 00 01 00 00 0F 29 84"}, // QuestOwnerReady
        {0xB2BAD40, "56 57 53 48 83 EC 20 48 89 CE 80 3D 54 FB 42 FA 01 0F 84 33 01 00 00 48 8B 46 50 48 85 C0 0F 84"}, // InteeKeyRefresh
        {0xB2B9F30, "56 48 83 EC 30 48 89 CE 80 3D 59 09 43 FA 01 74 64 48 8B 4E 68 48 85 C9 74 54 48 83 79 10 00 74"}, // InteeSwitchKeyRefresh
        {0x151B8D70, "56 48 83 EC 20 48 8B 05 14 4B 53 F0 48 8B 80 80 23 00 00 48 85 C0 74 06 48 83 C4 20 5E C3 48 8B"}, // CanvasRegistry
        {0x1519CED0, "56 57 48 83 EC 28 48 8B 05 B3 09 55 F0 48 8B 80 E0 1D 00 00 48 85 C0 74 07 48 83 C4 28 5F 5E C3"}, // ClipRegistry
        {0x8B10A40, "56 57 48 83 EC 28 49 89 D0 48 89 CE 80 3D 63 CF B6 FC 01 0F 84 B7 00 00 00 4D 85 C0 0F 84 D6 00"}, // QuestContextInit
        0x18,0x38,
        {0x151CB100, "56 57 48 83 EC 28 48 89 CE C6 81 30 01 00 00 01 E8 8B D1 FF FF 48 8B 05 74 27 52 F0 48 8B B8 80"}, // SmoothEnable
        {0x151CB190, "56 48 83 EC 20 48 89 CE E8 03 D1 FF FF 48 89 F1 48 83 C4 20 5E E9 36 FF FE FF 66 0F 1F 44 00 00"}, // SmoothDisable
        {0x151CB280, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 80 B5 30 EB"}, // SmoothParent
        {0x151CB1B0, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 50 B6 30 EB"}, // SmoothCanvas
        {0x151B17D0, "56 48 83 EC 20 48 89 CE C6 41 30 01 E8 CF B7 FE FF 48 89 F1 48 83 C4 20 5E E9 A2 68 01 00 66 90"}, // RectEnable
        {0x151B17F0, "56 48 83 EC 20 48 89 CE 48 8B 49 28 48 85 C9 74 31 31 D2 E8 D8 42 85 FC 48 8B 4E 38 48 85 C9 74"}, // RectDisable
        {0x151B1FF0, "C6 41 30 01 C3 66 66 2E 0F 1F 84 00 00 00 00 00 48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00"}, // RectParent
        {0x151B2000, "48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00 48 83 EC 28 48 85 C9 74 09 48 83 C4 28 E9 0E 0F"}, // RectCanvas
        {0x11387B0, "44 89 44 24 18 55 53 41 55 41 56 41 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 41 8B D8 4C"}, // TransformSetParent
        {0xD1DCA0, "F3 0F 10 1A F3 0F 10 41 48 0F 2E C3 7A 29 75 27 F3 0F 10 41 4C 0F 2E 42 04 7A 1C 75 1A F3 0F 10"}, // CanvasRendererSetColor
        {0xD1D1A0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 33 D2"}, // CanvasRendererClear
        {0x1310970, "40 53 48 83 EC 20 80 B9 24 03 00 00 00 48 8B D9 74 28 80 B9 25 03 00 00 00 74 1F 48 8B 49 40 48"}, // RendererUpdate
        {0x153D1D0, "40 53 48 83 EC 20 0F B6 81 F8 01 00 00 48 8B D9 3C FF 75 57 80 B9 F6 01 00 00 00 74 0E 8B 41 0C"}, // GameObjectIsActive
        {0x6F60B50, "55 41 57 41 56 41 54 56 57 53 48 83 EC 40 48 8D 6C 24 40 48 C7 45 F0 FE FF FF FF 48 89 CE 80 3D A3 F3 AA FE 00 0F 84 E6"}, // TypeFromName
        {0x150D0720, "48 83 EC 38 44 88 44 24 20 48 C7 44 24 30 00 00 00 00 C6 44 24 28 00 45 31 C0 41 B1 01 E8 FE A4 3F EB 90 48 83 C4 38 C3"}, // DrawingComponentsInChildren
        {0x4C9B60, "48 89 5C 24 10 57 48 83 EC 50 48 8B F9 48 85 D2 75 04 33 DB EB 0B 48 8B CA E8 F2 D7 FE FF 48 8B"}, // ComponentOfType
        {0x1032940, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F9 33 F6 48 8B 0D 85 5E 5F 04 48 8B DA 48 85"}, // MonoBehaviourGetScriptName
        {0x158FA60, "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 9F FB 09 04 8B DA 48 8B F9 48 85 C0 75 35 48 8B 0D 8E 51"}, // UnityFree
        {0x4C09B0, "48 8B 41 70 C3"}, // ClassName
        {0x4C09C0, "8B 81 B0 00 00 00 48 85 C0 74 0B 48 8B 0D 5E D4 59 05 48 03 01 C3 31 C0 C3"}, // ClassParent
    };

    // SHA256: c4710d789c15879e99c9239d96ed2b8f78fe4d500bfac5e626e50dc63de8b7dc
    inline constexpr Profile OS73{
        L"GenshinImpact.exe", 0x6B0FEFC5, 0x164CB000,
        {0x4D1000, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 F6 38 FF FF 48 85 C0 74 15 48"}, // SetLocalPosition
        {0x14C230A0, "48 85 C9 0F 85 A7 85 86 EB 31 C0 C3 0F 1F 40 00 55 41 57 41 56 41 54 56 57 53 48 83 EC 70 48 8D"}, // StringNew
        {0x4C2260, "40 53 48 83 EC 50 48 89 4C 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 E6 E6 B6 00 48 8B 08 48 85 C9"}, // FindObject
        {0x4C2890, "40 53 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 B3 E0 B6 00 48 85 DB"}, // ComponentByName
        {0xFB92B0, "48 83 EC 28 8B D1 48 8B 0D E3 84 66 04 48 85 C9 75 14 33 D2 48 8D 4C 24 38 E8 82 E3 07 00 48 8B"}, // FromId
        {0x4C7220, "48 89 5C 24 18 57 48 83 EC 50 48 8B D9 48 89 54 24 60 48 8D 54 24 20 48 8D 4C 24 60 E8 1F 97 B6"}, // FindTransform
        {0x4C6510, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 E6 E3 FF FF 48 85 C0 74 26 48"}, // ReadScale
        {0x4C6560, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 30 E8 96 E3 FF FF 48 85 C0 74 26 48"}, // ReadLocalPosition
        {0x4C64C0, "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 48 8B D9 48 85 C9 74 28 E8 36 E4 FF FF 48 85 C0 74 1E 48"}, // ReadRotation
        {0x4C6480, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 1F E8 76 E4 FF FF 48 85 C0 74 15 48"}, // SetScale
        {0x4C6BB0, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F2 48 8B D9 48 85 C9 74 4A E8 41 DD FF FF 48"}, // ReadPosition
        {0x4C7360, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B F2 48 8B D9 48 85 C9 0F 84 96 00 00 00 E8 8D"}, // SetPosition
        {0x4C65B0, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 48 85 C9 74 23 E8 46 E3 FF FF 48 85 C0 74 19 48"}, // ReadRect
        {0x151D7AE0, "C6 81 30 01 00 00 01 C3"}, // MaskSetParamsDirty
        {0x151D9C40, "41 57 41 56 56 57 55 53 48 83 EC 28 48 89 CE C6 81 50 01 00 00 00 80 B9 30 01 00 00 00 75 23 48"}, // MaskRebuild
        {0x151BEE30, "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 08 01 00 00 48 8D AC 24 80 00 00 00 48 C7 45 78 FE"}, // RectMaskPerformClipping
        {0x15194600, "48 8B 05 49 22 55 F0 48 8B 80 A0 13 00 00 48 85 C0 74 0F 4C 8B 40 18 48 8B 50 28 48 8B 48 40 49"}, // WillRender
        {0xEB661A0, "56 57 53 48 83 EC 20 48 89 CE 80 3D DB E8 B7 F6 01 0F 84 0B 02 00 00 48 8B 56 50 48 8B 4E 60 48"}, // MainAwake
        {0x151B6220, "56 57 48 83 EC 28 48 89 CE E8 12 FB FF FF 48 8B 4E 48 48 85 C9 74 72 48 83 79 10 00 74 6B 48 89"}, // GraphicEnable
        {0x151B6300, "56 48 83 EC 20 48 89 CE 48 8B 01 31 D2 FF 90 C8 01 00 00 80 7E 79 01 74 3A 80 7E 7A 01 74 48 B9"}, // GraphicLightActivate
        {0x9895410, "56 48 83 EC 20 48 89 CE 80 3D 58 0C DF FB 01 74 3D 48 89 F1 E8 A7 F8 FF FF 48 8B 4E 20 48 85 C9"}, // EffectEnable
        {0x98950D0, "56 57 53 48 83 EC 40 80 3D 94 0F DF FB 01 0F 84 FA 00 00 00 48 8B 41 18 49 89 D0 49 09 C0 74 15"}, // EffectSetObject
        {0x98952D0, "56 57 53 48 83 EC 20 89 D3 48 89 CA 80 3D 91 0D DF FB 01 74 53 48 8B 42 20 48 85 C0 74 42 48 83"}, // EffectPlay
        {0xF8581F0, "41 57 41 56 41 55 41 54 56 57 53 48 81 EC A0 00 00 00 0F 29 B4 24 90 00 00 00 48 89 CE 80 3D 22"}, // FeatureEffectMount
        {0xB2DA740, "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC E8 01 00 00 40 8A AC 24 50 02 00 00 31 C0 89 44 24"}, // PrefabInstance
        {0x9878750, "56 57 48 83 EC 28 80 3D D3 A6 DE FB 01 74 1B 8B 81 D0 00 00 00 83 C0 FE 83 F8 04 76 39 80 79 68"}, // QuestEnable
        {0xB2B1800, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 31 68 39 FA 01 74 5B 48 8B 4A 20 45 85 C0 79 76 48 85 C9"}, // InteeDialogAdd
        {0xB2B18E0, "56 48 83 EC 20 41 89 D0 48 89 CA 80 3D 53 67 39 FA 01 74 5B 48 8B 4A 28 45 85 C0 79 76 48 85 C9"}, // InteePickupAdd
        {0xFCF18F0, "41 57 41 56 56 57 55 53 48 81 EC 48 01 00 00 48 89 CE 0F 57 C0 0F 29 84 24 00 01 00 00 0F 29 84"}, // QuestOwnerReady
        {0xB2B15C0, "56 57 53 48 83 EC 20 48 89 CE 80 3D 71 6A 39 FA 01 0F 84 33 01 00 00 48 8B 46 50 48 85 C0 0F 84"}, // InteeKeyRefresh
        {0xB2B0740, "56 48 83 EC 30 48 89 CE 80 3D E9 78 39 FA 01 74 64 48 8B 4E 68 48 85 C9 74 54 48 83 79 10 00 74"}, // InteeSwitchKeyRefresh
        {0x151C5FD0, "56 48 83 EC 20 48 8B 05 74 08 52 F0 48 8B 80 20 24 00 00 48 85 C0 74 06 48 83 C4 20 5E C3 48 8B"}, // CanvasRegistry
        {0x151AA0D0, "56 57 48 83 EC 28 48 8B 05 73 C7 53 F0 48 8B 80 90 20 00 00 48 85 C0 74 07 48 83 C4 28 5F 5E C3"}, // ClipRegistry
        {0x8B11440, "56 57 48 83 EC 28 49 89 D0 48 89 CE 80 3D 67 5E BB FC 01 0F 84 B7 00 00 00 4D 85 C0 0F 84 D6 00"}, // QuestContextInit
        0x28,0x40,
        {0x151D8340, "56 57 48 83 EC 28 48 89 CE C6 81 30 01 00 00 01 E8 8B D1 FF FF 48 8B 05 F4 E4 50 F0 48 8B B8 20"}, // SmoothEnable
        {0x151D83D0, "56 48 83 EC 20 48 89 CE E8 03 D1 FF FF 48 89 F1 48 83 C4 20 5E E9 36 FF FE FF 66 0F 1F 44 00 00"}, // SmoothDisable
        {0x151D84C0, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 D0 9C 2F EB"}, // SmoothParent
        {0x151D83F0, "56 57 48 83 EC 28 48 89 CE 48 8B B9 38 01 00 00 48 C7 81 38 01 00 00 00 00 00 00 E8 A0 9D 2F EB"}, // SmoothCanvas
        {0x151BEA30, "56 48 83 EC 20 48 89 CE C6 41 30 01 E8 6F B7 FE FF 48 89 F1 48 83 C4 20 5E E9 82 68 01 00 66 90"}, // RectEnable
        {0x151BEA50, "56 48 83 EC 20 48 89 CE 48 8B 49 28 48 85 C9 74 31 31 D2 E8 68 14 84 FC 48 8B 4E 38 48 85 C9 74"}, // RectDisable
        {0x151BF250, "C6 41 30 01 C3 66 66 2E 0F 1F 84 00 00 00 00 00 48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00"}, // RectParent
        {0x151BF260, "48 C7 41 58 00 00 00 00 C6 41 30 01 C3 0F 1F 00 48 83 EC 28 48 85 C9 74 09 48 83 C4 28 E9 EE 11"}, // RectCanvas
        {0x11305F0, "44 89 44 24 18 55 53 41 55 41 56 41 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 41 8B D8 4C"}, // TransformSetParent
        {0xD15AE0, "F3 0F 10 1A F3 0F 10 41 48 0F 2E C3 7A 29 75 27 F3 0F 10 41 4C 0F 2E 42 04 7A 1C 75 1A F3 0F 10"}, // CanvasRendererSetColor
        {0xD14FE0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 33 D2"}, // CanvasRendererClear
        {0x13087B0, "40 53 48 83 EC 20 80 B9 24 03 00 00 00 48 8B D9 74 28 80 B9 25 03 00 00 00 74 1F 48 8B 49 40 48"}, // RendererUpdate
        {0x1535010, "40 53 48 83 EC 20 0F B6 81 F8 01 00 00 48 8B D9 3C FF 75 57 80 B9 F6 01 00 00 00 74 0E 8B 41 0C"}, // GameObjectIsActive
        {0x6F5EC60, "55 41 57 41 56 41 54 56 57 53 48 83 EC 40 48 8D 6C 24 40 48 C7 45 F0 FE FF FF FF 48 89 CE 80 3D 70 A5 AA FE 00 0F 84 E6"}, // TypeFromName
        {0x150DDCA0, "48 83 EC 38 44 88 44 24 20 48 C7 44 24 30 00 00 00 00 C6 44 24 28 00 45 31 C0 41 B1 01 E8 4E 4C 3E EB 90 48 83 C4 38 C3"}, // DrawingComponentsInChildren
        {0x4C1830, "48 89 5C 24 10 57 48 83 EC 50 48 8B F9 48 85 D2 75 04 33 DB EB 0B 48 8B CA E8 32 B7 FE FF 48 8B"}, // ComponentOfType
        {0x102A780, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F9 33 F6 48 8B 0D 05 70 5F 04 48 8B DA 48 85"}, // MonoBehaviourGetScriptName
        {0x15878A0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 1F 0D 0A 04 8B DA 48 8B F9 48 85 C0 75 35 48 8B 0D 4E 63"}, // UnityFree
        {0x4B81F0, "48 8B 41 58 C3"}, // ClassName
        {0x4B8200, "8B 81 B0 00 00 00 48 85 C0 74 0B 48 8B 0D 1E EC 59 05 48 03 01 C3 31 C0 C3"}, // ClassParent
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
        constexpr const Profile* profiles[]{&CN73, &OS73};
        for (const auto* profile : profiles)
            if (SameExecutable(executableName, profile->executableName)) return profile;
        return nullptr;
    }
}
