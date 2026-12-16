// HUD drawing and complete-region layouts use separate per-page caches.
// Hierarchy traversal operates on Unity native C++ objects; visibility is
// enforced on demand by intercepting CanvasRenderer and Renderer updates.
#include "Engine.h"
#include "ElementPolicy.h"
#include "LayoutMath.h"
#include "Native.h"
#include "Support.h"
#include "HookSetupGuard.h"
#include "HotkeyInput.h"
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace HUD
{
    namespace
    {
        struct Color {float r,g,b,a;};
        using ObjectFn=void*(__fastcall*)(void*,void*);
        using StringFn=void*(__fastcall*)(const char*);
        using ResolveFn=void*(__fastcall*)(int,void*);
        using NamedFn=void*(__fastcall*)(void*,void*,void*);
        using BoolSet=void(__fastcall*)(void*,bool,void*);
        using V2Get=void(__fastcall*)(void*,V2*,void*);
        using V2Set=void(__fastcall*)(void*,const V2*,void*);
        using V3Get=void(__fastcall*)(void*,V3*,void*);
        using V3Set=void(__fastcall*)(void*,const V3*,void*);
        using RectGet=void(__fastcall*)(void*,Rect*,void*);
        using RotationGet=void(__fastcall*)(void*,Rotation*,void*);
        using RenderFn=void(__fastcall*)(void*);
        using AwakeFn=void(__fastcall*)(void*,void*);
        using EffectSetObjectFn=void(__fastcall*)(void*,void*,void*);
        using AddOptionFn=void*(__fastcall*)(void*,int,void*);
        using PrefabFn=void*(__fastcall*)(void*,int,void*,void*,bool,void*);
        using RegistryFn=void*(__fastcall*)(void*);
        using QuestInitFn=void(__fastcall*)(void*,void*,void*);
        using NativeSetParentFn=bool(__fastcall*)(void*,void*,int);
        using CRSetColorFn=void(__fastcall*)(void*,const Color*);
        using CRClearFn=void(__fastcall*)(void*);
        using RendererUpdateFn=void(__fastcall*)(void*);
        struct NativeComponentPair {uint32_t typeIndex;uint32_t pad;void* component;};
        struct UnityCoreString
        {
            const char* heap;
            union {uint64_t capacity;char inlineBuf[16];};
            uint64_t size;
            uint32_t label;
            uint32_t pad;
        };
        static_assert(sizeof(NativeComponentPair)==16);
        static_assert(sizeof(UnityCoreString)==0x28);
        using GameObjectIsActiveFn=bool(__fastcall*)(void*);
        using ScriptClassNameFn=void*(__fastcall*)(void*,UnityCoreString*);
        using UnityFreeFn=void(__fastcall*)(void*,uint32_t);
        using ClassNameFn=const char*(__fastcall*)(void*);
        using ClassParentFn=void*(__fastcall*)(void*);
        struct Api
        {
            NamedFn componentOfType=nullptr;
            ObjectFn typeFromName=nullptr;
            void* (__fastcall* drawingComponentsInChildren)(void*,void*,bool,void*)=nullptr;
            RegistryFn canvasRegistry=nullptr,clipRegistry=nullptr;
            GameObjectIsActiveFn gameObjectIsActive=nullptr;
            ScriptClassNameFn scriptClassName=nullptr;
            UnityFreeFn unityFree=nullptr;
            ClassNameFn className=nullptr;
            ClassParentFn classParent=nullptr;
            StringFn stringNew=nullptr;
            ObjectFn find=nullptr;
            ResolveFn resolve=nullptr;
            NamedFn component=nullptr,childPath=nullptr;
            V3Get scale=nullptr,local=nullptr;V3Set setScale=nullptr,setLocal=nullptr;
            V2Get position=nullptr;V2Set setPosition=nullptr;RectGet rect=nullptr;RotationGet rotation=nullptr;
            AwakeFn maskDirty=nullptr,maskRebuild=nullptr,rectClip=nullptr;
        } api;
        std::shared_ptr<const UI::Settings> pending=std::make_shared<UI::Settings>(),settings;
        std::string acceptedConfig;
        std::atomic<bool> ready{false},faulted{false};
        std::atomic<DWORD> uiThread{0};
        RenderFn originalRender=nullptr;
        AwakeFn originalAwake=nullptr;
        AwakeFn originalGraphicEnable=nullptr,originalGraphicLightActivate=nullptr,originalEffectEnable=nullptr,originalQuestEnable=nullptr,originalQuestOwnerReady=nullptr;
        AwakeFn originalInteeKeyRefresh=nullptr,originalInteeSwitchKeyRefresh=nullptr;
        AwakeFn originalFeatureEffectMount=nullptr;
        EffectSetObjectFn originalEffectSetObject=nullptr;
        BoolSet originalEffectPlay=nullptr;
        AddOptionFn originalDialogAdd=nullptr,originalPickupAdd=nullptr;
        QuestInitFn originalQuestContextInit=nullptr;
        size_t questOwnerField=0,questContextField=0;
        PrefabFn originalPrefabInstance=nullptr;
        NativeSetParentFn originalSetParent=nullptr;
        CRSetColorFn originalCRSetColor=nullptr;
        CRClearFn originalCRClear=nullptr;
        RendererUpdateFn originalRendererUpdate=nullptr;
        struct VisualEvent
        {
            int id;
            void* token;
            UI::Preset preset;
            const char* type=nullptr;
            bool subtree=false,gameObject=false,playback=false;
            int rowId=0;
            void* rowToken=nullptr;
            bool drawingsOnly=false;
            bool operator==(const VisualEvent& other) const
            {
                return id==other.id && token==other.token && preset==other.preset && type==other.type &&
                    subtree==other.subtree && gameObject==other.gameObject && playback==other.playback &&
                    rowId==other.rowId && rowToken==other.rowToken && drawingsOnly==other.drawingsOnly;
            }
        };
        struct VisualEventHash
        {
            size_t operator()(const VisualEvent& event) const noexcept {return std::hash<int>{}(event.rowId?event.rowId:event.id);}
        };
        constexpr size_t VisualEventBudget=512;
        std::mutex visualMutex;
        std::unordered_set<VisualEvent,VisualEventHash> visualEvents;
        std::deque<VisualEvent> visualOrder,typedVisualOrder;
        std::atomic<bool> watchVisuals{false},haveVisualEvents{false};
        std::atomic<uint32_t> watchedPresets{0};
        std::atomic<int> pendingPage{0};
        std::atomic<unsigned> commands{0};
        std::atomic<bool> holdRestoreDown{false};
        bool restoreToggled=false,restored=false,scopedLayoutsChanged=false;
        constexpr uint32_t KeyHintsMask=uint32_t{1}<<UI::KeyHints;
        constexpr uint32_t QuestTrackingMask=uint32_t{1}<<UI::QuestTracking;
        constexpr uint32_t KeyHintAreas=(uint32_t{1}<<UI::Team)|(uint32_t{1}<<UI::SkillControls);
        constexpr const char* QuestHintTypes[]={"MonoQuestTrace","MonoQuestHintText","MonoQuestHintActiveController",
            "MonoProgressGuideHint","MonoProgressGuideListedHint","MonoNearbyTrackableQuestHint","MonoHandbookQuestGuideHint","MonoReturnToQuestBtn"};
        thread_local bool applying=false;
        int rootId=0,rootTransformId=0,pageId=0;
        void* mainTransform=nullptr;
        void* mainNativeTransform=nullptr;
        void* pagesNativeTransform=nullptr;
        void* canvasNativeTransform=nullptr;
        std::unordered_set<void*> externalHudNativeRoots,directHudNativeRoots,scopedLayoutNativeRoots;
        std::unordered_set<void*> activeHudNativeRoots;
        std::unordered_set<void*> visibilityNativeRoots;
        bool checkSourcesAfterFilter=false,hasSourceRegions=false,allBindingsLoaded=false;
        // L1-cache-resident 256-byte bloom filter (2048 bits) and 64-slot direct-mapped
        // pointer cache to keep non-HUD misses (e.g. map drag) to ~2 ns with zero heap chasing.
        struct PointerBloom
        {
            std::array<uint64_t,32> bits{};
            static uint64_t Mix(const void* p) noexcept
            {
                uint64_t x=reinterpret_cast<uintptr_t>(p)>>4;
                x^=x>>30;x*=0xbf58476d1ce4e5b9ULL;
                x^=x>>27;x*=0x94d049bb133111ebULL;
                return x^(x>>31);
            }
            void Clear() noexcept {bits.fill(0);}
            void Insert(const void* p) noexcept
            {
                if(!p)return;
                const uint64_t h=Mix(p);
                const unsigned b1=static_cast<unsigned>(h&2047U);
                const unsigned b2=static_cast<unsigned>((h>>11)&2047U);
                bits[b1>>6]|=uint64_t{1}<<(b1&63U);
                bits[b2>>6]|=uint64_t{1}<<(b2&63U);
            }
            bool MayContain(const void* p) const noexcept
            {
                if(!p)return false;
                const uint64_t h=Mix(p);
                const unsigned b1=static_cast<unsigned>(h&2047U);
                const unsigned b2=static_cast<unsigned>((h>>11)&2047U);
                return ((bits[b1>>6]>>(b1&63U)) & (bits[b2>>6]>>(b2&63U)) & 1ULL)!=0;
            }
        };
        struct PointerCache64
        {
            std::array<void*,64> slots{};
            static size_t Index(const void* p) noexcept {return static_cast<size_t>(PointerBloom::Mix(p)&63U);}
            void Clear() noexcept {slots.fill(nullptr);}
            bool Contains(const void* p) const noexcept {return p && slots[Index(p)]==p;}
            void Insert(void* p) noexcept {if(p)slots[Index(p)]=p;}
        };
        PointerBloom hiddenCanvasBloom,hiddenRendererBloom,hiddenBelowBloom,maskBelowBloom,visRootBloom;
        PointerCache64 nonVisParentCache,nonHudParentCache;
        std::unordered_map<void*,std::pair<int,int>> hiddenEffectsScanned;
        std::vector<int> layoutIds;
        std::vector<int> maintainedLayouts;
        std::unordered_map<std::string,int> layoutPaths;
        std::vector<int> topRightLayoutIds;
        std::unordered_map<std::string,std::vector<int>> topRightDrawings;
        struct TopRightState {int id=0;bool active=false,visible=false;float baseX=0,parentScaleX=1;};
        std::vector<TopRightState> topRightStates;
        bool topRightAlignmentDirty=false,wasMainActive=false;
        uint32_t effectiveMask=0;
        std::vector<Region> regions;
        struct Record
        {
            int id=0,object=0,transform=0,graphic=0,anchor=0,anchorTransform=0,smoothMask=0,rectMask=0;
            int layoutSource=0;
            std::string path,kind,scopePath;Match match;
            std::vector<std::pair<int,int>> chain;
            bool registryMasks=false;
            bool renderer=false,rect=false,rectKnown=false,layoutTarget=false,layoutOnly=false,layoutRoot=false,marginRoot=false,scaleRoot=false,applyScale=false;
            Layout layout;V3 local{};V2 currentPosition{},canvasShift{};float factor=1;
            void* token=nullptr;void* objectToken=nullptr;void* graphicToken=nullptr;void* smoothMaskToken=nullptr;void* rectMaskToken=nullptr;void* layoutSourceToken=nullptr;
        };
        std::unordered_map<int,Record> records;
        std::unordered_set<int> maskRecords;
        // Event-driven visibility tables keyed by live Unity native object pointers.
        struct HiddenCanvas
        {
            int id=0;
            void* managedToken=nullptr;
            float savedAlpha=1.f;
            bool modified=false;
            std::vector<void*> ancestors;
        };
        struct HiddenRenderer
        {
            int id=0;
            void* managedToken=nullptr;
            std::vector<void*> ancestors;
        };
        std::unordered_map<void*,HiddenCanvas> hiddenCanvases;
        std::unordered_map<void*,HiddenRenderer> hiddenRenderers;
        std::unordered_map<int,void*> hiddenNativeById;
        std::unordered_map<void*,std::unordered_set<void*>> hiddenCanvasBelow,hiddenRendererBelow;
        std::atomic<bool> hasHiddenCanvases{false},hasHiddenRenderers{false};
        struct ReparentNotice {int id;void* nativeTransform;};
        std::vector<ReparentNotice> pendingReparents;
        std::vector<int> releasedHiddenIds;
        uint64_t frameGeneration=1;
        template<class T> struct FrameCache
        {
            struct Entry {uint64_t generation=0;int id=0;T value{};};
            std::array<Entry,4096> entries{};
            const T* Find(int id)const
            {
                const auto& entry=entries[static_cast<unsigned>(id)%entries.size()];
                return entry.generation==frameGeneration && entry.id==id?&entry.value:nullptr;
            }
            void Store(int id,T value){entries[static_cast<unsigned>(id)%entries.size()]={frameGeneration,id,value};}
        };
        FrameCache<void*> resolved;
        std::unordered_map<int,Matrix> matrices;
        std::unordered_map<int,Record*> layoutByTransform;
        std::unordered_set<int> invalidMatrices;
        struct KeyHintState {void* teamPcGroupNative=nullptr;bool isHint=false;};
        struct Node
        {
            int transform=0,object=0,graphic=0;
            uint64_t discoveredFrame=0;
            void* nativeTransform=nullptr;
            void* graphicToken=nullptr;
            void* canvasToken=nullptr;
            void* smoothMaskToken=nullptr;
            void* rectMaskToken=nullptr;
            bool minimalDrawingCache=false,hasRenderer=false;
            std::string path;
            Match match;
            KeyHintState keyHint;
            std::vector<std::pair<int,int>> chain;
        };
        struct UnitBinding {int transform=0,button=0;bool rect=false;void* token=nullptr;void* buttonToken=nullptr;};
        std::unordered_map<int,Node> nodes;
        std::unordered_set<std::string> covered,attempted;
        std::vector<bool> boundFields;
        std::unordered_map<std::string,UnitBinding> unitBindings;
        std::unordered_set<int> visibilityDirty,layoutDirty,added;
        std::unordered_set<std::string> partialRegions;
        size_t nextNodeSweep=512,nextRecordSweep=512;
        constexpr size_t NodeLimit=8192,RecordLimit=4096;
        // Shape changes may arrive without Graphic activation (e.g. a renderer-only
        // hint). Inspect these descendants incrementally; direct graphics stay urgent.
        struct StructuralProbe {int id;void* nativeTransform;unsigned depth;};
        std::deque<StructuralProbe> pendingStructuralNodes;
        std::unordered_map<int,void*> queuedStructuralNodes;
        uint64_t lastSweep=0;
        std::unordered_set<int> changedLayouts;
        void* rootToken=nullptr;
        void* pageToken=nullptr;
        template<class Fn> bool Guard(Fn&& fn)
        {__try{fn();return true;}__except(EXCEPTION_EXECUTE_HANDLER){return false;}}

        template<class T> T ReadField(const void* value,size_t offset)
        {return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(value)+offset);}
        template<class T> void WriteField(void* value,size_t offset,T data)
        {*reinterpret_cast<T*>(static_cast<unsigned char*>(value)+offset)=data;}

        // Native Unity C++ object accessors avoid IL2CPP wrapper allocations and string conversions.
        void* NativePtr(const void* managed){return managed?ReadField<void*>(managed,Native::Unity73::ManagedCachedPtr):nullptr;}
        int NativeId(const void* native){return native?ReadField<int32_t>(native,Native::Unity73::ObjectInstanceId):0;}
        int Id(const void* managed){return NativeId(NativePtr(managed));}
        void* NativeOwner(const void* nativeComp){return nativeComp?ReadField<void*>(nativeComp,Native::Unity73::ComponentGameObject):nullptr;}
        void* NativeTransformOf(const void* nativeGO)
        {
            if(!nativeGO || ReadField<int32_t>(nativeGO,Native::Unity73::GameObjectComponentCount)<=0)return nullptr;
            const auto* comps=ReadField<const unsigned char*>(nativeGO,Native::Unity73::GameObjectComponents);
            return comps?ReadField<void*>(comps,0x08):nullptr;
        }
        void* NativeTransformFromManaged(const void* managed,bool gameObject)
        {
            void* native=NativePtr(managed);
            if(!native)return nullptr;
            void* go=gameObject?native:NativeOwner(native);
            return NativeTransformOf(go);
        }
        void* NativeParent(const void* nativeTransform){return nativeTransform?ReadField<void*>(nativeTransform,Native::Unity73::TransformParent):nullptr;}
        int NativeChildCount(const void* nativeTransform){return nativeTransform?ReadField<int32_t>(nativeTransform,Native::Unity73::TransformChildCount):0;}
        void* NativeChild(const void* nativeTransform,int index)
        {
            if(!nativeTransform || index<0 || index>=NativeChildCount(nativeTransform))return nullptr;
            void* const* children=ReadField<void* const*>(nativeTransform,Native::Unity73::TransformChildren);
            return children?children[index]:nullptr;
        }
        bool NativeActiveSelf(const void* nativeGO){return nativeGO && ReadField<uint8_t>(nativeGO,Native::Unity73::GameObjectActiveSelf)!=0;}
        bool NativeIsActive(void* nativeGO)
        {
            if(!nativeGO)return false;
            const uint8_t cached=ReadField<uint8_t>(nativeGO,Native::Unity73::GameObjectActiveCached);
            if(cached!=0xFF)return cached!=0;
            return api.gameObjectIsActive?api.gameObjectIsActive(nativeGO):NativeActiveSelf(nativeGO);
        }
        std::string_view NativeNameView(const void* nativeGO)
        {
            const char* name=nativeGO?ReadField<const char*>(nativeGO,Native::Unity73::GameObjectName):nullptr;
            if(!name || !*name)return {};
            return {name,::strnlen(name,512)};
        }
        std::string_view NativeTransformName(const void* nativeTransform){return NativeNameView(NativeOwner(nativeTransform));}
        std::string NativePath(void* nativeTransform,void* nativeAnchor)
        {
            if(!nativeTransform || !nativeAnchor)return {};
            std::array<std::string_view,48> parts;
            size_t count=0,total=0;
            void* t=nativeTransform;
            for(;t && t!=nativeAnchor && count<parts.size();t=NativeParent(t))
            {
                const auto name=NativeTransformName(t);
                if(name.empty())return {};
                parts[count++]=name;
                total+=name.size();
            }
            if(t!=nativeAnchor)return {};
            if(!count)return {};
            std::string path;
            path.reserve(total+count-1);
            for(size_t i=count;i-->0;)
            {
                if(i+1<count)path.push_back('/');
                path.append(parts[i].data(),parts[i].size());
            }
            return path;
        }
        bool NativeChainIntact(void* nativeTransform,const std::vector<std::pair<int,int>>& chain)
        {
            void* t=nativeTransform;
            for(const auto& edge:chain)
            {
                if(!t || NativeId(t)!=edge.first)return false;
                t=NativeParent(t);
                if(NativeId(t)!=edge.second)return false;
            }
            return true;
        }
        void* Resolve(int id)
        {
            if(!id)return nullptr;
            if(const auto* cached=resolved.Find(id))return *cached;
            auto* object=api.resolve(id,nullptr);resolved.Store(id,object);return object;
        }
        void ClearFrame(){++frameGeneration;matrices.clear();invalidMatrices.clear();layoutByTransform.clear();}
        int Parent(int transform)
        {
            auto* managed=Resolve(transform);
            return NativeId(NativeParent(NativePtr(managed)));
        }
        bool Active(int transform)
        {
            if(!transform)return true;
            auto* managed=Resolve(transform);
            return NativeIsActive(NativeOwner(NativePtr(managed)));
        }
        void* HudComponentType(std::string_view name)
        {
            struct Type {const char* qualified;void* reflection=nullptr;bool resolved=false;};
            static std::unordered_map<std::string_view,Type> types{
                {"MonoQuestTrace",{"MoleMole.MonoQuestTrace, Assembly-CSharp-firstpass"}},
                {"MonoQuestHintText",{"MoleMole.MonoQuestHintText, Assembly-CSharp-firstpass"}},
                {"MonoProgressGuideHint",{"MoleMole.MonoProgressGuideHint, Assembly-CSharp-firstpass"}},
                {"MonoProgressGuideListedHint",{"MoleMole.MonoProgressGuideListedHint, Assembly-CSharp-firstpass"}},
                {"MonoNearbyTrackableQuestHint",{"MoleMole.MonoNearbyTrackableQuestHint, Assembly-CSharp-firstpass"}},
                {"MonoControlElement",{"MoleMole.MonoControlElement, Assembly-CSharp-firstpass"}},
                {"MonoTeamBtn",{"MoleMole.MonoTeamBtn, Assembly-CSharp-firstpass"}},
                {"MonoQuestHintActiveController",{"MoleMole.MonoQuestHintActiveController, Assembly-CSharp"}},
                {"MonoHandbookQuestGuideHint",{"MoleMole.MonoHandbookQuestGuideHint, Assembly-CSharp"}},
                {"MonoReturnToQuestBtn",{"MoleMole.MonoReturnToQuestBtn, Assembly-CSharp"}},
                {"MonoInLevelMainPage",{"MoleMole.MonoInLevelMainPage, Assembly-CSharp"}},
                {"MonoInteePanel",{"MoleMole.MonoInteePanel, Assembly-CSharp"}},
                {"Graphic",{"UnityEngine.UI.Graphic, UnityEngine.UI"}},
                {"Image",{"UnityEngine.UI.Image, UnityEngine.UI"}},
                {"RawImage",{"UnityEngine.UI.RawImage, UnityEngine.UI"}},
                {"Text",{"UnityEngine.UI.Text, UnityEngine.UI"}},
                {"SmoothMask",{"UnityEngine.UI.SmoothMask, UnityEngine.UI"}},
                {"RectMask2D",{"UnityEngine.UI.RectMask2D, UnityEngine.UI"}},
                {"SimpleText",{"UnityEngine.UI.SimpleText, Assembly-CSharp-firstpass"}},
                {"RectTransform",{"UnityEngine.RectTransform, UnityEngine.CoreModule"}},
                {"CanvasRenderer",{"UnityEngine.CanvasRenderer, UnityEngine.UIModule"}},
                {"Renderer",{"UnityEngine.Renderer, UnityEngine.CoreModule"}},
                {"ParticleSystemRenderer",{"UnityEngine.ParticleSystemRenderer, UnityEngine.ParticleSystemModule"}},
                {"MeshRenderer",{"UnityEngine.MeshRenderer, UnityEngine.CoreModule"}},
                {"SkinnedMeshRenderer",{"UnityEngine.SkinnedMeshRenderer, UnityEngine.CoreModule"}},
                {"TrailRenderer",{"UnityEngine.TrailRenderer, UnityEngine.CoreModule"}},
                {"LineRenderer",{"UnityEngine.LineRenderer, UnityEngine.CoreModule"}},
                {"SpriteRenderer",{"UnityEngine.SpriteRenderer, UnityEngine.CoreModule"}},
                {"BillboardRenderer",{"UnityEngine.BillboardRenderer, UnityEngine.CoreModule"}},
                {"GPUParticleSystemRenderer",{"UnityEngine.GPUParticleSystemRenderer, UnityEngine.GPUParticlesModule"}},
            };
            const auto it=types.find(name);
            if(it==types.end() || !api.typeFromName)return nullptr;
            auto& type=it->second;
            if(!type.resolved)
            {
                auto* text=api.stringNew(type.qualified);
                type.reflection=text?api.typeFromName(text,nullptr):nullptr;
                type.resolved=true;
            }
            return type.reflection;
        }
        enum ScriptTag : uint32_t
        {
            TagNone=0,
            TagMonoQuestTrace=1u<<0,
            TagMonoQuestHintText=1u<<1,
            TagMonoQuestHintActiveController=1u<<2,
            TagMonoProgressGuideHint=1u<<3,
            TagMonoProgressGuideListedHint=1u<<4,
            TagMonoNearbyTrackableQuestHint=1u<<5,
            TagMonoHandbookQuestGuideHint=1u<<6,
            TagMonoReturnToQuestBtn=1u<<7,
            TagMonoControlElement=1u<<8,
            TagMonoTeamBtn=1u<<9,
            TagMonoInLevelMainPage=1u<<10,
            TagMonoInteePanel=1u<<11,
            TagSimpleText=1u<<12,
            TagAllQuestHints=0xFFu,
        };
        uint32_t monoBehaviourTypeIndex=0;
        bool monoBehaviourTypeKnown=false;
        std::unordered_map<void*,uint32_t> monoClassTags;
        uint32_t ScriptTagForName(std::string_view name)
        {
            if(const auto dot=name.rfind('.');dot!=std::string_view::npos)name=name.substr(dot+1);
            if(name=="MonoQuestTrace")return TagMonoQuestTrace;
            if(name=="MonoQuestHintText")return TagMonoQuestHintText;
            if(name=="MonoQuestHintActiveController")return TagMonoQuestHintActiveController;
            if(name=="MonoProgressGuideHint")return TagMonoProgressGuideHint;
            if(name=="MonoProgressGuideListedHint")return TagMonoProgressGuideListedHint;
            if(name=="MonoNearbyTrackableQuestHint")return TagMonoNearbyTrackableQuestHint;
            if(name=="MonoHandbookQuestGuideHint")return TagMonoHandbookQuestGuideHint;
            if(name=="MonoReturnToQuestBtn")return TagMonoReturnToQuestBtn;
            if(name=="MonoControlElement")return TagMonoControlElement;
            if(name=="MonoTeamBtn")return TagMonoTeamBtn;
            if(name=="MonoInLevelMainPage")return TagMonoInLevelMainPage;
            if(name=="MonoInteePanel")return TagMonoInteePanel;
            if(name=="SimpleText")return TagSimpleText;
            return TagNone;
        }
        bool CanUseNativeScriptLookup() noexcept
        {return monoBehaviourTypeKnown && (api.scriptClassName || api.className);}
        void LearnMonoBehaviourType(void* nativeComp)
        {
            if(monoBehaviourTypeKnown || !nativeComp || !(api.scriptClassName || api.className))return;
            void* nativeGO=NativeOwner(nativeComp);
            if(!nativeGO)return;
            const auto count=ReadField<int32_t>(nativeGO,Native::Unity73::GameObjectComponentCount);
            const auto* pairs=ReadField<const NativeComponentPair*>(nativeGO,Native::Unity73::GameObjectComponents);
            if(!pairs || count<=0 || count>256)return;
            for(int32_t i=0;i<count;++i)
                if(pairs[i].component==nativeComp)
                {
                    monoBehaviourTypeIndex=pairs[i].typeIndex;
                    monoBehaviourTypeKnown=true;
                    return;
                }
        }
        uint32_t ClassifyMonoBehaviour(void* nativeMB,void* klass)
        {
            uint32_t tags=TagNone;
            if(api.className)
            {
                void* cur=klass;
                for(int depth=0;cur && depth<16;++depth)
                {
                    if(const char* name=api.className(cur))
                        tags|=ScriptTagForName({name,::strnlen(name,256)});
                    cur=api.classParent?api.classParent(cur):nullptr;
                }
            }
            if(api.scriptClassName)
            {
                UnityCoreString uStr{};
                api.scriptClassName(nativeMB,&uStr);
                const char* ptr=uStr.heap?uStr.heap:uStr.inlineBuf;
                if(ptr && uStr.size>0 && uStr.size<=256)
                    tags|=ScriptTagForName({ptr,static_cast<size_t>(uStr.size)});
                if(uStr.heap && uStr.capacity>0 && api.unityFree)
                    api.unityFree(const_cast<char*>(uStr.heap),uStr.label);
            }
            return tags;
        }
        void* FindNativeScriptComponent(void* nativeGO,uint32_t mask,uint32_t* matchedTagOut=nullptr)
        {
            if(!nativeGO || !mask || !CanUseNativeScriptLookup())return nullptr;
            const auto count=ReadField<int32_t>(nativeGO,Native::Unity73::GameObjectComponentCount);
            const auto* pairs=ReadField<const NativeComponentPair*>(nativeGO,Native::Unity73::GameObjectComponents);
            if(!pairs || count<=0 || count>256)return nullptr;
            for(int32_t i=0;i<count;++i)
            {
                if(pairs[i].typeIndex!=monoBehaviourTypeIndex)continue;
                void* nativeComp=pairs[i].component;
                if(!nativeComp)continue;
                void* sc=ReadField<void*>(nativeComp,Native::Unity73::MonoBehaviourScriptingClass);
                void* klass=sc?ReadField<void*>(sc,8):nullptr;
                if(!klass)continue;
                uint32_t tags=TagNone;
                if(const auto it=monoClassTags.find(klass);it!=monoClassTags.end())tags=it->second;
                else
                {
                    tags=ClassifyMonoBehaviour(nativeComp,klass);
                    if(monoClassTags.size()<4096)monoClassTags.emplace(klass,tags);
                }
                if(const uint32_t hit=tags&mask)
                {
                    if(matchedTagOut)*matchedTagOut=hit;
                    return nativeComp;
                }
            }
            return nullptr;
        }
        void* Component(void* object,const char* type)
        {
            if(!object)return nullptr;
            if(CanUseNativeScriptLookup())
            {
                if(const uint32_t tag=ScriptTagForName(type))
                {
                    void* nativeComp=FindNativeScriptComponent(NativePtr(object),tag);
                    return nativeComp?Resolve(NativeId(nativeComp)):nullptr;
                }
            }
            if(api.componentOfType)
                if(auto* reflected=HudComponentType(type))return api.componentOfType(object,reflected,nullptr);
            auto* text=api.stringNew(type);return text?api.component(object,text,nullptr):nullptr;
        }
        void* GraphicOf(void* object,void** canvasOut=nullptr,void* knownGraphic=nullptr)
        {
            auto* canvas=Component(object,"CanvasRenderer");
            auto* graphic=canvas?(knownGraphic?knownGraphic:Component(object,"Graphic")):nullptr;
            if(canvasOut)*canvasOut=graphic?canvas:nullptr;
            return graphic;
        }
        void* UiComponent(void* object,bool rect,const char* type){return rect?Component(object,type):nullptr;}
        bool HasRect(void* object){return Component(object,"RectTransform")!=nullptr;}
        struct DrawingMasks {void* smooth=nullptr;void* rectangular=nullptr;};
        DrawingMasks FindDrawingMasks(void* object,void* nativeTransform,bool rect,bool hasDrawing)
        {
            if(!rect)return {};
            const bool hasChildren=NativeChildCount(nativeTransform)>0;
            return {
                UiComponent(object,hasDrawing || hasChildren,"SmoothMask"),
                UiComponent(object,hasChildren,"RectMask2D")
            };
        }
        // A GameObject holds at most one Graphic, so the drawable subtype is a
        // property of the Graphic's IL2CPP class and can be reused.
        std::unordered_map<void*,bool> expectedGraphicClasses;
        bool ExpectedGraphic(void* object,void* graphic)
        {
            if(!graphic)return false;
            void* klass=*static_cast<void**>(graphic);
            if(const auto it=expectedGraphicClasses.find(klass);it!=expectedGraphicClasses.end())return it->second;
            bool expected=false;
            for(const char* type:{"Image","RawImage","Text","SimpleText"})if(Component(object,type)){expected=true;break;}
            if(klass && expectedGraphicClasses.size()<1024)expectedGraphicClasses.emplace(klass,expected);
            return expected;
        }
        KeyHintState FindKeyHint(int transformId,void* nativeTransform,std::string_view path,std::string_view area)
        {
            if(!transformId || !nativeTransform || path==area)return {};
            void* parentNative=NativeParent(nativeTransform);
            const int parentId=NativeId(parentNative);
            const auto slash=path.rfind('/');
            const auto parentPath=slash==std::string_view::npos?std::string_view{}:path.substr(0,slash);
            const auto parent=nodes.find(parentId);
            auto state=parent!=nodes.end() && parent->second.nativeTransform==parentNative && parent->second.path==parentPath
                ?parent->second.keyHint:FindKeyHint(parentId,parentNative,parentPath,area);
            if(state.isHint)return state;

            void* nativeGO=NativeOwner(nativeTransform);
            auto* object=Resolve(NativeId(nativeGO));
            if(!object)return state;
            const bool rect=HasRect(object);
            state.isHint=nativeTransform==state.teamPcGroupNative || UiComponent(object,rect,"MonoControlElement")!=nullptr;
            if(!state.isHint && !state.teamPcGroupNative && rect && area==TeamHudPath)
            {
                // MonoTeamBtn serializes its keyboard number separately from the controller hint.
                if(auto* row=static_cast<unsigned char*>(Component(object,"MonoTeamBtn")))
                    state.teamPcGroupNative=NativePtr(ReadField<void*>(row,Native::Unity73::TeamPcGroup));
            }
            return state;
        }
        void* Find(const char* path)
        {auto* text=api.stringNew(path);return text?api.find(text,nullptr):nullptr;}
        void* Relative(void* anchor,const std::string& path)
        {auto* text=api.stringNew(path.c_str());return anchor && text?api.childPath(anchor,text,nullptr):nullptr;}
        // GameObject.Find walks scene roots; keep the UI canvas while its ID is live.
        int canvasTransformId=0;void* canvasTransformCache=nullptr;void* canvasNativeCache=nullptr;
        void* CanvasNativeTransform()
        {
            if(canvasTransformId && Resolve(canvasTransformId)==canvasTransformCache && NativePtr(canvasTransformCache)==canvasNativeCache)
                return canvasNativeCache;
            auto* canvas=Find("/Canvas");
            auto* nativeT=NativeTransformFromManaged(canvas,true);
            canvasTransformId=NativeId(nativeT);
            canvasTransformCache=Resolve(canvasTransformId);
            canvasNativeCache=nativeT;
            return nativeT;
        }
        bool Identity(const Record& record,bool full=false)
        {
            auto* component=Resolve(record.id);auto* object=Resolve(record.object);auto* anchor=Resolve(record.anchor);
            if(!component || component!=record.token || !object || object!=record.objectToken || !anchor)return false;
            void* nativeComp=NativePtr(component);
            if(!nativeComp || NativeId(nativeComp)!=record.id)return false;
            if(!record.renderer && Resolve(record.graphic)!=record.graphicToken)return false;
            void* nativeT=NativeTransformOf(NativeOwner(nativeComp));
            if(!nativeT || NativeId(nativeT)!=record.transform || !NativeChainIntact(nativeT,record.chain))return false;
            if(full)
            {
                auto* anchorManaged=Resolve(record.anchorTransform);
                void* anchorNative=NativePtr(anchorManaged);
                const auto relative=record.scopePath.empty()?record.path:
                    (record.path==record.scopePath?std::string{}:record.path.substr(record.scopePath.size()+1));
                if(!anchorNative || (relative.empty()?nativeT!=anchorNative:NativePath(nativeT,anchorNative)!=relative))return false;
                if(!record.renderer && Resolve(record.graphic)!=record.graphicToken)return false;
            }
            return true;
        }
        bool HiddenNow(const Record& record)
        {
            if(!settings || restored || faulted.load())return false;
            if(record.match.presets&effectiveMask)return true;
            for(const auto& selected:settings->hiddenPaths)
            {
                if(selected==UI::MainPagePath)return record.match.presets!=0;
                if(Within(selected,UI::MainPagePath) && Within(record.path,selected.substr(std::char_traits<char>::length(UI::MainPagePath)+1)))return record.match.presets!=0;
            }
            return false;
        }
        void SetRecordMasks(Record& record,void* smooth,void* rectangular)
        {
            record.smoothMask=Id(smooth);record.smoothMaskToken=smooth;
            record.rectMask=Id(rectangular);record.rectMaskToken=rectangular;
            if(record.smoothMask || record.rectMask)maskRecords.insert(record.id);
            else maskRecords.erase(record.id);
        }
        // Event-driven visibility helpers.
        std::vector<void*> CollectHiddenAncestors(void* nativeTransform)
        {
            std::vector<void*> ancestors;
            for(void* t=nativeTransform;t && t!=mainNativeTransform && t!=pagesNativeTransform && t!=canvasNativeTransform && ancestors.size()<48;t=NativeParent(t))
                ancestors.push_back(t);
            return ancestors;
        }
        void LinkHiddenBelow(std::unordered_map<void*,std::unordered_set<void*>>& below,void* nativeComp,const std::vector<void*>& ancestors)
        {
            for(void* t:ancestors){below[t].insert(nativeComp);hiddenBelowBloom.Insert(t);}
        }
        void RebuildHiddenBlooms()
        {
            hiddenCanvasBloom.Clear();
            for(const auto& [ptr,_]:hiddenCanvases)hiddenCanvasBloom.Insert(ptr);
            hiddenRendererBloom.Clear();
            for(const auto& [ptr,_]:hiddenRenderers)hiddenRendererBloom.Insert(ptr);
            hiddenBelowBloom.Clear();
            for(const auto& [ptr,_]:hiddenCanvasBelow)hiddenBelowBloom.Insert(ptr);
            for(const auto& [ptr,_]:hiddenRendererBelow)hiddenBelowBloom.Insert(ptr);
        }
        void UnlinkHiddenBelow(std::unordered_map<void*,std::unordered_set<void*>>& below,void* nativeComp,const std::vector<void*>& ancestors)
        {
            for(void* t:ancestors)
            {
                auto it=below.find(t);
                if(it==below.end())continue;
                it->second.erase(nativeComp);
                if(it->second.empty())below.erase(it);
            }
        }
        void SuppressNativeRenderer(void* nativeRenderer)
        {
            if(!nativeRenderer || !originalRendererUpdate)return;
            if(ReadField<int32_t>(nativeRenderer,Native::Unity73::RendererSceneHandle)==-1)return;
            const uint8_t orig=ReadField<uint8_t>(nativeRenderer,Native::Unity73::RendererEnabled);
            WriteField<uint8_t>(nativeRenderer,Native::Unity73::RendererEnabled,0);
            originalRendererUpdate(nativeRenderer);
            WriteField<uint8_t>(nativeRenderer,Native::Unity73::RendererEnabled,orig);
        }
        void ReleaseCanvasEntry(void* nativeComp,HiddenCanvas entry,bool restoreVisual)
        {
            UnlinkHiddenBelow(hiddenCanvasBelow,nativeComp,entry.ancestors);
            if(auto byId=hiddenNativeById.find(entry.id);byId!=hiddenNativeById.end() && byId->second==nativeComp)
                hiddenNativeById.erase(byId);
            hasHiddenCanvases.store(!hiddenCanvases.empty(),std::memory_order_release);
            if(!restoreVisual || !entry.modified || !originalCRSetColor)return;
            Guard([&]{
                auto* managed=api.resolve(entry.id,nullptr);
                if(!managed || managed!=entry.managedToken || NativePtr(managed)!=nativeComp || NativeId(nativeComp)!=entry.id)return;
                Color current=ReadField<Color>(nativeComp,Native::Unity73::CanvasRendererColor);
                if(Near(current.a,0.f,.00001f))
                {
                    current.a=entry.savedAlpha;
                    originalCRSetColor(nativeComp,&current);
                }
            });
        }
        void ReleaseRendererEntry(void* nativeComp,HiddenRenderer entry,bool restoreVisual)
        {
            UnlinkHiddenBelow(hiddenRendererBelow,nativeComp,entry.ancestors);
            if(auto byId=hiddenNativeById.find(entry.id);byId!=hiddenNativeById.end() && byId->second==nativeComp)
                hiddenNativeById.erase(byId);
            hasHiddenRenderers.store(!hiddenRenderers.empty(),std::memory_order_release);
            if(!restoreVisual || !originalRendererUpdate)return;
            Guard([&]{
                auto* managed=api.resolve(entry.id,nullptr);
                if(!managed || managed!=entry.managedToken || NativePtr(managed)!=nativeComp || NativeId(nativeComp)!=entry.id)return;
                originalRendererUpdate(nativeComp);
            });
        }
        void UnhideById(int id,bool restoreVisual=true)
        {
            const auto byId=hiddenNativeById.find(id);
            if(byId==hiddenNativeById.end())return;
            void* nativeComp=byId->second;
            if(auto it=hiddenCanvases.find(nativeComp);it!=hiddenCanvases.end() && it->second.id==id)
            {
                auto entry=std::move(it->second);
                hiddenCanvases.erase(it);
                ReleaseCanvasEntry(nativeComp,std::move(entry),restoreVisual);
                return;
            }
            if(auto it=hiddenRenderers.find(nativeComp);it!=hiddenRenderers.end() && it->second.id==id)
            {
                auto entry=std::move(it->second);
                hiddenRenderers.erase(it);
                ReleaseRendererEntry(nativeComp,std::move(entry),restoreVisual);
                return;
            }
            hiddenNativeById.erase(byId);
        }
        void HideDrawing(const Record& r)
        {
            if(restored || faulted.load() || r.layoutOnly)return;
            if(!Identity(r))return;
            void* nativeComp=NativePtr(r.token);
            if(!nativeComp || NativeId(nativeComp)!=r.id)return;
            void* nativeTransform=NativeTransformOf(NativeOwner(nativeComp));
            if(!nativeTransform)return;
            auto ancestors=CollectHiddenAncestors(nativeTransform);
            if(r.renderer)
            {
                auto it=hiddenRenderers.find(nativeComp);
                if(it!=hiddenRenderers.end())
                {
                    if(it->second.id!=r.id)
                    {
                        hiddenNativeById.erase(it->second.id);
                        UnlinkHiddenBelow(hiddenRendererBelow,nativeComp,it->second.ancestors);
                        it->second={r.id,r.token,std::move(ancestors)};
                        LinkHiddenBelow(hiddenRendererBelow,nativeComp,it->second.ancestors);
                    }
                    else if(it->second.ancestors!=ancestors)
                    {
                        UnlinkHiddenBelow(hiddenRendererBelow,nativeComp,it->second.ancestors);
                        it->second.ancestors=std::move(ancestors);
                        LinkHiddenBelow(hiddenRendererBelow,nativeComp,it->second.ancestors);
                    }
                }
                else
                {
                    auto [ins,ok]=hiddenRenderers.emplace(nativeComp,HiddenRenderer{r.id,r.token,std::move(ancestors)});
                    LinkHiddenBelow(hiddenRendererBelow,nativeComp,ins->second.ancestors);
                }
                hiddenNativeById[r.id]=nativeComp;
                hiddenRendererBloom.Insert(nativeComp);
                hasHiddenRenderers.store(true,std::memory_order_release);
                Guard([&]{SuppressNativeRenderer(nativeComp);});
            }
            else
            {
                auto it=hiddenCanvases.find(nativeComp);
                if(it!=hiddenCanvases.end())
                {
                    if(it->second.id!=r.id)
                    {
                        hiddenNativeById.erase(it->second.id);
                        UnlinkHiddenBelow(hiddenCanvasBelow,nativeComp,it->second.ancestors);
                        const Color current=ReadField<Color>(nativeComp,Native::Unity73::CanvasRendererColor);
                        it->second={r.id,r.token,std::isfinite(current.a)?current.a:1.f,false,std::move(ancestors)};
                        LinkHiddenBelow(hiddenCanvasBelow,nativeComp,it->second.ancestors);
                    }
                    else if(it->second.ancestors!=ancestors)
                    {
                        UnlinkHiddenBelow(hiddenCanvasBelow,nativeComp,it->second.ancestors);
                        it->second.ancestors=std::move(ancestors);
                        LinkHiddenBelow(hiddenCanvasBelow,nativeComp,it->second.ancestors);
                    }
                }
                else
                {
                    const Color current=ReadField<Color>(nativeComp,Native::Unity73::CanvasRendererColor);
                    auto [ins,ok]=hiddenCanvases.emplace(nativeComp,HiddenCanvas{r.id,r.token,std::isfinite(current.a)?current.a:1.f,false,std::move(ancestors)});
                    LinkHiddenBelow(hiddenCanvasBelow,nativeComp,ins->second.ancestors);
                    it=ins;
                }
                hiddenNativeById[r.id]=nativeComp;
                hiddenCanvasBloom.Insert(nativeComp);
                hasHiddenCanvases.store(true,std::memory_order_release);
                Guard([&]{
                    Color current=ReadField<Color>(nativeComp,Native::Unity73::CanvasRendererColor);
                    if(std::isfinite(current.a) && !Near(current.a,0.f,.00001f))
                    {
                        it->second.savedAlpha=current.a;
                        it->second.modified=true;
                        current.a=0.f;
                        originalCRSetColor(nativeComp,&current);
                    }
                });
            }
        }
        void RestoreAllHidden()
        {
            auto canvases=std::move(hiddenCanvases);
            auto renderers=std::move(hiddenRenderers);
            hiddenCanvases.clear();hiddenRenderers.clear();
            hiddenCanvasBelow.clear();hiddenRendererBelow.clear();
            hiddenNativeById.clear();hiddenEffectsScanned.clear();
            hiddenCanvasBloom.Clear();hiddenRendererBloom.Clear();hiddenBelowBloom.Clear();
            nonVisParentCache.Clear();
            hasHiddenCanvases.store(false,std::memory_order_release);
            hasHiddenRenderers.store(false,std::memory_order_release);
            for(auto& [nativeComp,entry]:canvases)ReleaseCanvasEntry(nativeComp,std::move(entry),true);
            for(auto& [nativeComp,entry]:renderers)ReleaseRendererEntry(nativeComp,std::move(entry),true);
        }
        // Both 7.3 clients keep enabled masks in IndexedSet<T>. Its List<T>
        // holds the managed array at 0x10 and logical size at 0x18.
        struct TrackedMask
        {
            void* token=nullptr;
            bool rectangular=false;
            std::vector<void*> ancestors; // native Transform*
        };
        struct MaskOwnership
        {
            bool seeded=false;
            std::unordered_map<int,TrackedMask> masks;
            std::unordered_map<void*,std::unordered_set<int>> below; // native Transform* -> mask IDs
            std::unordered_set<int> pending;
        } maskOwnership;
        void UnlinkMask(int id,TrackedMask& mask)
        {
            for(auto* t:mask.ancestors)
            {
                auto it=maskOwnership.below.find(t);
                if(it==maskOwnership.below.end())continue;
                it->second.erase(id);
                if(it->second.empty())maskOwnership.below.erase(it);
            }
            mask.ancestors.clear();
        }
        bool IsHudMaskTransform(void* nativeT)
        {
            if(!nativeT || !mainNativeTransform)return false;
            const bool hasScoped=!scopedLayoutNativeRoots.empty();
            for(void* t=nativeT;t;t=NativeParent(t))
            {
                if(t==mainNativeTransform)return true;
                if(hasScoped && scopedLayoutNativeRoots.count(t))return true;
                if(t==pagesNativeTransform || t==canvasNativeTransform)return false;
            }
            return false;
        }
        void TrackMask(void* mask,bool rectangular)
        {
            void* nativeT=NativeTransformFromManaged(mask,false);
            if(!IsHudMaskTransform(nativeT))return;
            const int id=Id(mask);
            if(!id)return;
            auto it=maskOwnership.masks.find(id);
            if(it!=maskOwnership.masks.end() && it->second.token==mask && !it->second.ancestors.empty())return;
            auto& entry=maskOwnership.masks[id];
            if(entry.token!=mask)UnlinkMask(id,entry);
            entry.token=mask;entry.rectangular=rectangular;
            maskOwnership.pending.insert(id);
        }
        void ForgetMask(int id,void* token)
        {
            auto it=maskOwnership.masks.find(id);
            if(it==maskOwnership.masks.end() || it->second.token!=token)return;
            UnlinkMask(id,it->second);
            maskOwnership.masks.erase(it);maskOwnership.pending.erase(id);
        }
        void SeedMaskRegistry(void* registry,size_t field,bool rectangular)
        {
            auto* set=registry?ReadField<void*>(registry,field):nullptr;
            auto* list=set?ReadField<void*>(set,0x10):nullptr;
            if(!list)return;
            auto* array=ReadField<void*>(list,0x10);
            const int count=ReadField<int>(list,0x18);
            if(count<=0 || !array || static_cast<size_t>(count)>ReadField<size_t>(array,0x18))return;
            for(int i=0;i<count;++i)
                TrackMask(ReadField<void*>(array,0x20+sizeof(void*)*i),rectangular);
        }
        void SeedMaskOwnership()
        {
            if(maskOwnership.seeded)return;
            SeedMaskRegistry(api.canvasRegistry(nullptr),0x28,false);
            SeedMaskRegistry(api.clipRegistry(nullptr),0x10,true);
            maskOwnership.seeded=true;
        }
        void UpdateMaskOwnership(std::unordered_set<int>& refresh)
        {
            std::unordered_set<int> changedMasks;
            changedMasks.swap(maskOwnership.pending);
            const bool hasScoped=!scopedLayoutNativeRoots.empty();
            for(int id:changedMasks)
            {
                auto it=maskOwnership.masks.find(id);
                if(it==maskOwnership.masks.end())continue;
                auto& mask=it->second;
                if(Resolve(id)!=mask.token){ForgetMask(id,mask.token);continue;}
                void* nativeT=NativeTransformFromManaged(mask.token,false);
                std::vector<void*> ancestors;
                bool underAppliedRoot=false,onHud=false;
                for(void* t=nativeT;t && ancestors.size()<48;t=NativeParent(t))
                {
                    if(t==mainNativeTransform){onHud=true;break;}
                    if(t==pagesNativeTransform || t==canvasNativeTransform)break;
                    ancestors.push_back(t);
                    if(!underAppliedRoot)
                    {
                        auto r=records.find(NativeId(t));
                        underAppliedRoot=r!=records.end() && NativePtr(r->second.token)==t && r->second.layoutRoot && r->second.layout.changed;
                    }
                    if(hasScoped && scopedLayoutNativeRoots.count(t)){onHud=true;break;}
                }
                if(!onHud){ForgetMask(id,mask.token);continue;}
                if(ancestors!=mask.ancestors)
                {
                    UnlinkMask(id,mask);
                    for(auto* ancestor:ancestors){maskOwnership.below[ancestor].insert(id);maskBelowBloom.Insert(ancestor);}
                    mask.ancestors=std::move(ancestors);
                }
                if(underAppliedRoot)refresh.insert(id);
            }
        }
        void RefreshMasks()
        {
            if(changedLayouts.empty() && maskOwnership.pending.empty())return;
            std::unordered_set<int> refreshed;
            for(int recordId:maskRecords)
            {
                const auto& r=records.at(recordId);
                const bool changed=changedLayouts.count(r.transform) || std::any_of(r.chain.begin(),r.chain.end(),
                    [](const auto& edge){return changedLayouts.count(edge.second)!=0;});
                if(!changed)continue;
                for(bool rectangular:{false,true})
                {
                    const int id=rectangular?r.rectMask:r.smoothMask;
                    if(!id || refreshed.count(id))continue;
                    Guard([&]{
                        auto* mask=Resolve(id);auto* object=Resolve(r.object);
                        if(!mask || mask!=(rectangular?r.rectMaskToken:r.smoothMaskToken) || !object)return;
                        void* nativeMask=NativePtr(mask);void* nativeGO=NativePtr(object);
                        if(!nativeMask || !nativeGO || NativeOwner(nativeMask)!=nativeGO ||
                            NativeId(NativeTransformOf(nativeGO))!=r.transform || !NativeIsActive(nativeGO))return;
                        refreshed.insert(id);
                        if(rectangular)api.rectClip(mask,nullptr);
                        else {api.maskDirty(mask,nullptr);api.maskRebuild(mask,nullptr);}
                    });
                }
            }
            std::unordered_set<int> owned;
            UpdateMaskOwnership(owned);
            for(int id:changedLayouts)
            {
                const auto it=records.find(id);
                if(it==records.end() || !it->second.layoutRoot || Resolve(id)!=it->second.token)continue;
                void* nativeRoot=NativePtr(it->second.token);
                const auto group=maskOwnership.below.find(nativeRoot);
                if(group!=maskOwnership.below.end())owned.insert(group->second.begin(),group->second.end());
            }
            for(int id:owned)
            {
                auto it=maskOwnership.masks.find(id);
                if(it==maskOwnership.masks.end() || !refreshed.insert(id).second)continue;
                auto* mask=it->second.token;
                if(Resolve(id)!=mask){ForgetMask(id,mask);continue;}
                if(it->second.rectangular)api.rectClip(mask,nullptr);
                else {api.maskDirty(mask,nullptr);api.maskRebuild(mask,nullptr);}
            }
            changedLayouts.clear();
        }
        void RestoreLayout(Record& record)
        {
            if(!record.layout.changed)return;
            auto* transform=Resolve(record.transform);
            if(!transform || transform!=record.token)return;
            void* nativeT=NativePtr(transform);
            if(!nativeT || NativeId(nativeT)!=record.transform)return;
            V3 scale{};api.scale(transform,&scale,nullptr);
            if(Same(scale,record.layout.appliedScale))api.setScale(transform,&record.layout.scale,nullptr);
            V2 position{};V3 local{};
            if(record.rect)api.position(transform,&position,nullptr);else {api.local(transform,&local,nullptr);position={local.x,local.y};}
            if(Near(position.x,record.layout.appliedPosition.x))position.x=record.layout.position.x;
            if(Near(position.y,record.layout.appliedPosition.y))position.y=record.layout.position.y;
            if(record.rect)api.setPosition(transform,&position,nullptr);
            else {local.x=position.x;local.y=position.y;api.setLocal(transform,&local,nullptr);}
            changedLayouts.insert(record.transform);
            record.layout={};
        }
        void Restore(Record& record)
        {
            UnhideById(record.id,true);
            if(record.layout.changed)RestoreLayout(record);
        }
        void RestoreAll()
        {
            RestoreAllHidden();
            for(auto& pair:records)if(pair.second.layout.changed)Guard([&]{RestoreLayout(pair.second);});
            RefreshMasks();
        }
        bool Demand()
        {
            if(!settings)return false;
            if(settings->scale!=1 || settings->alignRightButtons || settings->marginLeft || settings->marginRight || settings->marginTop || settings->marginBottom || !settings->hiddenPaths.empty())return true;
            for(bool hide:settings->hiddenPresets)if(hide)return true;return false;
        }
        bool LayoutDemand(){return settings && (settings->scale!=1 || settings->alignRightButtons || settings->marginLeft || settings->marginRight || settings->marginTop || settings->marginBottom);}
        bool PathsOverlap(const std::string& a,const std::string& b){return Within(a,b) || Within(b,a);}
        bool CustomVisibilityOverlaps(const std::string& path)
        {
            if(settings->hiddenPaths.empty())return false;
            const auto absolute=std::string(UI::MainPagePath)+"/"+path;
            return std::any_of(settings->hiddenPaths.begin(),settings->hiddenPaths.end(),
                [&](const auto& selected){return PathsOverlap(absolute,selected);});
        }
        bool SubtreeHasVisibilityTarget(const std::string& path)
        {
            if(CustomVisibilityOverlaps(path))return true;
            return std::any_of(regions.begin(),regions.end(),[&](const Region& r){
                return (effectiveMask&(uint32_t{1}<<r.preset)) && PathsOverlap(path,r.path);
            });
        }
        bool DirectLayoutOnly(const Region& region)
        {
            return region.directLayout && settings->scale!=1 && !(effectiveMask&QuestTrackingMask) &&
                !CustomVisibilityOverlaps(region.path);
        }
        bool RegionNeeded(const Region& region)
        {
            if(DirectLayoutOnly(region))return false;
            if(region.visibilityOnly)
                return (effectiveMask&QuestTrackingMask) || CustomVisibilityOverlaps(region.path);
            if(settings->scale!=1)return true;
            if(settings->alignRightButtons && (region.preset==UI::TopRightButtons ||
                (Edges(region.preset)==(Right|Top) && region.preset!=UI::Ping)))return true;
            if((settings->marginLeft && (region.edges&Left)) || (settings->marginRight && (region.edges&Right)) ||
                (settings->marginTop && (region.edges&Top)) || (settings->marginBottom && (region.edges&Bottom)))return true;
            if(effectiveMask&(uint32_t{1}<<region.preset))return true;
            if((effectiveMask&KeyHintsMask) && ((uint32_t{1}<<region.preset)&KeyHintAreas))return true;
            return CustomVisibilityOverlaps(region.path);
        }
        bool LayoutNeeded(const Match& match)
        {
            return settings->scale!=1 || (settings->alignRightButtons && match.topRight);
        }
        bool MarginNeeded(unsigned edges)
        {return (settings->marginLeft && (edges&Left)) || (settings->marginRight && (edges&Right)) ||
            (settings->marginTop && (edges&Top)) || (settings->marginBottom && (edges&Bottom));}
        bool LayoutNeeded(const Record& record)
        {return record.layoutRoot && ((record.marginRoot && MarginNeeded(record.match.edges)) ||
            (record.scaleRoot && settings->scale!=1) || (record.match.topRight && settings->alignRightButtons));}
        void ResetCache()
        {
            externalHudNativeRoots.clear();directHudNativeRoots.clear();scopedLayoutNativeRoots.clear();
            activeHudNativeRoots.clear();visibilityNativeRoots.clear();
            hasSourceRegions=false;allBindingsLoaded=false;
            visRootBloom.Clear();maskBelowBloom.Clear();nonVisParentCache.Clear();nonHudParentCache.Clear();
            hiddenEffectsScanned.clear();
            pendingReparents.clear();releasedHiddenIds.clear();
            RestoreAll();maskOwnership={};layoutIds.clear();layoutPaths.clear();maskRecords.clear();records.clear();nodes.clear();covered.clear();attempted.clear();unitBindings.clear();
            partialRegions.clear();nextNodeSweep=nextRecordSweep=512;
            maintainedLayouts.clear();
            topRightLayoutIds.clear();topRightDrawings.clear();topRightStates.clear();
            topRightAlignmentDirty=false;wasMainActive=false;
            pendingStructuralNodes.clear();queuedStructuralNodes.clear();
            regions.clear();boundFields.clear();visibilityDirty.clear();layoutDirty.clear();added.clear();ClearFrame();
        }
        bool DiscoverRoot(int captured,bool& replaced)
        {
            if(!captured && rootId && Resolve(rootId)==rootToken && Resolve(pageId)==pageToken)return true;
            auto* page=captured?Resolve(captured):nullptr;
            void* nativeRoot=page?NativeOwner(NativePtr(page)):NativePtr(Find(UI::MainPagePath));
            if(page)LearnMonoBehaviourType(NativePtr(page));
            auto* root=nativeRoot?Resolve(NativeId(nativeRoot)):nullptr;
            if(root && (NativeNameView(nativeRoot)!="InLevelMainPage" || !(page=Component(root,"MonoInLevelMainPage"))))return false;
            if(page)LearnMonoBehaviourType(NativePtr(page));
            const int id=NativeId(nativeRoot);
            if(root!=rootToken || id!=rootId || page!=pageToken)
            {
                ResetCache();rootId=id;rootToken=root;pageToken=page;
                mainNativeTransform=NativeTransformOf(nativeRoot);
                pagesNativeTransform=NativeParent(mainNativeTransform);
                canvasNativeTransform=NativeParent(pagesNativeTransform);
                rootTransformId=NativeId(mainNativeTransform);
                mainTransform=Resolve(rootTransformId);
                pageId=Id(page);replaced=true;
            }
            return rootId && rootTransformId && pageId && mainNativeTransform;
        }
        bool KnownRegionSource(int id,void* token,UI::Preset preset)
        {
            const auto matches=[&](const Region& r){return r.source==id && r.sourceToken==token && r.preset==preset;};
            static thread_local std::array<size_t,64> slots{};
            auto& index=slots[static_cast<unsigned>(id)%slots.size()];
            if(index<regions.size() && matches(regions[index]))return true;
            const auto found=std::find_if(regions.begin(),regions.end(),matches);
            if(found==regions.end())return false;
            index=static_cast<size_t>(found-regions.begin());return true;
        }
        void InvalidateCoverage(const std::string& path)
        {
            auto invalidate=[&](auto& paths){
                for(auto it=paths.begin();it!=paths.end();)
                    if(Within(path,*it) || Within(*it,path))it=paths.erase(it);else ++it;
            };
            invalidate(covered);invalidate(attempted);
        }
        void ReclassifyCachedRegions(const std::string* branch=nullptr)
        {
            const auto reclassify=[](const std::string& path,uint32_t presets)
            {
                auto match=Classify(path,regions);
                // Key hints are identified from components during discovery.
                if(match.presets&KeyHintAreas)match.presets|=presets&KeyHintsMask;
                return match;
            };
            for(auto& pair:nodes)
            {
                auto& node=pair.second;
                if(branch && !Within(node.path,*branch))continue;
                node.match=reclassify(node.path,node.match.presets);
            }
            for(auto& pair:records)
            {
                auto& r=pair.second;
                if(r.layoutRoot || (branch && !Within(r.path,*branch)))continue;
                auto match=reclassify(r.path,r.match.presets);
                if(match.presets!=r.match.presets || match.edges!=r.match.edges || match.unit!=r.match.unit)
                    added.insert(r.id);
                r.match=std::move(match);
            }
        }
        bool RegisterTypedRegion(void* component,UI::Preset preset,const char* type)
        {
            if(!component || !type)return false;
            const int source=Id(component);
            if(KnownRegionSource(source,component,preset))return true;
            void* nativeGO=NativeOwner(NativePtr(component));
            LearnMonoBehaviourType(NativePtr(component));
            auto* object=Resolve(NativeId(nativeGO));
            if(!object || Component(object,type)!=component)return false;
            void* nativeT=NativeTransformOf(nativeGO);if(!nativeT)return false;
            Region region;region.preset=preset;region.edges=Edges(preset);region.source=source;region.sourceToken=component;
            region.path=NativePath(nativeT,mainNativeTransform);
            if(region.path.empty())
            {
                // Some HUD hints are mounted on another page. Only this exact
                // typed component under the UI canvas may become an extra scope.
                void* canvasNative=CanvasNativeTransform();
                if(!canvasNative || nativeT==mainNativeTransform || nativeT==pagesNativeTransform ||
                    NativeParent(nativeT)==pagesNativeTransform)return false;
                const auto canvasPath=NativePath(nativeT,canvasNative);
                if(canvasPath.empty() || (preset==UI::QuestTracking &&
                    ("/"+canvasPath+"/").find("/InLevelMapPage/")!=std::string::npos))return false;
                region.object=NativeId(nativeGO);region.transform=NativeId(nativeT);region.token=object;
                region.canvasTransform=NativeId(canvasNative);
                region.path=std::string("GrpMainPage/@")+type+"/"+std::to_string(region.object);
                // This component selects hints on a shared host. Its transform
                // does not describe the geometry of a single HUD widget.
                region.directLayout=api.canvasRegistry && api.clipRegistry &&
                    (std::string_view(type)=="MonoQuestTrace" || std::string_view(type)=="MonoQuestHintText");
                region.visibilityOnly=std::string_view(type)=="MonoQuestHintActiveController";
            }
            if(region.path=="GrpMainPage" || Forbidden(region.path) || preset==UI::AllMainUi)return false;
            const auto existing=std::find_if(regions.begin(),regions.end(),[&](const Region& r){return r.path==region.path && r.preset==preset && r.token==region.token;});
            if(existing!=regions.end())
            {existing->source=source;existing->sourceToken=component;return true;}
            else
            {
                if(regions.size()>=256)return false;
                regions.push_back(std::move(region));
                hasSourceRegions=true;
                if(DirectLayoutOnly(regions.back()))directHudNativeRoots.insert(nativeT);
                else if(regions.back().transform && RegionNeeded(regions.back())){externalHudNativeRoots.insert(nativeT);nonHudParentCache.Clear();}
                if(regions.back().transform && !regions.back().visibilityOnly)
                {
                    if(scopedLayoutNativeRoots.insert(nativeT).second && maskOwnership.seeded)
                    {
                        SeedMaskRegistry(api.canvasRegistry(nullptr),0x28,false);
                        SeedMaskRegistry(api.clipRegistry(nullptr),0x10,true);
                    }
                }
                ReclassifyCachedRegions(&regions.back().path);
                if(!partialRegions.empty() && RegionNeeded(regions.back()))InvalidateCoverage(regions.back().path);
            }
            return true;
        }
        void* BindingValue(void* page,size_t index,bool all=false)
        {
            const auto& binding=Bindings()[index];
            if(!binding.type && index<boundFields.size() && boundFields[index])return nullptr;
            if(!all && settings->hiddenPaths.empty() && !RegionNeeded({"",binding.preset,Edges(binding.preset)}))return nullptr;
            return ReadField<void*>(page,binding.offset);
        }
        void LoadRegions(bool all=false)
        {
            if(regions.empty())regions=FixedRegions();
            if(boundFields.empty())boundFields.resize(Bindings().size());
            auto* page=Resolve(pageId);bool changed=false,missing=false;
            if(page)for(size_t i=0;i<Bindings().size();++i)
            {
                const auto& binding=Bindings()[i];
                auto* value=BindingValue(page,i,all);
                if(!value)
                {
                    if((all || !settings->hiddenPaths.empty() || RegionNeeded({"",binding.preset,Edges(binding.preset)})) &&
                        (binding.type || !boundFields[i]))missing=true;
                    continue;
                }
                if(binding.type){boundFields[i]=RegisterTypedRegion(value,binding.preset,binding.type);if(!boundFields[i])missing=true;continue;}
                void* nativeT=NativeTransformFromManaged(value,binding.gameObject);
                if(!nativeT){missing=true;continue;}
                const auto base=NativePath(nativeT,mainNativeTransform);if(base.empty() || Forbidden(base)){missing=true;continue;}
                if(binding.child)
                {
                    auto* rel=Relative(Resolve(NativeId(nativeT)),binding.child);
                    nativeT=NativePtr(rel);if(!nativeT){missing=true;continue;}
                }
                const auto path=NativePath(nativeT,mainNativeTransform);if(!ValidRegion(path,binding.preset)){missing=true;continue;}
                boundFields[i]=true;
                if(std::none_of(regions.begin(),regions.end(),[&](const Region& r){return r.path==path && r.preset==binding.preset;}))
                {
                    regions.push_back({path,binding.preset,Edges(binding.preset)});changed=true;
                    if(!partialRegions.empty() && RegionNeeded(regions.back()))InvalidateCoverage(path);
                }
            }
            if(page)allBindingsLoaded=!missing;
            if(changed)ReclassifyCachedRegions();
        }
        bool Covered(const std::string& path)
        {return std::any_of(covered.begin(),covered.end(),[&](const std::string& parent){return Within(path,parent);});}
        void PruneDrawingCache();
        void PruneLayoutCache();
        void ReclaimOnGrowth()
        {
            if(lastSweep==frameGeneration || (nodes.size()<nextNodeSweep && records.size()<nextRecordSweep))return;
            lastSweep=frameGeneration;PruneDrawingCache();PruneLayoutCache();
        }
        void DiscoverDrawings(Node& cached,void* object,void* nativeTransform,int anchorId,int anchorTransformId,
            const std::string& scopePath,void* knownGraphic,std::optional<DrawingMasks>& masks,void* reportedRenderer=nullptr)
        {
            const int transformId=cached.transform;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas,knownGraphic);
            cached.graphic=Id(graphic);cached.graphicToken=graphic;cached.canvasToken=canvas;
            const bool rect=HasRect(object);
            // When MaskOwnership is active, Unity registries and hooks track all live masks.
            void* smoothMask=nullptr;void* rectMask=nullptr;
            if(!maskOwnership.seeded)
            {
                if(!masks)masks=FindDrawingMasks(object,nativeTransform,rect,canvas!=nullptr);
                smoothMask=masks->smooth;rectMask=masks->rectangular;
            }
            cached.smoothMaskToken=smoothMask;cached.rectMaskToken=rectMask;
            const bool expected=ExpectedGraphic(object,graphic);
            struct Drawing {void* component;const char* kind;bool renderer=false,layoutOnly=false;};
            std::vector<Drawing> drawings;
            if(expected && canvas)drawings.push_back({canvas,"CanvasRenderer"});
            if(reportedRenderer)drawings.push_back({reportedRenderer,"Renderer",true});
            else if(auto* renderer=Component(object,"Renderer"))
            {
                drawings.push_back({renderer,"Renderer",true});
                // Preserve multiple drawing components on the same object.
                for(const char* type:{"ParticleSystemRenderer","MeshRenderer","SkinnedMeshRenderer","TrailRenderer","LineRenderer","SpriteRenderer","BillboardRenderer","GPUParticleSystemRenderer"})
                    if(auto* extra=Component(object,type))
                        if(std::none_of(drawings.begin(),drawings.end(),[&](const Drawing& d){return d.component==extra;}))
                            drawings.push_back({extra,type,true});
            }
            else if(auto* particles=Component(object,"ParticleSystemRenderer"))
                drawings.push_back({particles,"ParticleSystemRenderer",true});
            cached.hasRenderer=std::any_of(drawings.begin(),drawings.end(),[](const Drawing& d){return d.renderer;});
            // Non-drawing masks are cached only when registry tracking is inactive.
            if(drawings.empty() && smoothMask)drawings.push_back({smoothMask,"SmoothMask",false,true});
            if(drawings.empty() && rectMask)drawings.push_back({rectMask,"RectMask2D",false,true});
            bool newMask=false;
            for(const auto& drawing:drawings)
            {
                auto* component=drawing.component;
                const int id=Id(component);if(!id)continue;
                auto old=records.find(id);
                if(old==records.end() && records.size()>=RecordLimit)
                {
                    ReclaimOnGrowth();
                    if(records.size()>=RecordLimit)continue;
                }
                if(old==records.end() || old->second.token!=component || old->second.object!=cached.object || old->second.objectToken!=object || old->second.path!=cached.path ||
                    old->second.chain!=cached.chain || old->second.graphicToken!=graphic)
                {
                    if(old!=records.end())Restore(old->second);
                    Record r;r.id=id;r.object=cached.object;r.objectToken=object;r.transform=transformId;r.graphic=Id(graphic);r.graphicToken=graphic;
                    r.anchor=anchorId;r.anchorTransform=anchorTransformId;r.path=cached.path;r.scopePath=scopePath;r.kind=drawing.kind;r.match=cached.match;
                    r.renderer=drawing.renderer;r.token=component;r.chain=cached.chain;r.layoutOnly=drawing.layoutOnly;
                    auto& stored=records.insert_or_assign(id,std::move(r)).first->second;
                    SetRecordMasks(stored,smoothMask,rectMask);added.insert(id);
                    newMask|=smoothMask!=nullptr || rectMask!=nullptr;
                }
                else
                {
                    auto& r=old->second;
                    if(r.match.presets!=cached.match.presets){r.match=cached.match;added.insert(id);}
                    else if(!r.layoutOnly && HiddenNow(r) && !hiddenNativeById.count(id))added.insert(id);
                    if(r.smoothMaskToken!=smoothMask || r.rectMaskToken!=rectMask)
                    {
                        SetRecordMasks(r,smoothMask,rectMask);
                        newMask|=smoothMask!=nullptr || rectMask!=nullptr;
                    }
                }
            }
            if(newMask)
            {
                const auto layoutApplied=[](int id){
                    const auto layout=records.find(id);
                    return layout!=records.end() && layout->second.layoutRoot && layout->second.layout.changed &&
                        Resolve(id)==layout->second.token;
                };
                if(layoutApplied(transformId) || std::any_of(cached.chain.begin(),cached.chain.end(),
                    [&](const auto& edge){return layoutApplied(edge.second);}))
                    changedLayouts.insert(transformId);
            }
            // Keep each complete row together. The enclosing container is
            // animated independently, so it must retain its native position.
            const std::string teamContent="GrpMainPage/TeamBtnContainer/Content";
            if(Within(cached.path,teamContent) && cached.path.size()>teamContent.size() &&
                cached.path.find('/',teamContent.size()+1)==std::string::npos && records.size()<RecordLimit &&
                !records.count(transformId) && rect)
            {
                auto* managedT=Resolve(transformId);
                if(managedT)
                {
                    Record r;r.id=transformId;r.object=cached.object;r.objectToken=object;r.transform=transformId;r.token=managedT;
                    r.anchor=rootId;r.anchorTransform=rootTransformId;r.path=cached.path;r.kind="HUDLayout";
                    r.match=cached.match;r.match.unit=cached.path;r.chain=cached.chain;r.layoutOnly=r.layoutRoot=r.marginRoot=r.rect=r.rectKnown=true;
                    r.registryMasks=maskOwnership.seeded;
                    records.emplace(transformId,std::move(r));added.insert(transformId);layoutIds.push_back(transformId);layoutPaths.emplace(cached.path,transformId);
                }
            }
        }
        bool SamePlaybackDrawings(const Node& node,void* object,void* nativeTransform,void* knownGraphic,
            std::optional<DrawingMasks>& masks)
        {
            if(node.hasRenderer || Component(object,"Renderer") || Component(object,"ParticleSystemRenderer"))return false;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas,knownGraphic);
            if(graphic!=node.graphicToken || (graphic && canvas!=node.canvasToken))return false;
            if(maskOwnership.seeded)return true;
            masks=FindDrawingMasks(object,nativeTransform,HasRect(object),canvas!=nullptr);
            return masks->smooth==node.smoothMaskToken && masks->rectangular==node.rectMaskToken;
        }
        // The caller can only reuse a complete scan of a concrete transform.
        int DiscoverRegion(const Region& region,bool refresh=false,bool descendants=true,void* knownNativeTransform=nullptr,
            bool playback=false,bool structuralProbe=false,int reportedGraphic=0,void* reportedRenderer=nullptr)
        {
            const Region* scope=nullptr;
            for(const auto& candidate:regions)if(candidate.transform && Within(region.path,candidate.path)){scope=&candidate;break;}
            const int anchorId=scope?scope->object:rootId,anchorTransformId=scope?scope->transform:rootTransformId;
            const std::string scopePath=scope?scope->path:std::string{};
            if(scope && Resolve(scope->object)!=scope->token)return 0;
            void* anchorNative=scope?NativePtr(Resolve(scope->transform)):mainNativeTransform;
            if(!anchorNative)return 0;
            const auto relative=scope?(region.path==scopePath?std::string{}:region.path.substr(scopePath.size()+1)):region.path;
            void* startNative=knownNativeTransform;
            if(!startNative)
            {
                if(relative.empty())startNative=anchorNative;
                else startNative=NativePtr(Relative(Resolve(anchorTransformId),relative));
            }
            if(!refresh)attempted.insert(region.path);
            if(!startNative)return 0;
            struct Item{void* nativeTransform;std::string path;unsigned depth;};
            std::vector<Item> work{{startNative,region.path,0}};std::unordered_set<int> visited;
            bool complete=true,allDescendants=true;
            while(!work.empty() && visited.size()<NodeLimit)
            {
                auto item=std::move(work.back());work.pop_back();
                const int transformId=NativeId(item.nativeTransform);
                if(!transformId || !visited.insert(transformId).second || (!refresh && Covered(item.path)))
                {allDescendants=false;continue;}
                void* nativeGO=NativeOwner(item.nativeTransform);if(!nativeGO){allDescendants=false;continue;}
                const int objectId=NativeId(nativeGO);
                auto* object=Resolve(objectId);if(!object){allDescendants=false;continue;}
                if(!nodes.count(transformId))
                {
                    ReclaimOnGrowth();
                    if(nodes.size()>=NodeLimit){complete=false;continue;}
                }
                auto previous=nodes.find(transformId);
                const bool knownObject=previous!=nodes.end() && previous->second.nativeTransform==item.nativeTransform && previous->second.object==objectId;
                auto* graphic=item.depth==0?Resolve(reportedGraphic):nullptr;
                if(!graphic && knownObject)
                {
                    auto* cachedGraphic=Resolve(previous->second.graphic);
                    if(cachedGraphic==previous->second.graphicToken)graphic=cachedGraphic;
                }
                if(graphic && NativeOwner(NativePtr(graphic))!=nativeGO)graphic=nullptr;
                const bool hadDrawings=previous!=nodes.end() && !previous->second.minimalDrawingCache;
                const bool sameNode=playback && knownObject &&
                    previous->second.path==item.path && !previous->second.chain.empty() &&
                    previous->second.chain.back().second==anchorTransformId &&
                    NativeChainIntact(item.nativeTransform,previous->second.chain);
                Node fresh;
                Node& node=sameNode?previous->second:fresh;
                bool reuse=sameNode;
                if(!sameNode)
                {
                    node.transform=transformId;node.nativeTransform=item.nativeTransform;node.object=objectId;node.path=item.path;
                    if(structuralProbe && graphic)
                    {
                        node.graphic=Id(graphic);
                        node.graphicToken=graphic;
                    }
                    node.match=Classify(item.path,regions);
                    void* cur=item.nativeTransform;
                    for(unsigned depth=0;cur && cur!=anchorNative && depth<48;++depth)
                    {
                        void* parent=NativeParent(cur);
                        node.chain.push_back({NativeId(cur),NativeId(parent)});
                        cur=parent;
                    }
                    if(cur!=anchorNative){allDescendants=false;continue;}
                }
                if((effectiveMask&KeyHintsMask) && (node.match.presets&KeyHintAreas))
                {
                    const auto area=(node.match.presets&(uint32_t{1}<<UI::Team))?TeamHudPath:SkillHudPath;
                    const auto hint=FindKeyHint(transformId,item.nativeTransform,item.path,area);
                    reuse=reuse && hint.isHint==node.keyHint.isHint;
                    node.keyHint=hint;
                    if(hint.isHint && visibilityNativeRoots.insert(item.nativeTransform).second)
                    {visRootBloom.Insert(item.nativeTransform);nonVisParentCache.Clear();}
                    node.match.presets=(node.match.presets&~KeyHintsMask)|(hint.isHint?KeyHintsMask:0);
                }
                Node& cached=sameNode?node:(nodes[transformId]=std::move(fresh));
                if(!cached.match.presets){allDescendants=false;continue;}
                bool minimalDrawingCache=false;
                std::optional<DrawingMasks> masks;
                if(!(cached.match.presets&effectiveMask) && !CustomVisibilityOverlaps(cached.path))
                {
                    minimalDrawingCache=(cached.match.presets&KeyHintAreas) && !LayoutDemand();
                    bool inherited=scope && !scope->visibilityOnly && scope->preset==UI::QuestTracking;
                    if(!inherited && refresh && !descendants && cached.match.unit!=cached.path &&
                        !hadDrawings && settings->scale!=1)
                    {
                        const auto unit=layoutPaths.find(cached.match.unit);
                        if(unit!=layoutPaths.end() && std::any_of(cached.chain.begin(),cached.chain.end(),
                            [&](const auto& edge){return edge.second==unit->second;}))
                        {
                            const auto record=records.find(unit->second);
                            inherited=record!=records.end() && record->second.applyScale && Resolve(unit->second)==record->second.token;
                        }
                    }
                    if(inherited && !hadDrawings && settings->scale!=1)
                    {
                        if(maskOwnership.seeded)minimalDrawingCache=true;
                        else
                        {
                            const bool rect=HasRect(object);
                            const bool drawing=rect && (graphic || Component(object,"CanvasRenderer"));
                            masks=FindDrawingMasks(object,item.nativeTransform,rect,drawing);
                            minimalDrawingCache=!masks->smooth && !masks->rectangular;
                        }
                    }
                }
                if(minimalDrawingCache)
                {
                    partialRegions.insert(cached.match.unit);
                    if(!reuse || !cached.minimalDrawingCache)
                    {
                        if(!structuralProbe)
                        {
                            cached.graphicToken=(masks || maskOwnership.seeded)?graphic:GraphicOf(object,nullptr,graphic);
                            cached.graphic=Id(cached.graphicToken);
                        }
                        if(hadDrawings)
                            DiscoverDrawings(cached,object,item.nativeTransform,anchorId,anchorTransformId,scopePath,graphic,masks,reportedRenderer);
                    }
                }
                else if(!reuse || cached.minimalDrawingCache || !SamePlaybackDrawings(cached,object,item.nativeTransform,graphic,masks))
                    DiscoverDrawings(cached,object,item.nativeTransform,anchorId,anchorTransformId,scopePath,graphic,masks,reportedRenderer);
                cached.minimalDrawingCache=minimalDrawingCache;
                cached.discoveredFrame=frameGeneration;
                if(!descendants)continue;
                const int count=NativeChildCount(item.nativeTransform);
                if(count==0)continue;
                if(item.depth>=32 || count<0 || count>1024){allDescendants=false;continue;}
                for(int i=0;i<count;++i)
                {
                    void* child=NativeChild(item.nativeTransform,i);
                    if(!child){allDescendants=false;continue;}
                    const auto childName=NativeTransformName(child);
                    std::string childPath;
                    childPath.reserve(item.path.size()+1+childName.size());
                    childPath.append(item.path);childPath.push_back('/');childPath.append(childName.data(),childName.size());
                    work.push_back({child,std::move(childPath),item.depth+1});
                }
            }
            const bool finished=descendants && complete && work.empty() && records.size()<RecordLimit;
            if(!refresh && finished)covered.insert(region.path);
            return finished && allDescendants?NativeId(startNative):0;
        }
        void EnsureRegions(std::unordered_map<int,std::string>& scanned)
        {
            for(const auto& region:regions)
            {
                if(!RegionNeeded(region) || Covered(region.path) || attempted.count(region.path))continue;
                bool nested=false;
                for(const auto& other:regions)if(other.path!=region.path && RegionNeeded(other) && Within(region.path,other.path) && !attempted.count(other.path)){nested=true;break;}
                if(!nested)if(const int transform=DiscoverRegion(region))scanned.emplace(transform,region.path);
            }
        }
        // Trace owners can initialize before the main page, or outlive its replacement.
        struct CreatedTrace {int id;void* token;const char* type;};
        std::vector<CreatedTrace> createdTraces;
        void RememberCreatedTraces(const std::vector<VisualEvent>& events)
        {
            for(const auto& e:events)if(e.preset==UI::QuestTracking && e.type &&
                (std::string_view(e.type)=="MonoQuestTrace" || std::string_view(e.type)=="MonoQuestHintText"))
            {
                createdTraces.erase(std::remove_if(createdTraces.begin(),createdTraces.end(),[&](const auto& item){
                    return item.id==e.id || Resolve(item.id)!=item.token;
                }),createdTraces.end());
                if(Resolve(e.id)==e.token)createdTraces.push_back({e.id,e.token,e.type});
            }
        }
        void AdoptCreatedTraces()
        {
            for(const auto& trace:createdTraces)
                if(Resolve(trace.id)==trace.token)RegisterTypedRegion(trace.token,UI::QuestTracking,trace.type);
        }
        void RegisterVisualSources(const std::vector<VisualEvent>& events)
        {
            if(regions.empty())regions=FixedRegions();
            const auto interests=watchedPresets.load(std::memory_order_relaxed);
            for(const auto& event:events)if(event.preset!=UI::PresetCount && (interests&(uint32_t{1}<<event.preset)) && Resolve(event.id)==event.token)
                RegisterTypedRegion(event.token,event.preset,event.type);
        }
        void PruneDrawingCache()
        {
            activeHudNativeRoots.clear();
            for(auto it=records.begin();it!=records.end();)
                if(Resolve(it->first)!=it->second.token)
                {UnhideById(it->first,false);maskRecords.erase(it->first);it=records.erase(it);}else ++it;
            for(auto it=nodes.begin();it!=nodes.end();)
            {
                auto* m=Resolve(it->first);
                if(!m || NativePtr(m)!=it->second.nativeTransform)it=nodes.erase(it);else ++it;
            }
            nextNodeSweep=std::min(NodeLimit,nodes.size()+512);
            nextRecordSweep=std::min(RecordLimit,records.size()+512);
            RebuildHiddenBlooms();
            hiddenEffectsScanned.clear();
        }
        void PruneLayoutCache()
        {
            layoutIds.erase(std::remove_if(layoutIds.begin(),layoutIds.end(),[](int id){
                const auto it=records.find(id);
                if(it==records.end() || !it->second.layoutRoot)return true;
                if(Resolve(id)==it->second.token)return false;
                maskRecords.erase(id);records.erase(it);return true;
            }),layoutIds.end());
            for(auto it=layoutPaths.begin();it!=layoutPaths.end();)
                if(const auto r=records.find(it->second);r==records.end() || !r->second.layoutRoot || r->second.path!=it->first)
                    it=layoutPaths.erase(it);else ++it;
            for(auto it=unitBindings.begin();it!=unitBindings.end();)
                if(Resolve(it->second.transform)!=it->second.token)it=unitBindings.erase(it);else ++it;
        }
        void RefreshAdmissionRoots()
        {
            activeHudNativeRoots.clear();externalHudNativeRoots.clear();directHudNativeRoots.clear();scopedLayoutNativeRoots.clear();
            nonHudParentCache.Clear();
            hasSourceRegions=false;
            for(const auto& region:regions)
            {
                if(region.source || region.transform)hasSourceRegions=true;
                if(!region.transform)continue;
                if(void* nativeT=NativePtr(Resolve(region.transform)))
                {
                    if(!region.visibilityOnly)scopedLayoutNativeRoots.insert(nativeT);
                    if(DirectLayoutOnly(region))directHudNativeRoots.insert(nativeT);
                    else if(RegionNeeded(region))externalHudNativeRoots.insert(nativeT);
                }
            }
        }
        void RefreshVisibilityRoots()
        {
            visibilityNativeRoots.clear();visRootBloom.Clear();nonVisParentCache.Clear();
            if(!settings || restored)return;
            auto addVisRoot=[](void* nativeT){if(nativeT){visibilityNativeRoots.insert(nativeT);visRootBloom.Insert(nativeT);}};
            auto* rootManaged=Resolve(rootTransformId);
            for(const auto& region:regions)
            {
                if(!(effectiveMask&(uint32_t{1}<<region.preset)))continue;
                void* nativeT=region.transform?NativePtr(Resolve(region.transform)):NativePtr(Relative(rootManaged,region.path));
                addVisRoot(nativeT);
            }
            const auto mainLen=std::char_traits<char>::length(UI::MainPagePath);
            for(const auto& selected:settings->hiddenPaths)
            {
                if(selected==UI::MainPagePath)addVisRoot(mainNativeTransform);
                else if(Within(selected,UI::MainPagePath))
                    addVisRoot(NativePtr(Relative(rootManaged,selected.substr(mainLen+1))));
            }
            if(effectiveMask&KeyHintsMask)
                for(const auto& [id,node]:nodes)
                    if(node.keyHint.isHint && node.nativeTransform && NativePtr(Resolve(id))==node.nativeTransform)
                        addVisRoot(node.nativeTransform);
        }
        bool ExpiredRegion(const Region& r)
        {return (r.source && Resolve(r.source)!=r.sourceToken) || (r.transform && Resolve(r.object)!=r.token);}
        bool PruneRegions()
        {
            const auto oldRegions=regions.size();
            regions.erase(std::remove_if(regions.begin(),regions.end(),[](const Region& r){
                const bool dead=ExpiredRegion(r);
                if(dead){covered.erase(r.path);attempted.erase(r.path);}
                return dead;
            }),regions.end());
            if(regions.size()!=oldRegions)
            {
                RefreshAdmissionRoots();
                ReclassifyCachedRegions();
            }
            return regions.size()!=oldRegions;
        }
        void QueueStructuralNode(int id,void* nativeTransform,unsigned depth)
        {
            if(!id || !nativeTransform || pendingStructuralNodes.size()>=NodeLimit)return;
            auto [it,inserted]=queuedStructuralNodes.try_emplace(id,nativeTransform);
            if(!inserted && it->second==nativeTransform)return;
            it->second=nativeTransform;
            pendingStructuralNodes.push_back({id,nativeTransform,depth});
        }
        void DiscoverPendingStructure()
        {
            if(pendingStructuralNodes.empty())return;
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::microseconds(500);
            for(unsigned i=0;i<16 && !pendingStructuralNodes.empty();++i)
            {
                if(i && std::chrono::steady_clock::now()>=deadline)break;
                const auto probe=pendingStructuralNodes.front();pendingStructuralNodes.pop_front();
                const auto it=queuedStructuralNodes.find(probe.id);
                if(it==queuedStructuralNodes.end() || it->second!=probe.nativeTransform)continue;
                queuedStructuralNodes.erase(it);
                auto* managed=Resolve(probe.id);
                if(!managed || NativePtr(managed)!=probe.nativeTransform)continue;
                const auto path=NativePath(probe.nativeTransform,mainNativeTransform);
                if(Forbidden(path) || std::none_of(regions.begin(),regions.end(),[&](const Region& r){
                    return !r.transform && Within(path,r.path) && RegionNeeded(r);}))continue;
                const auto current=nodes.find(probe.id);
                if(current==nodes.end() || current->second.nativeTransform!=probe.nativeTransform ||
                    current->second.path!=path || current->second.discoveredFrame!=frameGeneration)
                    DiscoverRegion({path,UI::AllMainUi},true,false,probe.nativeTransform,false,true);
                auto cached=nodes.find(probe.id);
                if(cached==nodes.end() || cached->second.nativeTransform!=probe.nativeTransform)continue;
                const int count=NativeChildCount(probe.nativeTransform);
                if(probe.depth>=32 || count<0 || count>1024)continue;
                for(int child=0;child<count;++child)
                {
                    void* value=NativeChild(probe.nativeTransform,child);
                    QueueStructuralNode(NativeId(value),value,probe.depth+1);
                }
            }
        }
        bool NeedsQuestLayoutOrVisibility(const UI::Settings& config)
        {
            return config.scale!=1 || config.hiddenPresets[UI::QuestTracking] || config.hiddenPresets[UI::AllMainUi];
        }
        bool InheritsBoundLayout(const std::string& path,void* nativeTransform,int transformId,void* graphicComponent)
        {
            if(!maskOwnership.seeded || settings->scale==1 || SubtreeHasVisibilityTarget(path))return false;
            const auto match=Classify(path,regions);
            if(match.unit==path)return false;
            const auto layout=layoutPaths.find(match.unit);
            if(layout==layoutPaths.end())return false;
            const auto ownerIt=records.find(layout->second);
            if(ownerIt==records.end() || !ownerIt->second.applyScale || Resolve(ownerIt->second.transform)!=ownerIt->second.token)return false;
            void* ownerNative=NativePtr(ownerIt->second.token);
            if(!ownerNative)return false;
            bool underOwner=false;
            for(void* p=NativeParent(nativeTransform);p && p!=mainNativeTransform;p=NativeParent(p))
                if(p==ownerNative){underOwner=true;break;}
            if(!underOwner)return false;
            KeyHintState hint{};
            if((effectiveMask&KeyHintsMask) && (match.presets&KeyHintAreas))
            {
                const auto area=(match.presets&(uint32_t{1}<<UI::Team))?TeamHudPath:SkillHudPath;
                hint=FindKeyHint(transformId,nativeTransform,path,area);
                if(hint.isHint)return false;
            }
            // Cache a lightweight node so repeat enables on this graphic skip immediately.
            if(nodes.size()<NodeLimit)
            {
                Node n;
                n.transform=transformId;n.nativeTransform=nativeTransform;
                n.object=NativeId(NativeOwner(nativeTransform));
                n.graphic=Id(graphicComponent);n.graphicToken=graphicComponent;
                n.minimalDrawingCache=true;n.path=path;n.match=match;n.keyHint=hint;
                n.discoveredFrame=frameGeneration;
                for(void* cur=nativeTransform;cur && cur!=mainNativeTransform && n.chain.size()<48;)
                {
                    void* parent=NativeParent(cur);
                    n.chain.push_back({NativeId(cur),NativeId(parent)});
                    cur=parent;
                }
                nodes.insert_or_assign(transformId,std::move(n));
            }
            partialRegions.insert(match.unit);
            return true;
        }
        bool DiscoverVisuals(const std::vector<VisualEvent>& events,const std::unordered_map<int,std::string>& scanned,
            const std::vector<ReparentNotice>& reparents)
        {
            const bool questInterested=NeedsQuestLayoutOrVisibility(*settings);
            if(events.empty() && reparents.empty())return false;
            struct Request {std::string path;int transform;void* nativeTransform;bool subtree,playback;int graphic;bool drawingsOnly;};
            std::vector<Request> requests;
            std::unordered_map<int,size_t> requestIndex;
            auto request=[&](const std::string& path,int transform,void* nativeT,bool subtree,bool playback=false,int graphic=0,bool drawingsOnly=false){
                auto [it,inserted]=requestIndex.try_emplace(transform,requests.size());
                if(inserted)requests.push_back({path,transform,nativeT,subtree,playback,graphic,drawingsOnly});
                else {
                    auto& existing=requests[it->second];
                    if(subtree && existing.subtree)existing.drawingsOnly&=drawingsOnly;
                    else if(subtree)existing.drawingsOnly=drawingsOnly;
                    existing.subtree|=subtree;
                    existing.playback=existing.playback && playback;
                    if(graphic)existing.graphic=graphic;
                }
            };
            std::unordered_map<void*,std::string> eventPaths;
            std::unordered_set<void*> outside;
            std::unordered_set<int> scopedQuestRoots;
            bool scopedQuestTouched=false;
            if(mainNativeTransform)eventPaths.emplace(mainNativeTransform,"");
            for(const auto& scope:regions)if(scope.transform && Resolve(scope.object)==scope.token)
            {
                if(void* nativeT=NativePtr(Resolve(scope.transform)))
                {
                    eventPaths.emplace(nativeT,scope.path);
                    if(settings->scale!=1 && scope.preset==UI::QuestTracking && !scope.visibilityOnly)scopedQuestRoots.insert(scope.transform);
                }
            }
            auto eventPath=[&](auto&& self,void* nativeT,unsigned depth)->bool {
                if(eventPaths.count(nativeT))return true;
                if(!nativeT || depth>=48 || outside.count(nativeT))return false;
                void* parent=NativeParent(nativeT);
                if(!self(self,parent,depth+1)){outside.insert(nativeT);return false;}
                const auto name=NativeTransformName(nativeT);
                if(name.empty()){outside.insert(nativeT);return false;}
                const auto& prefix=eventPaths.at(parent);
                std::string full;
                full.reserve(prefix.size()+(prefix.empty()?0:1)+name.size());
                full.append(prefix);
                if(!prefix.empty())full.push_back('/');
                full.append(name.data(),name.size());
                eventPaths.emplace(nativeT,std::move(full));
                return true;
            };
            const auto registeredRegionCount=regions.size();
            auto coveredByInitialScan=[&](int transformId,void* nativeT,const std::string& path){
                if(scanned.empty() || regions.size()!=registeredRegionCount)return false;
                const auto node=nodes.find(transformId);
                if(node==nodes.end() || node->second.path!=path || node->second.nativeTransform!=nativeT)return false;
                for(void* t=nativeT;t;t=NativeParent(t))
                    if(const auto scan=scanned.find(NativeId(t));scan!=scanned.end() && Within(path,scan->second))return true;
                return false;
            };
            // Re-evaluate subtrees reparented from or into hidden HUD roots.
            for(const auto& moved:reparents)
            {
                auto* m=Resolve(moved.id);
                if(!m || NativePtr(m)!=moved.nativeTransform)continue;
                if(!eventPath(eventPath,moved.nativeTransform,0))continue;
                const auto& path=eventPaths.at(moved.nativeTransform);
                if(Forbidden(path))continue;
                if(SubtreeHasVisibilityTarget(path))
                    request(path,moved.id,moved.nativeTransform,true,false,0,!LayoutDemand() || maskOwnership.seeded);
                else if(effectiveMask&KeyHintsMask)
                {
                    for(void* t=moved.nativeTransform;t && t!=mainNativeTransform;t=NativeParent(t))
                    {
                        const auto n=nodes.find(NativeId(t));
                        if(n!=nodes.end() && n->second.nativeTransform==t && n->second.keyHint.isHint)
                        {request(path,moved.id,moved.nativeTransform,true,false,0,true);break;}
                    }
                }
            }
            for(const auto& event:events)
            {
                auto* component=Resolve(event.id);if(!component || component!=event.token)continue;
                void* nativeComp=NativePtr(component);if(!nativeComp)continue;
                void* nativeGO=event.gameObject?nativeComp:NativeOwner(nativeComp);
                void* nativeT=NativeTransformOf(nativeGO);if(!nativeT)continue;
                const int transformId=NativeId(nativeT),objectId=NativeId(nativeGO);
                if(scopedQuestRoots.count(transformId))scopedQuestTouched=true;
                if(const auto cached=nodes.find(transformId);cached!=nodes.end() && cached->second.nativeTransform==nativeT && cached->second.object==objectId)
                {
                    const auto& node=cached->second;
                    if(!node.chain.empty() && scopedQuestRoots.count(node.chain.back().second))scopedQuestTouched=true;
                    if(!event.subtree && node.graphic==event.id && node.graphicToken==component &&
                        NativeChainIntact(nativeT,node.chain))continue;
                }
                const bool onHud=eventPath(eventPath,nativeT,0);
                const auto scope=onHud?std::find_if(regions.begin(),regions.end(),[&](const Region& r){
                    return Within(eventPaths.at(nativeT),r.path) && RegionNeeded(r);
                }):regions.end();
                const bool internalSubtree=scope!=regions.end() && !scope->transform && event.subtree && event.preset==UI::PresetCount;
                const bool hasVisTarget=onHud && SubtreeHasVisibilityTarget(eventPaths.at(nativeT));
                bool hintBranch=false;
                if(internalSubtree && !hasVisTarget && (effectiveMask&KeyHintsMask))
                {
                    const auto& path=eventPaths.at(nativeT);
                    if(Within(path,SkillHudPath) || Within(path,TeamHudPath))
                    {
                        for(void* t=nativeT;t && t!=mainNativeTransform;t=NativeParent(t))
                        {
                            const auto n=nodes.find(NativeId(t));
                            if(n!=nodes.end() && n->second.nativeTransform==t && n->second.keyHint.isHint && Within(path,n->second.path))
                            {hintBranch=true;break;}
                        }
                    }
                }
                const bool structuralOnly=internalSubtree && !hasVisTarget && !hintBranch;
                const bool questBranch=structuralOnly && questInterested && std::any_of(regions.begin(),regions.end(),[&](const Region& r){
                    return r.preset==UI::QuestTracking && Within(eventPaths.at(nativeT),r.path);
                });
                if(structuralOnly && event.gameObject && !questBranch)
                {
                    if(Forbidden(eventPaths.at(nativeT)))continue;
                    partialRegions.insert(scope->path);
                    continue;
                }
                if(scope==regions.end())continue;
                const auto& path=eventPaths.at(nativeT);
                if(Forbidden(path))continue;
                if(!event.subtree && event.preset==UI::PresetCount &&
                    InheritsBoundLayout(path,nativeT,transformId,!event.gameObject?component:nullptr))
                    continue;
                if(event.rowId)
                {
                    auto* row=Resolve(event.rowId);
                    if(row!=event.rowToken)continue;
                    void* rowNativeT=NativeTransformFromManaged(row,false);
                    const auto relative=NativePath(rowNativeT,nativeT);
                    if(!relative.empty())
                    {
                        const auto rowPath=path+"/"+relative;
                        const int rowTransform=NativeId(rowNativeT);
                        if(!Forbidden(rowPath) && !InheritsBoundLayout(rowPath,rowNativeT,rowTransform,nullptr))
                        {
                            const bool drawingsOnly=SubtreeHasVisibilityTarget(rowPath) && (!LayoutDemand() || maskOwnership.seeded);
                            request(rowPath,rowTransform,rowNativeT,true,false,0,drawingsOnly);
                        }
                    }
                    continue;
                }
                if(structuralOnly)
                {
                    if(coveredByInitialScan(transformId,nativeT,path))continue;
                    partialRegions.insert(scope->path);
                    QueueStructuralNode(transformId,nativeT,0);
                }
                else
                {
                    // Dynamic effects in hidden regions only need concrete drawing components.
                    const bool drawingsOnly=event.drawingsOnly ||
                        (event.subtree && (event.gameObject || hintBranch) && (hasVisTarget || hintBranch) && (!LayoutDemand() || maskOwnership.seeded));
                    request(path,transformId,nativeT,event.subtree,event.playback,
                        !event.subtree && !event.gameObject && event.preset==UI::PresetCount?event.id:0,drawingsOnly);
                }
            }
            const auto discoverDrawingComponents=[&](void* rootNative,const std::string& rootPath){
                if(!api.drawingComponentsInChildren)return false;
                void* types[]={HudComponentType("Graphic"),HudComponentType("Renderer")};
                if(!types[0] || !types[1])return false;
                auto* rootObject=Resolve(NativeId(NativeOwner(rootNative)));
                if(!rootObject)return false;
                for(unsigned kind=0;kind<2;++kind)
                {
                    const bool graphic=kind==0;
                    auto* array=api.drawingComponentsInChildren(rootObject,types[kind],true,nullptr);
                    if(!array)return false;
                    // IL2CPP single-dimensional reference array, including inactive children.
                    const auto count=ReadField<size_t>(array,0x18);
                    if(count>NodeLimit)return false;
                    for(size_t i=0;i<count;++i)
                    {
                        auto* component=ReadField<void*>(array,0x20+i*sizeof(void*));
                        if(!component)continue;
                        void* nativeComp=NativePtr(component);
                        void* nativeGO=NativeOwner(nativeComp);
                        void* nativeT=NativeTransformOf(nativeGO);
                        const int id=NativeId(nativeT);
                        if(!id || !eventPath(eventPath,nativeT,0))continue;
                        const auto& path=eventPaths.at(nativeT);
                        if(!Within(path,rootPath) || Forbidden(path))continue;
                        auto* object=Resolve(NativeId(nativeGO));if(!object)continue;
                        auto* drawing=graphic?Component(object,"CanvasRenderer"):component;
                        if(!drawing)continue;
                        const auto known=records.find(Id(drawing));
                        if(known!=records.end() && known->second.token==drawing && known->second.objectToken==object &&
                            known->second.path==path && (!graphic || known->second.graphicToken==component) && Identity(known->second))
                        {
                            if(!known->second.layoutOnly && HiddenNow(known->second) && !hiddenNativeById.count(known->first))
                                added.insert(known->first);
                            continue;
                        }
                        DiscoverRegion({path,UI::AllMainUi},true,false,nativeT,false,false,graphic?Id(component):0,graphic?nullptr:component);
                    }
                }
                return true;
            };
            std::unordered_set<int> completedRequests,completedDrawingRequests;
            auto discover=[&](const Request& entry)
            {
                if(coveredByInitialScan(entry.transform,entry.nativeTransform,entry.path))return;
                for(void* anc=NativeParent(entry.nativeTransform);anc;anc=NativeParent(anc))
                {
                    const int ancId=NativeId(anc);
                    if(completedRequests.count(ancId) || (entry.drawingsOnly && completedDrawingRequests.count(ancId)))
                    {
                        const auto& scan=requests[requestIndex.at(ancId)];
                        if((!scan.playback || entry.playback) && Within(entry.path,scan.path))return;
                    }
                }
                auto* managed=Resolve(entry.transform);
                if(!managed || NativePtr(managed)!=entry.nativeTransform)return;
                if(entry.drawingsOnly)
                {
                    if(entry.playback)
                    {
                        const auto scannedIt=hiddenEffectsScanned.find(entry.nativeTransform);
                        if(scannedIt!=hiddenEffectsScanned.end() && scannedIt->second.first==entry.transform &&
                            scannedIt->second.second==NativeChildCount(entry.nativeTransform))
                        {
                            completedDrawingRequests.insert(entry.transform);
                            return;
                        }
                    }
                    if(discoverDrawingComponents(entry.nativeTransform,entry.path))
                    {
                        if(hiddenEffectsScanned.size()<NodeLimit)
                            hiddenEffectsScanned[entry.nativeTransform]={entry.transform,NativeChildCount(entry.nativeTransform)};
                        completedDrawingRequests.insert(entry.transform);
                        return;
                    }
                }
                if(const int scannedRoot=DiscoverRegion({entry.path,UI::AllMainUi},true,entry.subtree,entry.nativeTransform,
                    entry.playback,false,entry.graphic))
                    completedRequests.insert(scannedRoot);
                // A newly reported key graphic can own renderer-only children.
                if(!entry.subtree && (effectiveMask&KeyHintsMask))
                {
                    const auto node=nodes.find(entry.transform);
                    if(node!=nodes.end() && node->second.nativeTransform==entry.nativeTransform && node->second.keyHint.isHint)
                    {
                        if(NativeChildCount(entry.nativeTransform)>0 && !discoverDrawingComponents(entry.nativeTransform,entry.path))
                        {
                            const int count=NativeChildCount(entry.nativeTransform);
                            for(int i=0;count<=1024 && i<count;++i)
                            {
                                void* child=NativeChild(entry.nativeTransform,i);
                                QueueStructuralNode(NativeId(child),child,1);
                            }
                        }
                    }
                }
            };
            std::vector<size_t> nestedRequests;
            for(size_t index=0;index<requests.size();++index)
            {
                const auto& entry=requests[index];
                bool nested=false;
                for(void* anc=NativeParent(entry.nativeTransform);anc;anc=NativeParent(anc))
                {
                    if(const auto it=requestIndex.find(NativeId(anc));it!=requestIndex.end())
                    {
                        const auto& parent=requests[it->second];
                        if(parent.subtree && (!parent.playback || entry.playback) && Within(entry.path,parent.path))
                        {nested=true;break;}
                    }
                }
                if(nested)nestedRequests.push_back(index);
                else discover(entry);
            }
            for(size_t index:nestedRequests)discover(requests[index]);
            return scopedQuestTouched;
        }
        std::string MarginPath(const Region& region)
        {
            for(const char* path:{"GrpMainPage/MapInfo","GrpMainPage/ActionPanelContainer",
                "GrpMainPage/ChatArea/Chat/Content","GrpMainPage/GrpMainBtn/GrpMainToggle/GrpTopPanel","GrpMainPage/GameInfo/Layout"})
                if(Within(region.path,path))return path;
            return region.path;
        }
        bool SetLayoutChain(Record& r,void* nativeTransform)
        {
            r.chain.clear();
            void* anchorNative=r.layoutSource?NativePtr(Resolve(r.anchorTransform)):mainNativeTransform;
            if(!nativeTransform || !anchorNative)return false;
            void* cur=nativeTransform;
            for(unsigned depth=0;cur && cur!=anchorNative && depth<48;++depth)
            {
                void* parent=NativeParent(cur);
                if(r.layoutSource && parent==mainNativeTransform)return false;
                r.chain.push_back({NativeId(cur),NativeId(parent)});
                cur=parent;
            }
            return cur==anchorNative;
        }
        Record* CacheLayoutRoot(const std::string& path,const Match& match,bool margin,bool scale,const Region* scope=nullptr)
        {
            if(Forbidden(path) || path=="GrpMainPage")return nullptr;
            if(scope && scope->directLayout)SeedMaskOwnership();
            if(const auto cached=layoutPaths.find(path);cached!=layoutPaths.end())
            {
                auto& r=records.at(cached->second);
                if(scope)
                {
                    if(Resolve(r.id)!=r.token || Resolve(scope->object)!=scope->token)return nullptr;
                    if(!Identity(r))
                    {
                        RestoreLayout(r);
                        if(!SetLayoutChain(r,NativePtr(r.token)))return nullptr;
                        added.insert(r.id);
                    }
                    r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;r.registryMasks=scope->directLayout || maskOwnership.seeded;
                }
                r.match.presets|=match.presets;r.match.edges|=match.edges;
                r.match.topRight=r.match.topRight || match.topRight;r.marginRoot=r.marginRoot || margin;r.scaleRoot=r.scaleRoot || scale;return &r;
            }
            auto* transform=scope?Resolve(scope->transform):Relative(Resolve(rootTransformId),path);if(!transform)return nullptr;
            void* nativeT=NativePtr(transform);if(!nativeT)return nullptr;
            const int id=NativeId(nativeT);if(!id || records.count(id))return nullptr;
            void* nativeGO=NativeOwner(nativeT);
            auto* object=Resolve(NativeId(nativeGO));if(!object)return nullptr;
            const bool rect=HasRect(object);
            if(!rect && !scope)return nullptr;
            Record r;r.id=id;r.object=NativeId(nativeGO);r.objectToken=object;r.transform=id;r.token=transform;r.path=path;r.kind="HUDLayout";
            r.anchor=rootId;r.anchorTransform=rootTransformId;r.layoutOnly=r.layoutRoot=r.rectKnown=true;r.rect=rect;
            r.marginRoot=margin;r.scaleRoot=scale;r.match=match;r.match.unit=path;
            r.registryMasks=maskOwnership.seeded;
            if(scope)
            {
                r.anchor=r.anchorTransform=scope->canvasTransform;
                r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;r.registryMasks=scope->directLayout || maskOwnership.seeded;
            }
            if(!SetLayoutChain(r,nativeT))return nullptr;
            auto& stored=records.emplace(id,std::move(r)).first->second;
            if(!stored.registryMasks)SetRecordMasks(stored,UiComponent(object,rect,"SmoothMask"),UiComponent(object,rect,"RectMask2D"));
            added.insert(id);layoutIds.push_back(id);layoutPaths.emplace(path,id);return &stored;
        }
        void EnsureScopedQuestLayouts()
        {
            std::unordered_map<void*,const Region*> scopes;
            for(const auto& region:regions)
                if(region.preset==UI::QuestTracking && region.canvasTransform && !region.visibilityOnly &&
                    Resolve(region.source)==region.sourceToken && Resolve(region.object)==region.token)
                    if(void* nativeT=NativePtr(Resolve(region.transform)))
                        scopes.try_emplace(nativeT,&region);

            for(const auto& [nativeT,scope]:scopes)
            {
                void* canvasNative=NativePtr(Resolve(scope->canvasTransform));
                void* parent=NativeParent(nativeT);
                if(parent==pagesNativeTransform)continue;
                unsigned depth=0;
                for(;parent && parent!=canvasNative && parent!=mainNativeTransform && !scopes.count(parent) && depth<48;++depth)
                    parent=NativeParent(parent);
                if(parent!=canvasNative)continue;
                Match match;match.presets=QuestTrackingMask;
                CacheLayoutRoot(scope->path,match,false,true,scope);
            }
        }
        void EnsureLayoutRoots()
        {
            for(int id:layoutIds){auto& r=records.at(id);r.scaleRoot=false;r.match.topRight=false;}
            for(const auto& region:regions)
            {
                if(region.transform || region.preset==UI::Team || !MarginNeeded(region.edges))continue;
                Match match;match.presets=uint32_t{1}<<region.preset;match.edges=region.edges;
                CacheLayoutRoot(MarginPath(region),match,true,false);
            }
            if(settings->scale==1 && !settings->alignRightButtons)return;
            std::unordered_map<std::string,Match> requests;
            for(const auto& pair:records)
            {
                const auto& r=pair.second;if(r.layoutOnly || !r.scopePath.empty() || !LayoutNeeded(r.match) || r.match.unit.empty())continue;
                auto unit=Within(r.match.unit,"GrpMainPage/ChatArea/Chat/Content")?std::string("GrpMainPage/ChatArea/Chat/Content"):r.match.unit;
                if(settings->scale!=1 && (r.match.presets&QuestTrackingMask))
                    for(const auto& region:regions)
                        if(region.preset==UI::QuestTracking && !region.transform && Within(unit,region.path))unit=region.path;
                auto& match=requests[unit];match.presets|=r.match.presets;match.edges|=r.match.edges;match.topRight=match.topRight || r.match.topRight;
            }
            // Units containing other independent units are grouping containers.
            // Their children own scaling so no subtree receives the factor twice.
            for(const auto& request:requests)
            {
                const bool leaf=std::none_of(requests.begin(),requests.end(),[&](const auto& other){return other.first!=request.first && Within(other.first,request.first);});
                if(leaf || (request.second.topRight && settings->alignRightButtons))CacheLayoutRoot(request.first,request.second,false,leaf);
            }
            if(settings->scale!=1)EnsureScopedQuestLayouts();
            topRightLayoutIds.clear();
            topRightDrawings.clear();
            if(settings->alignRightButtons)
            {
                for(int id:layoutIds)if(records.at(id).match.topRight)topRightLayoutIds.push_back(id);
                for(const auto& pair:records)
                {
                    const auto& r=pair.second;
                    if(!r.layoutOnly && r.match.topRight && !r.match.unit.empty())
                        topRightDrawings[r.match.unit].push_back(r.id);
                }
            }
            else {topRightStates.clear();topRightAlignmentDirty=false;}
        }
        void SelectLayoutTargets()
        {
            for(int id:layoutIds)
            {
                auto& r=records.at(id);const bool scale=r.scaleRoot && settings->scale!=1;
                if(r.applyScale!=scale){r.applyScale=scale;layoutDirty.insert(r.id);}
                const bool target=LayoutNeeded(r);
                if(target!=r.layoutTarget)layoutDirty.insert(r.id);
                if(target && !r.rectKnown && Identity(r))
                {r.rect=HasRect(Resolve(r.object));r.rectKnown=true;}
                r.layoutTarget=target;
            }
        }
        void ObserveLayouts()
        {
            for(int id:layoutDirty)
            {
                auto& r=records.at(id);if(!r.layoutTarget || !Identity(r))continue;auto* transform=Resolve(r.transform);
                if(!r.layoutRoot && !Active(r.transform)){RestoreLayout(r);continue;}
                V3 scale{},local{};V2 position{};api.scale(transform,&scale,nullptr);api.local(transform,&local,nullptr);
                if(r.rect)api.position(transform,&position,nullptr);else position={local.x,local.y};
                Observe(r.layout,scale,position);r.currentPosition=position;r.local=local;layoutByTransform[r.transform]=&r;
            }
        }
        Matrix MatrixOf(int transform,unsigned depth=0)
        {
            if(!transform || transform==rootTransformId)return {};
            if(depth>48){invalidMatrices.insert(transform);return {};}
            auto cached=matrices.find(transform);if(cached!=matrices.end())return cached->second;
            auto* t=Resolve(transform);if(!t){invalidMatrices.insert(transform);return {};}
            V3 scale{},local{};Rotation rotation{};api.scale(t,&scale,nullptr);api.local(t,&local,nullptr);api.rotation(t,&rotation,nullptr);
            if(auto it=layoutByTransform.find(transform);it!=layoutByTransform.end())
            {auto& r=*it->second;scale=r.layout.scale;local.x+=r.layout.position.x-r.currentPosition.x;local.y+=r.layout.position.y-r.currentPosition.y;}
            if(std::abs(rotation.x)+std::abs(rotation.y)>.0001f || !std::isfinite(local.x) || !std::isfinite(local.y) || !std::isfinite(scale.x) || !std::isfinite(scale.y))invalidMatrices.insert(transform);
            const int parent=NativeId(NativeParent(NativePtr(t)));
            const auto result=Product(MatrixOf(parent,depth+1),Transform({local.x,local.y},scale,rotation));
            if(invalidMatrices.count(parent))invalidMatrices.insert(transform);matrices[transform]=result;return result;
        }
        struct Unit {int transform=0;V2 center{};bool active=false,visible=false,topRight=false;float alignment=0;};
        const UnitBinding* ResolveUnitBinding(const std::string& unitPath)
        {
            auto it=unitBindings.find(unitPath);
            if(it!=unitBindings.end())
            {
                auto* t=Resolve(it->second.transform);
                const bool buttonOk=!it->second.button || Resolve(it->second.button)==it->second.buttonToken;
                if(t && t==it->second.token && buttonOk && NativePath(NativePtr(t),mainNativeTransform)==unitPath)
                    return &it->second;
                unitBindings.erase(it);
            }
            auto* t=Relative(Resolve(rootTransformId),unitPath);
            if(!t)return nullptr;
            void* nativeT=NativePtr(t);
            if(!nativeT)return nullptr;
            UnitBinding binding;
            binding.transform=NativeId(nativeT);binding.token=t;
            binding.rect=HasRect(Resolve(NativeId(NativeOwner(nativeT))));
            binding.buttonToken=Relative(t,"Button");binding.button=Id(binding.buttonToken);
            return &unitBindings.emplace(unitPath,binding).first->second;
        }
        bool UnitVisibleNow(const std::string& unitPath)
        {
            const auto it=topRightDrawings.find(unitPath);
            if(it==topRightDrawings.end())return false;
            for(int id:it->second)
            {
                const auto r=records.find(id);
                if(r!=records.end() && !r->second.layoutOnly && !HiddenNow(r->second) && Active(r->second.transform))
                    return true;
            }
            return false;
        }
        bool ParentLinear(void* nativeTransform,const Record& r,std::unordered_map<int,Matrix>& cache,Matrix& result);
        bool CaptureTopRightStates(std::unordered_map<int,Matrix>& linears,std::vector<TopRightState>& out,bool& parentCollapsed)
        {
            out.clear();
            parentCollapsed=false;
            if(!settings || !settings->alignRightButtons || topRightLayoutIds.empty())return false;
            out.reserve(topRightLayoutIds.size());
            for(int id:topRightLayoutIds)
            {
                const auto it=records.find(id);
                if(it==records.end() || !it->second.layoutRoot || !it->second.match.topRight)continue;
                const auto& r=it->second;
                auto* transform=Resolve(r.transform);
                if(!transform || transform!=r.token)continue;
                void* nativeT=NativePtr(transform);
                if(!nativeT)continue;
                TopRightState state;
                state.id=r.layoutTarget?id:-id;
                if(const auto* binding=ResolveUnitBinding(r.match.unit))
                    state.active=Active(binding->transform) && (!binding->button || (Resolve(binding->button)==binding->buttonToken && Active(binding->button)));
                state.visible=state.active && UnitVisibleNow(r.match.unit);
                if(state.active)
                {
                    V2 current{};
                    if(r.rect)api.position(transform,&current,nullptr);
                    else {V3 local{};api.local(transform,&local,nullptr);current={local.x,local.y};}
                    state.baseX=(!r.layout.applied || !Near(current.x,r.layout.appliedPosition.x))?current.x:r.layout.position.x;
                    Matrix parent{};
                    if(!ParentLinear(nativeT,r,linears,parent) || std::abs(parent.a*parent.d-parent.b*parent.c)<.0001f)
                        parentCollapsed=true;
                    else state.parentScaleX=parent.a;
                }
                out.push_back(state);
            }
            return !out.empty();
        }
        bool SameTopRightStates(const std::vector<TopRightState>& a,const std::vector<TopRightState>& b)
        {
            if(a.size()!=b.size())return false;
            for(size_t i=0;i<a.size();++i)
            {
                if(a[i].id!=b[i].id || a[i].active!=b[i].active || a[i].visible!=b[i].visible)return false;
                if(a[i].active && (!Near(a[i].baseX,b[i].baseX) || !Near(a[i].parentScaleX,b[i].parentScaleX,.001f)))return false;
            }
            return true;
        }
        std::unordered_map<std::string,Unit> Units(bool* topRightSlotsActive=nullptr)
        {
            std::unordered_map<std::string,Unit> result;
            for(int id:layoutDirty)
            {
                const auto& r=records.at(id);if(!r.layoutTarget || r.layoutSource)continue;
                auto& unit=result[r.match.unit];unit.topRight=r.match.topRight;if(unit.transform)continue;
                const auto* binding=ResolveUnitBinding(r.match.unit);
                if(!binding)continue;
                unit.transform=binding->transform;
                if(settings->alignRightButtons)
                {
                    unit.center=Point(MatrixOf(unit.transform),{});
                    unit.active=Active(unit.transform) && (!binding->button || (Resolve(binding->button)==binding->buttonToken && Active(binding->button)));
                }
            }
            if(settings->alignRightButtons)
            {
                for(const auto& pair:records)
                {
                    const auto& r=pair.second;if(r.layoutOnly)continue;
                    auto it=result.find(r.match.unit);
                    if(it!=result.end() && it->second.topRight && !it->second.visible && !HiddenNow(r))it->second.visible=Active(r.transform);
                }
                std::vector<Unit*> slots;for(auto& pair:result)if(pair.second.topRight && pair.second.active)slots.push_back(&pair.second);
                if(topRightSlotsActive)*topRightSlotsActive=!slots.empty();
                std::sort(slots.begin(),slots.end(),[](const Unit* a,const Unit* b){return a->center.x<b->center.x;});
                const auto visible=static_cast<size_t>(std::count_if(slots.begin(),slots.end(),[](const Unit* unit){return unit->visible;}));
                size_t next=slots.size()-visible;for(auto* unit:slots)if(unit->visible)unit->alignment=slots[next++]->center.x-unit->center.x;
            }
            return result;
        }
        void ApplyLayouts()
        {
            ObserveLayouts();
            bool topRightSlotsActive=false;
            auto units=Units(&topRightSlotsActive);
            Rect rootRect{};api.rect(Resolve(rootTransformId),&rootRect,nullptr);
            const bool horizontal=rootRect.width-settings->marginLeft-settings->marginRight>1;
            const bool vertical=rootRect.height-settings->marginTop-settings->marginBottom>1;
            bool touchedTopRight=false;
            for(int id:layoutDirty)
            {
                auto& r=records.at(id);if(!r.layoutTarget || !Identity(r))continue;auto* transform=Resolve(r.transform);
                if(!r.layoutRoot && !Active(r.transform))continue;
                if(r.match.topRight && settings->alignRightButtons)
                {
                    touchedTopRight=true;
                    if(!topRightSlotsActive){topRightAlignmentDirty=true;continue;}
                }
                V2 shift{},delta{};
                if(!r.layoutSource)
                {
                    const int parent=NativeId(NativeParent(NativePtr(transform)));
                    const auto parentMatrix=MatrixOf(parent);if(invalidMatrices.count(parent))continue;
                    const auto unit=units.find(r.match.unit);if(unit==units.end() || !unit->second.transform)continue;
                    shift.x=unit->second.alignment;
                    if(horizontal && r.marginRoot)
                    {
                        if(r.match.edges&Left)shift.x+=settings->marginLeft;
                        if(r.match.edges&Right)shift.x-=settings->marginRight;
                    }
                    if(vertical && r.marginRoot){if(r.match.edges&Top)shift.y-=settings->marginTop;if(r.match.edges&Bottom)shift.y+=settings->marginBottom;}
                    if(!InverseVector(parentMatrix,shift,delta) || !Identity(r,true))continue;
                }
                r.canvasShift=shift;r.factor=r.applyScale?settings->scale:1.f;
                const V3 desiredScale{r.layout.scale.x*r.factor,r.layout.scale.y*r.factor,r.layout.scale.z};
                const auto desiredPosition=Add(r.layout.position,delta);
                V3 currentScale{};api.scale(transform,&currentScale,nullptr);
                if(!Same(currentScale,desiredScale)){api.setScale(transform,&desiredScale,nullptr);r.layout.changed=true;changedLayouts.insert(r.transform);}
                if(!Same(r.currentPosition,desiredPosition))
                {
                    if(r.rect)api.setPosition(transform,&desiredPosition,nullptr);
                    else {V3 localPosition=r.local;localPosition.x=desiredPosition.x;localPosition.y=desiredPosition.y;api.setLocal(transform,&localPosition,nullptr);}
                    r.layout.changed=true;changedLayouts.insert(r.transform);
                }
                api.scale(transform,&r.layout.appliedScale,nullptr);
                if(r.rect)api.position(transform,&r.layout.appliedPosition,nullptr);
                else {V3 current{};api.local(transform,&current,nullptr);r.layout.appliedPosition={current.x,current.y};}
                r.layout.applied=true;
            }
            maintainedLayouts.clear();
            for(int id:layoutIds)
            {
                const auto& r=records.at(id);
                if(r.layoutTarget && (r.applyScale || !Same(r.canvasShift,V2{})))maintainedLayouts.push_back(id);
            }
            if(touchedTopRight && settings->alignRightButtons && topRightSlotsActive)
            {
                std::unordered_map<int,Matrix> snapshotLinears;
                bool collapsed=false;
                const bool ok=CaptureTopRightStates(snapshotLinears,topRightStates,collapsed);
                const bool anyActive=ok && std::any_of(topRightStates.begin(),topRightStates.end(),[](const TopRightState& s){return s.active;});
                topRightAlignmentDirty=!anyActive || collapsed;
            }
        }
        void SyncTopRightAlignment(std::unordered_map<int,Matrix>& linears)
        {
            std::vector<TopRightState> current;
            bool parentCollapsed=false;
            if(!CaptureTopRightStates(linears,current,parentCollapsed))return;
            const bool anyActive=std::any_of(current.begin(),current.end(),[](const TopRightState& s){return s.active;});
            if(!anyActive || parentCollapsed){topRightAlignmentDirty=true;return;}
            if(!topRightAlignmentDirty && SameTopRightStates(current,topRightStates))return;
            matrices.clear();invalidMatrices.clear();layoutByTransform.clear();layoutDirty.clear();
            for(int id:topRightLayoutIds)layoutDirty.insert(id);
            SelectLayoutTargets();
            ApplyLayouts();
            linears.clear();
        }
        void UpdateHiddenDrawings(const std::unordered_set<int>& dirty)
        {
            for(int id:dirty)
            {
                const auto it=records.find(id);
                if(it==records.end()){UnhideById(id,true);continue;}
                const auto& r=it->second;
                if(!r.layoutOnly && HiddenNow(r))HideDrawing(r);
                else UnhideById(id,true);
            }
        }
        bool ParentLinear(void* nativeTransform,const Record& r,std::unordered_map<int,Matrix>& cache,Matrix& result)
        {
            result={};
            if(!NativeChainIntact(nativeTransform,r.chain))return false;
            for(auto edge=r.chain.rbegin();edge!=r.chain.rend();++edge)
            {
                const int id=edge->second;if(id==rootTransformId)continue;
                if(const auto found=cache.find(id);found!=cache.end()){result=found->second;continue;}
                auto* transform=Resolve(id);if(!transform)return false;
                V3 scale{};Rotation rotation{};api.scale(transform,&scale,nullptr);api.rotation(transform,&rotation,nullptr);
                if(!std::isfinite(scale.x) || !std::isfinite(scale.y) || std::abs(rotation.x)+std::abs(rotation.y)>.0001f)return false;
                result=Product(result,Transform({},scale,rotation));cache.emplace(id,result);
            }
            return true;
        }
        void MaintainLayouts()
        {
            if(maskOwnership.seeded && !LayoutDemand()){maskOwnership={};maskBelowBloom.Clear();}
            if(!settings || restored || faulted.load() || !LayoutDemand())return;
            if(maintainedLayouts.empty() && (!settings->alignRightButtons || topRightLayoutIds.empty()))return;
            if(Resolve(rootId)!=rootToken)return;
            const bool mainActive=NativeIsActive(NativePtr(rootToken));
            if(!mainActive)
            {
                if(wasMainActive && settings->alignRightButtons)topRightAlignmentDirty=true;
                wasMainActive=false;
                if(scopedLayoutNativeRoots.empty())
                {
                    if(!changedLayouts.empty() || !maskOwnership.pending.empty())RefreshMasks();
                    return;
                }
            }
            else
            {
                if(!wasMainActive && settings->alignRightButtons)topRightAlignmentDirty=true;
                wasMainActive=true;
            }
            std::unordered_map<int,Matrix> linears;
            if(mainActive && settings->alignRightButtons && !topRightLayoutIds.empty())
                SyncTopRightAlignment(linears);
            // One controller owns each unit. Native animations keep all child
            // transforms; only the unit's position and scale are composed here.
            for(int id:maintainedLayouts)
            {
                const auto it=records.find(id);if(it==records.end())continue;
                auto& r=it->second;if(!r.layoutTarget || (!r.applyScale && Same(r.canvasShift,V2{})))continue;
                if(!r.layoutSource && !mainActive)continue;
                if(r.layoutSource && (!Identity(r) || Resolve(r.layoutSource)!=r.layoutSourceToken))
                {RestoreLayout(r);scopedLayoutsChanged=true;continue;}
                auto* transform=Resolve(r.transform);if(!transform || transform!=r.token)continue;
                void* nativeT=NativePtr(transform);if(!nativeT)continue;
                if(r.chain.empty() || NativeId(NativeParent(nativeT))!=r.chain.front().second)continue;
                V3 scale=r.layout.applied?r.layout.appliedScale:r.layout.scale;
                if(r.applyScale)
                {
                    api.scale(transform,&scale,nullptr);
                    if(r.layout.applied && r.canvasShift.x==0 && r.canvasShift.y==0 &&
                        Same(scale,r.layout.appliedScale) && Same(r.layout.position,r.layout.appliedPosition))continue;
                }
                V2 current{};V3 local{};
                if(r.rect)api.position(transform,&current,nullptr);
                else {api.local(transform,&local,nullptr);current={local.x,local.y};}
                Observe(r.layout,scale,current);
                V2 translation{};
                if(!r.layoutSource)
                {
                    if(Same(r.canvasShift,V2{}))
                    {
                        if(!NativeChainIntact(nativeT,r.chain))continue;
                    }
                    else
                    {
                        Matrix parent{};
                        if(!ParentLinear(nativeT,r,linears,parent) || !InverseVector(parent,r.canvasShift,translation))continue;
                    }
                }
                V3 desiredScale=scale;
                if(r.applyScale)
                    desiredScale={r.layout.scale.x*r.factor,r.layout.scale.y*r.factor,r.layout.scale.z};
                const auto desired=Add(r.layout.position,translation);
                if(r.applyScale && !Same(scale,desiredScale)){api.setScale(transform,&desiredScale,nullptr);r.layout.changed=true;changedLayouts.insert(r.transform);}
                if(!Same(current,desired))
                {
                    if(r.rect)api.setPosition(transform,&desired,nullptr);
                    else {local.x=desired.x;local.y=desired.y;api.setLocal(transform,&local,nullptr);}
                    r.layout.changed=true;changedLayouts.insert(r.transform);
                }
                r.layout.appliedPosition=desired;if(r.applyScale)r.layout.appliedScale=desiredScale;r.layout.applied=true;
            }
            RefreshMasks();
        }
        void Export()
        {
            std::ofstream file(Support::PluginDirectory()/L"ui-tree.txt",std::ios::binary|std::ios::trunc);if(!file)return;
            file<<"# MainUICustomizer: activeSelf<TAB>absolute UI path; HUD layout metadata; no text contents.\n";
            std::unordered_map<int,const Record*> byTransform;
            for(const auto& pair:records)if(pair.second.layoutRoot || !byTransform.count(pair.second.transform))byTransform[pair.second.transform]=&pair.second;
            struct Item{void* nativeTransform;std::string path,scopePath;unsigned depth;};
            void* exportRoot=CanvasNativeTransform();
            std::vector<Item> work{{exportRoot?exportRoot:mainNativeTransform,exportRoot?"/Canvas":UI::MainPagePath,"",0}};size_t count=0;
            while(!work.empty() && count++<20000)
            {
                auto item=std::move(work.back());work.pop_back();if(!item.nativeTransform)continue;
                const int transform=NativeId(item.nativeTransform);
                void* nativeGO=NativeOwner(item.nativeTransform);
                auto* object=Resolve(NativeId(nativeGO));
                auto* managedT=Resolve(transform);
                if(Within(item.path,UI::MainPagePath))item.scopePath=item.path==UI::MainPagePath?std::string{}:item.path.substr(std::char_traits<char>::length(UI::MainPagePath)+1);
                for(const auto& scope:regions)if(scope.transform==transform && Resolve(scope.object)==scope.token){item.scopePath=scope.path;break;}
                const auto match=Classify(item.scopePath,regions);
                file<<(NativeActiveSelf(nativeGO)?1:0)<<'\t'<<item.path<<"\tapproved_region="<<(match.presets!=0);
                bool questHint=false;
                for(const char* type:QuestHintTypes)if(Component(object,type)){file<<"\tquest_component="<<type;questHint=true;}
                if(match.presets || questHint || byTransform.count(transform))
                {
                    file<<"\tid="<<transform<<"\tcomponents=";
                    for(const char* type:{"Image","RawImage","Text","SimpleText","SmoothMask","Mask","RectMask2D","Selectable","EventTrigger","ScrollRect",
                        "MonoActionBtn","MonoBaseSkillBtn","MonoTeamButtonContainer","MonoTeamBtn","MonoControlElement","Animator","ContentSizeFitter","HorizontalLayoutGroup","VerticalLayoutGroup","LayoutElement"})
                        if(Component(object,type))file<<type<<',';
                    if(!item.scopePath.empty())file<<"\tscope="<<item.scopePath;
                    if(managedT)
                    {
                        V3 local{},scale{};api.local(managedT,&local,nullptr);api.scale(managedT,&scale,nullptr);
                        file<<"\tlocal="<<local.x<<','<<local.y<<','<<local.z<<"\tscale="<<scale.x<<','<<scale.y<<','<<scale.z;
                        if(HasRect(object))
                        {
                            V2 anchored{};Rect rect{};api.position(managedT,&anchored,nullptr);api.rect(managedT,&rect,nullptr);
                            file<<"\tanchored="<<anchored.x<<','<<anchored.y<<"\trect="<<rect.x<<','<<rect.y<<','<<rect.width<<','<<rect.height;
                        }
                    }
                    if(const auto it=byTransform.find(transform);it!=byTransform.end())
                    {
                        const auto& r=*it->second;
                        file<<"\tkind="<<r.kind<<"\ttarget="<<r.layoutTarget<<"\tchanged="<<r.layout.changed
                            <<"\tbaseline="<<r.layout.position.x<<','<<r.layout.position.y
                            <<"\tapplied="<<r.layout.appliedPosition.x<<','<<r.layout.appliedPosition.y
                            <<"\tscale_baseline="<<r.layout.scale.x<<','<<r.layout.scale.y<<','<<r.layout.scale.z
                            <<"\tscale_applied="<<r.layout.appliedScale.x<<','<<r.layout.appliedScale.y<<','<<r.layout.appliedScale.z;
                        if(r.layoutRoot)file<<"\tscale_unit="<<r.scaleRoot<<"\tmargin_region="<<r.marginRoot<<"\tfactor="<<r.factor;
                    }
                }
                file<<'\n';
                const int children=NativeChildCount(item.nativeTransform);if(item.depth>=48 || children<0 || children>4096)continue;
                for(int i=children-1;i>=0;--i)
                {
                    if(void* child=NativeChild(item.nativeTransform,i))
                    {
                        const auto name=NativeTransformName(child);
                        std::string nextPath=item.path+"/";nextPath.append(name.data(),name.size());
                        std::string nextScope;
                        if(!item.scopePath.empty()){nextScope=item.scopePath+"/";nextScope.append(name.data(),name.size());}
                        work.push_back({child,std::move(nextPath),std::move(nextScope),item.depth+1});
                    }
                }
            }
            if(!work.empty())file<<"# truncated: UI tree exceeded the export limit.\n";
        }
        uint32_t HiddenMask(const UI::Settings& value)
        {uint32_t mask=0;const auto flags=UI::GetEffectiveHiddenPresets(value);for(unsigned i=0;i<UI::PresetCount;++i)if(flags[i])mask|=uint32_t{1}<<i;return mask;}
        uint32_t SourceInterests(const UI::Settings& value)
        {
            auto mask=HiddenMask(value);
            if(value.scale!=1 || !value.hiddenPaths.empty())
                mask|=QuestTrackingMask|(uint32_t{1}<<UI::Interaction);
            if(value.marginLeft!=0)mask|=QuestTrackingMask;
            return mask;
        }
        bool SameUi(const UI::Settings& a,const UI::Settings& b)
        {
            return a.scale==b.scale && a.alignRightButtons==b.alignRightButtons &&
                a.marginLeft==b.marginLeft && a.marginRight==b.marginRight && a.marginTop==b.marginTop && a.marginBottom==b.marginBottom &&
                a.hiddenPresets==b.hiddenPresets && a.hiddenPaths==b.hiddenPaths;
        }
        bool PathsTouch(const Record& r,const UI::Settings& value)
        {
            for(const auto& p:value.hiddenPaths)
            {if(p==UI::MainPagePath)return true;if(Within(p,UI::MainPagePath) && Within(r.path,p.substr(std::char_traits<char>::length(UI::MainPagePath)+1)))return true;}
            return false;
        }
        void DrainVisualEvents(std::vector<VisualEvent>& events)
        {
            if(!haveVisualEvents.load(std::memory_order_acquire))return;
            std::lock_guard<std::mutex> lock(visualMutex);
            auto drain=[&](std::deque<VisualEvent>& order,size_t budget){
                while(budget-- && !order.empty())
                {
                    const auto& event=order.front();
                    events.push_back(event);
                    visualEvents.erase(event);
                    order.pop_front();
                }
            };
            drain(typedVisualOrder,typedVisualOrder.size());
            drain(visualOrder,VisualEventBudget);
            if(visualEvents.empty()){visualOrder.clear();haveVisualEvents.store(false,std::memory_order_release);}
        }
        void Update()
        {
            const auto next=std::atomic_load_explicit(&pending,std::memory_order_acquire);
            const int captured=pendingPage.exchange(0,std::memory_order_acq_rel);const auto command=commands.exchange(0,std::memory_order_acq_rel);
            std::vector<VisualEvent> events;
            DrainVisualEvents(events);
            RememberCreatedTraces(events);
            std::vector<ReparentNotice> reparents;
            if(!pendingReparents.empty())reparents.swap(pendingReparents);
            std::vector<int> releasedHidden;
            if(!releasedHiddenIds.empty())releasedHidden.swap(releasedHiddenIds);
            if(command&1)restoreToggled=!restoreToggled;
            const bool nextRestored=restoreToggled || holdRestoreDown.load(std::memory_order_acquire);
            const bool restoreChanged=nextRestored!=restored;
            const bool retiredSource=std::exchange(checkSourcesAfterFilter,false) && events.empty() &&
                std::any_of(regions.begin(),regions.end(),ExpiredRegion);
            const bool scopedLayoutChange=std::exchange(scopedLayoutsChanged,false) || retiredSource;
            if(next==settings && !captured && !command && !restoreChanged && !scopedLayoutChange &&
                pendingStructuralNodes.empty() && reparents.empty() && releasedHidden.empty() && events.empty())return;
            restored=nextRestored;
            const auto previous=settings;settings=next;
            const bool uiChanged=!previous || !SameUi(*previous,*settings);
            if(!uiChanged && !captured && !command && !restoreChanged && !scopedLayoutChange &&
                pendingStructuralNodes.empty() && reparents.empty() && releasedHidden.empty() && events.empty())return;
            visibilityDirty.clear();layoutDirty.clear();added.clear();
            bool force=!previous || captured!=0 || restoreChanged;
            const auto oldMask=effectiveMask;
            if(uiChanged)
            {
                effectiveMask=HiddenMask(*settings);
                if(previous)
                {
                    const auto resumed=SourceInterests(*settings)&~SourceInterests(*previous);
                    for(const auto& r:regions)
                        if(DirectLayoutOnly(r) || (r.visibilityOnly && !RegionNeeded(r)) ||
                            ((r.preset==UI::Interaction || r.preset==UI::QuestTracking) && (resumed&(uint32_t{1}<<r.preset))))
                            InvalidateCoverage(r.path);
                }
                if(!Demand() && !pendingStructuralNodes.empty())
                {
                    pendingStructuralNodes.clear();queuedStructuralNodes.clear();
                }
                RefreshAdmissionRoots();
                watchVisuals.store(Demand(),std::memory_order_release);
            }
            bool replaced=false;
            if(captured && !DiscoverRoot(captured,replaced))return;
            if(!Demand() && !(command&2))
            {
                if(uiChanged || restoreChanged)RestoreAll();
                return;
            }
            if(!captured && !DiscoverRoot(0,replaced))return;force=force || replaced;
            const auto regionCount=regions.size();
            const bool removedRegions=(retiredSource || !events.empty()) && PruneRegions();
            RegisterVisualSources(events);
            if((replaced || uiChanged) && (SourceInterests(*settings)&QuestTrackingMask))AdoptCreatedTraces();
            if(command&2){LoadRegions(true);MaintainLayouts();Export();ResetCache();LoadRegions(true);AdoptCreatedTraces();force=true;}
            if(faulted.load()){RestoreAll();return;}
            const bool startTrackingKeyHints=(effectiveMask&~oldMask&KeyHintsMask)!=0;
            if(startTrackingKeyHints){InvalidateCoverage(TeamHudPath);InvalidateCoverage(SkillHudPath);}
            if(uiChanged)
            {
                allBindingsLoaded=false;
                hiddenEffectsScanned.clear();
                for(auto it=partialRegions.begin();it!=partialRegions.end();)
                {
                    const auto match=Classify(*it,regions);
                    const bool needsLayout=previous && ((previous->scale==1 && settings->scale!=1) ||
                        (match.topRight && !previous->alignRightButtons && settings->alignRightButtons) ||
                        ((match.edges&Left) && !previous->marginLeft && settings->marginLeft) ||
                        ((match.edges&Right) && !previous->marginRight && settings->marginRight) ||
                        ((match.edges&Top) && !previous->marginTop && settings->marginTop) ||
                        ((match.edges&Bottom) && !previous->marginBottom && settings->marginBottom));
                    if(SubtreeHasVisibilityTarget(*it) || needsLayout)
                    {InvalidateCoverage(*it);it=partialRegions.erase(it);}
                    else ++it;
                }
            }
            if(LayoutDemand() && api.canvasRegistry && api.clipRegistry)SeedMaskOwnership();
            if(force || uiChanged || scopedLayoutChange || (!allBindingsLoaded && !events.empty()))LoadRegions();
            if(force || uiChanged || scopedLayoutChange || removedRegions || regionCount!=regions.size())RefreshVisibilityRoots();
            std::unordered_map<int,std::string> scanned;
            if(force || uiChanged || scopedLayoutChange || removedRegions || regionCount!=regions.size())EnsureRegions(scanned);
            const bool visualsChanged=DiscoverVisuals(events,scanned,reparents);
            DiscoverPendingStructure();
            for(int id:releasedHidden)if(records.count(id))added.insert(id);
            if(!force && !uiChanged && !scopedLayoutChange && !visualsChanged && !removedRegions && added.empty() && regionCount==regions.size())return;
            if(!force && !uiChanged && !restored && !scopedLayoutChange && !LayoutDemand())
            {
                UpdateHiddenDrawings(added);
                return;
            }
            const bool onlyKnownUnitDrawings=!force && !uiChanged && !restored && !scopedLayoutChange && !visualsChanged && !removedRegions &&
                regionCount==regions.size() && !added.empty() &&
                std::all_of(added.begin(),added.end(),[&](int id){
                    const auto it=records.find(id);
                    return it!=records.end() && !it->second.layoutRoot && !it->second.layoutOnly &&
                        it->second.scopePath.empty() && (!settings->alignRightButtons || !it->second.match.topRight) &&
                        layoutPaths.count(it->second.match.unit)!=0;
                });
            if(onlyKnownUnitDrawings)
            {
                UpdateHiddenDrawings(added);
                RefreshMasks();
                return;
            }
            PruneLayoutCache();
            EnsureLayoutRoots();
            if(restored){RestoreAll();return;}
            const UI::Settings defaults;const auto& old=previous?*previous:defaults;
            const auto hideChanged=oldMask^effectiveMask;
            const bool pathsChanged=old.hiddenPaths!=settings->hiddenPaths;
            const bool scaleChanged=old.scale!=settings->scale,alignChanged=old.alignRightButtons!=settings->alignRightButtons;
            const unsigned edges=(old.marginLeft!=settings->marginLeft?Left:0)|(old.marginRight!=settings->marginRight?Right:0)|
                (old.marginTop!=settings->marginTop?Top:0)|(old.marginBottom!=settings->marginBottom?Bottom:0);
            bool topVisibility=false;
            for(const auto& pair:records)
            {
                const auto& r=pair.second;const bool pathDirty=pathsChanged && (PathsTouch(r,old) || PathsTouch(r,*settings));
                const bool visibility=force || added.count(r.id) || (r.match.presets&hideChanged) || pathDirty;
                if(visibility){visibilityDirty.insert(r.id);if(r.match.topRight)topVisibility=true;}
                const bool layoutNeeded=LayoutNeeded(r);
                const bool layoutTargetChanged=r.layoutTarget!=layoutNeeded || r.applyScale!=(r.scaleRoot && settings->scale!=1);
                if(layoutTargetChanged || ((force || added.count(r.id) || scaleChanged || (r.match.edges&edges) || (r.match.topRight && alignChanged)) &&
                    (layoutNeeded || r.layout.changed)))layoutDirty.insert(r.id);
            }
            bool anyTopRightDirty=topVisibility;
            if(!anyTopRightDirty && (old.alignRightButtons || settings->alignRightButtons))
                for(int id:layoutDirty)if(const auto it=records.find(id);it!=records.end() && it->second.match.topRight){anyTopRightDirty=true;break;}
            if(anyTopRightDirty && (old.alignRightButtons || settings->alignRightButtons))
                for(const auto& pair:records)if(pair.second.match.topRight)layoutDirty.insert(pair.first);
            if(!layoutDirty.empty())
            {
                SelectLayoutTargets();
                for(int id:layoutDirty){auto& r=records.at(id);if(!r.layoutTarget && r.layout.changed)RestoreLayout(r);}
                const bool mainActive=rootToken && NativeIsActive(NativePtr(rootToken));
                if(settings->alignRightButtons && !mainActive)
                {
                    for(auto it=layoutDirty.begin();it!=layoutDirty.end();)
                    {
                        const auto r=records.find(*it);
                        if(r!=records.end() && r->second.layoutRoot && r->second.match.topRight && r->second.layoutTarget)
                        {topRightAlignmentDirty=true;it=layoutDirty.erase(it);}
                        else ++it;
                    }
                }
                if(LayoutDemand() && !layoutDirty.empty())ApplyLayouts();
            }
            UpdateHiddenDrawings(visibilityDirty);RefreshMasks();
        }

        void __fastcall OnAwake(void* page,void* method)
        {
            originalAwake(page,method);
            if(!ready.load(std::memory_order_acquire))return;
            Guard([&]{pendingPage.store(Id(page),std::memory_order_release);});
        }
        bool CanQueueVisual(UI::Preset preset)
        {
            if(applying || !ready.load(std::memory_order_acquire) ||
                (preset==UI::PresetCount ? !watchVisuals.load(std::memory_order_acquire) :
                    (preset!=UI::QuestTracking && !(watchedPresets.load(std::memory_order_acquire)&(uint32_t{1}<<preset)))))return false;
            const DWORD thread=uiThread.load();return !thread || thread==GetCurrentThreadId();
        }
        bool ShouldSkipQuestPrefabProbe(void* nativeT)
        {
            if(!nativeT)return true;
            void* prev=nullptr,*prev2=nullptr;
            for(void* t=nativeT;t && t!=canvasNativeTransform;t=NativeParent(t))
            {
                if(t==mainNativeTransform)
                {
                    if(prev && prev2 && NativeTransformName(prev)=="GrpMainPage")
                    {
                        const auto branch=NativeTransformName(prev2);
                        if(branch=="TeamBtnContainer" || branch=="ActionPanelContainer" || branch=="GrpMainBtn" ||
                            branch=="MapInfo" || branch=="ChatArea" || branch=="GameInfo" ||
                            branch=="InteePanel" || branch=="NetworkLatency")
                            return true;
                    }
                    return false;
                }
                if(t==pagesNativeTransform)return prev && NativeTransformName(prev)=="InLevelMapPage";
                prev2=prev;
                prev=t;
            }
            return false;
        }
        bool AcceptVisualSource(void* source,bool gameObject)
        {
            // Awake can establish new scopes at render.
            if(!mainNativeTransform || pendingPage.load(std::memory_order_acquire))return true;
            void* target=NativeTransformFromManaged(source,gameObject);
            if(!target)return false;
            const bool hasDirect=!directHudNativeRoots.empty();
            const bool hasExternal=!externalHudNativeRoots.empty();
            const bool hasActive=!activeHudNativeRoots.empty();
            void* immediateParent=NativeParent(target);
            if(!hasExternal && immediateParent && nonHudParentCache.Contains(immediateParent))return false;
            std::array<void*,49> ancestors;
            void* t=target;
            bool knownRegion=false;
            for(size_t depth=0;t && depth<ancestors.size();++depth,t=NativeParent(t))
            {
                ancestors[depth]=t;
                if(hasDirect && directHudNativeRoots.count(t))return false;
                if(hasExternal && externalHudNativeRoots.count(t))return true;
                if(hasActive && !knownRegion)knownRegion=activeHudNativeRoots.count(t)!=0;
                if(t==mainNativeTransform)
                {
                    if(knownRegion)return true;
                    const auto path=NativePath(target,mainNativeTransform);
                    if(Forbidden(path))return false;
                    for(const auto& region:regions)if(Within(path,region.path) && RegionNeeded(region))
                    {
                        const auto suffix=path.begin()+region.path.size();
                        const auto levels=static_cast<size_t>(std::count(suffix,path.end(),'/'));
                        if(levels<=depth)activeHudNativeRoots.insert(ancestors[levels]);
                        return true;
                    }
                    // Serialized HUD slots can be populated after Awake.
                    if(api.resolve(pageId,nullptr)!=pageToken)return false;
                    for(size_t i=0;i<Bindings().size();++i)
                    {
                        const auto& binding=Bindings()[i];
                        auto* value=BindingValue(pageToken,i);
                        if(!value)continue;
                        void* anchor=NativeTransformFromManaged(value,binding.gameObject);
                        if(anchor && binding.child)
                        {
                            auto* rel=Relative(api.resolve(NativeId(anchor),nullptr),binding.child);
                            anchor=NativePtr(rel);
                        }
                        if(anchor && std::find(ancestors.begin(),ancestors.begin()+depth,anchor)!=ancestors.begin()+depth)return true;
                    }
                    return false;
                }
                if(t==pagesNativeTransform || t==canvasNativeTransform)break;
            }
            if(!hasExternal && immediateParent && immediateParent!=mainNativeTransform &&
                immediateParent!=pagesNativeTransform && immediateParent!=canvasNativeTransform)
                nonHudParentCache.Insert(immediateParent);
            return false;
        }
        void RegisterQuestPrefab(void* nativeGO);
        bool QueueVisual(void* component,UI::Preset preset=UI::PresetCount,const char* type=nullptr,bool subtree=false,bool gameObject=false,bool playback=false,void* row=nullptr,bool newInstance=false)
        {
            if(!component || !CanQueueVisual(preset))return false;
            bool queued=false;
            try{Guard([&]{
                const bool accepted=preset!=UI::PresetCount || AcceptVisualSource(component,gameObject);
                if(newInstance && !gameObject && (watchedPresets.load(std::memory_order_relaxed)&QuestTrackingMask))
                {
                    void* nativeGO=NativeOwner(NativePtr(component));
                    void* nativeT=NativeTransformOf(nativeGO);
                    if(nativeT && !ShouldSkipQuestPrefabProbe(nativeT))
                        RegisterQuestPrefab(nativeGO);
                }
                if(!accepted)
                {if(hasSourceRegions && !checkSourcesAfterFilter)checkSourcesAfterFilter=true;return;}
                const int id=Id(component);if(!id)return;
                std::lock_guard<std::mutex> lock(visualMutex);
                const int rowId=Id(row);
                if(row && !rowId)return;
                const VisualEvent event{id,component,preset,type,subtree,gameObject,playback,rowId,row,false};
                auto [it,inserted]=visualEvents.insert(event);
                if(inserted)
                {
                    try{(preset==UI::PresetCount?visualOrder:typedVisualOrder).push_back(event);}
                    catch(...){visualEvents.erase(it);throw;}
                }
                haveVisualEvents.store(true,std::memory_order_release);queued=true;
            });}catch(...){}
            return queued;
        }
        void __fastcall OnGraphicEnable(void* graphic,void* method)
        {originalGraphicEnable(graphic,method);QueueVisual(graphic);}
        void __fastcall OnGraphicLightActivate(void* graphic,void* method)
        {originalGraphicLightActivate(graphic,method);QueueVisual(graphic);}
        void RegisterQuestPrefab(void* nativeGO)
        {
            if(!nativeGO)return;
            Guard([&]{
                if(CanUseNativeScriptLookup())
                {
                    uint32_t hitTag=TagNone;
                    void* nativeComp=FindNativeScriptComponent(nativeGO,TagAllQuestHints,&hitTag);
                    if(!nativeComp || !hitTag)return;
                    auto* object=api.resolve(NativeId(nativeGO),nullptr);
                    if(!object || !HasRect(object))return;
                    auto* marker=api.resolve(NativeId(nativeComp),nullptr);
                    if(!marker)return;
                    for(size_t i=0;i<std::size(QuestHintTypes);++i)
                        if(hitTag&(1u<<i))
                        {
                            QueueVisual(marker,UI::QuestTracking,QuestHintTypes[i],true);
                            return;
                        }
                    return;
                }
                auto* object=api.resolve(NativeId(nativeGO),nullptr);
                if(!object || !HasRect(object))return;
                for(const char* type:QuestHintTypes)if(auto* marker=Component(object,type))
                {
                    QueueVisual(marker,UI::QuestTracking,type,true);
                    return;
                }
            });
        }
        void* MountedEffect(void* effect)
        {return effect?ReadField<void*>(effect,0x20):nullptr;}
        bool QueueEffectInstance(void* effect,bool playback=false)
        {
            if(!effect || !CanQueueVisual(UI::PresetCount))return false;
            bool queued=false;
            Guard([&]{
                auto* instance=MountedEffect(effect);
                if(instance){QueueVisual(instance,UI::PresetCount,nullptr,true,true,playback,nullptr,false);queued=true;}
            });
            return queued;
        }
        void __fastcall OnEffectEnable(void* effect,void* method)
        {originalEffectEnable(effect,method);if(!QueueEffectInstance(effect,false))QueueVisual(effect,UI::PresetCount,nullptr,true);}
        void __fastcall OnEffectSetObject(void* effect,void* prefab,void* method)
        {originalEffectSetObject(effect,prefab,method);QueueEffectInstance(effect,false);}
        void __fastcall OnEffectPlay(void* effect,bool includeChildren,void* method)
        {originalEffectPlay(effect,includeChildren,method);QueueEffectInstance(effect,true);}
        void __fastcall OnFeatureEffectMount(void* effect,void* method)
        {originalFeatureEffectMount(effect,method);QueueEffectInstance(effect,false);}
        void __fastcall OnQuestEnable(void* quest,void* method)
        {originalQuestEnable(quest,method);QueueVisual(quest,UI::QuestTracking,"MonoQuestHintText",true);}
        void RegisterQuestSlot(void* owner,size_t field)
        {
            if(!owner || !CanQueueVisual(UI::QuestTracking))return;
            Guard([&]{
                auto* trace=ReadField<void*>(owner,field);
                if(trace && (!uiThread.load() || !KnownRegionSource(Id(trace),trace,UI::QuestTracking)))
                    QueueVisual(trace,UI::QuestTracking,"MonoQuestTrace",true);
            });
        }
        void __fastcall OnQuestOwnerReady(void* owner,void* method)
        {originalQuestOwnerReady(owner,method);RegisterQuestSlot(owner,questOwnerField);}
        void __fastcall OnQuestContextInit(void* owner,void* object,void* method)
        {originalQuestContextInit(owner,object,method);RegisterQuestSlot(owner,questContextField);}
        void QueueInteractionOption(void* panel,void* row)
        {
            if(!panel || !CanQueueVisual(UI::Interaction))return;
            Guard([&]{
                if(!uiThread.load() || !KnownRegionSource(Id(panel),panel,UI::Interaction))
                    QueueVisual(panel,UI::Interaction,"MonoInteePanel",true);
                else if(row && watchVisuals.load(std::memory_order_acquire))
                    QueueVisual(panel,UI::Interaction,"MonoInteePanel",true,false,false,row);
            });
        }
        void* __fastcall OnDialogAdd(void* panel,int index,void* method)
        {auto* result=originalDialogAdd(panel,index,method);QueueInteractionOption(panel,result);return result;}
        void* __fastcall OnPickupAdd(void* panel,int index,void* method)
        {auto* result=originalPickupAdd(panel,index,method);QueueInteractionOption(panel,result);return result;}
        void QueueInteeKeys(void* panel)
        {
            if(!panel)return;
            const bool trackPanel=CanQueueVisual(UI::Interaction);
            if(!trackPanel && !CanQueueVisual(UI::KeyHints))return;
            Guard([&]{
                if(trackPanel && !KnownRegionSource(Id(panel),panel,UI::Interaction))QueueVisual(panel,UI::Interaction,"MonoInteePanel",true);
                if(!watchVisuals.load(std::memory_order_acquire))return;
                for(size_t offset:{size_t{0x50},size_t{0x68}})
                    QueueVisual(ReadField<void*>(panel,offset),UI::PresetCount,nullptr,true);
            });
        }
        void __fastcall OnInteeKeyRefresh(void* panel,void* method)
        {originalInteeKeyRefresh(panel,method);QueueInteeKeys(panel);}
        void __fastcall OnInteeSwitchKeyRefresh(void* panel,void* method)
        {originalInteeSwitchKeyRefresh(panel,method);QueueInteeKeys(panel);}
        void* __fastcall OnPrefabInstance(void* plugin,int index,void* parent,void* mount,bool option,void* method)
        {auto* result=originalPrefabInstance(plugin,index,parent,mount,option,method);QueueVisual(result,UI::PresetCount,nullptr,true,false,false,nullptr,true);return result;}

        // Event-driven visibility hooks: zero steady-state per-frame polling.
        void __fastcall OnCRSetColor(void* nativeCR,const Color* color)
        {
            if(!hasHiddenCanvases.load(std::memory_order_acquire) || !hiddenCanvasBloom.MayContain(nativeCR) ||
                !color || uiThread.load(std::memory_order_relaxed)!=GetCurrentThreadId())
            {
                originalCRSetColor(nativeCR,color);
                return;
            }
            auto it=hiddenCanvases.find(nativeCR);
            if(it==hiddenCanvases.end())
            {
                originalCRSetColor(nativeCR,color);
                return;
            }
            if(NativeId(nativeCR)!=it->second.id)
            {
                if(!applying)
                {
                    auto entry=std::move(it->second);
                    hiddenCanvases.erase(it);
                    ReleaseCanvasEntry(nativeCR,std::move(entry),false);
                }
                originalCRSetColor(nativeCR,color);
                return;
            }
            if(std::isfinite(color->a))
            {
                it->second.savedAlpha=color->a;
                it->second.modified=true;
            }
            Color masked=*color;
            masked.a=0.f;
            originalCRSetColor(nativeCR,&masked);
        }
        void __fastcall OnCRClear(void* nativeCR)
        {
            originalCRClear(nativeCR);
            if(!hasHiddenCanvases.load(std::memory_order_acquire) || !hiddenCanvasBloom.MayContain(nativeCR) ||
                uiThread.load(std::memory_order_relaxed)!=GetCurrentThreadId())
                return;
            auto it=hiddenCanvases.find(nativeCR);
            if(it==hiddenCanvases.end())return;
            if(NativeId(nativeCR)!=it->second.id)
            {
                if(!applying)
                {
                    auto entry=std::move(it->second);
                    hiddenCanvases.erase(it);
                    ReleaseCanvasEntry(nativeCR,std::move(entry),false);
                }
                return;
            }
            it->second.savedAlpha=1.f;
            it->second.modified=true;
            const Color masked{1.f,1.f,1.f,0.f};
            originalCRSetColor(nativeCR,&masked);
        }
        void __fastcall OnRendererUpdate(void* nativeRenderer)
        {
            if(!hasHiddenRenderers.load(std::memory_order_acquire) || !hiddenRendererBloom.MayContain(nativeRenderer) ||
                uiThread.load(std::memory_order_relaxed)!=GetCurrentThreadId())
            {
                originalRendererUpdate(nativeRenderer);
                return;
            }
            auto it=hiddenRenderers.find(nativeRenderer);
            if(it==hiddenRenderers.end())
            {
                originalRendererUpdate(nativeRenderer);
                return;
            }
            if(NativeId(nativeRenderer)!=it->second.id)
            {
                if(!applying)
                {
                    auto entry=std::move(it->second);
                    hiddenRenderers.erase(it);
                    ReleaseRendererEntry(nativeRenderer,std::move(entry),false);
                }
                originalRendererUpdate(nativeRenderer);
                return;
            }
            SuppressNativeRenderer(nativeRenderer);
        }
        void __fastcall OnRender(void* method)
        {
            originalRender(method);if(!ready.load(std::memory_order_acquire) || applying)return;
            DWORD empty=0;uiThread.compare_exchange_strong(empty,GetCurrentThreadId());if(uiThread.load()!=GetCurrentThreadId())return;
            applying=true;bool ok=false;try{ok=Guard([]{ClearFrame();Update();MaintainLayouts();});}catch(...){}
            if(!ok){faulted.store(true);ready.store(false);try{RestoreAll();}catch(...){}}
            applying=false;
        }
        bool WatchingMaskLifecycle()
        {
            return uiThread.load(std::memory_order_relaxed)==GetCurrentThreadId() && maskOwnership.seeded;
        }
        struct Hook {void* target;void* callback;void** original;};
        enum class MaskNotice { Enable,Disable,Parent,Canvas };
        template<bool Rectangular,MaskNotice Notice> struct MaskLifecycle
        {
            inline static AwakeFn original=nullptr;
            static void __fastcall Invoke(void* mask,void* method)
            {
                if constexpr(Notice==MaskNotice::Disable)
                    if(mask && WatchingMaskLifecycle() && !maskOwnership.masks.empty())Guard([&]{ForgetMask(Id(mask),mask);});
                original(mask,method);
                if constexpr(Notice!=MaskNotice::Disable)
                {
                    if(!mask || !WatchingMaskLifecycle())return;
                    Guard([&]{
                        if constexpr(Notice==MaskNotice::Enable)TrackMask(mask,Rectangular);
                        else
                        {
                            const int id=Id(mask);
                            const auto it=maskOwnership.masks.find(id);
                            if(it!=maskOwnership.masks.end() && it->second.token==mask)maskOwnership.pending.insert(id);
                            else TrackMask(mask,Rectangular);
                        }
                    });
                }
            }
            static Hook Bind(void* address)
            {return {address,reinterpret_cast<void*>(&Invoke),reinterpret_cast<void**>(&original)};}
        };
        bool __fastcall OnNativeSetParent(void* movedNative,void* newParentNative,int flags)
        {
            const bool onUi=movedNative && !applying && ready.load(std::memory_order_acquire) &&
                uiThread.load(std::memory_order_relaxed)==GetCurrentThreadId();
            bool parentChanged=false,rebindMasks=false,releaseHidden=false;
            if(onUi)
            {
                Guard([&]{
                    parentChanged=NativeParent(movedNative)!=newParentNative;
                    if(!parentChanged)return;
                    rebindMasks=maskOwnership.seeded && maskBelowBloom.MayContain(movedNative) &&
                        maskOwnership.below.count(movedNative)!=0;
                    releaseHidden=hiddenBelowBloom.MayContain(movedNative) &&
                        ((hasHiddenCanvases.load(std::memory_order_relaxed) && hiddenCanvasBelow.count(movedNative)!=0) ||
                        (hasHiddenRenderers.load(std::memory_order_relaxed) && hiddenRendererBelow.count(movedNative)!=0));
                });
            }
            const bool result=originalSetParent(movedNative,newParentNative,flags);
            if(!onUi || !parentChanged)return result;
            Guard([&]{
                if(newParentNative && mainNativeTransform && !nonHudParentCache.Contains(newParentNative))
                {
                    bool underHud=false;
                    const bool hasExternal=!externalHudNativeRoots.empty();
                    for(void* t=newParentNative;t;t=NativeParent(t))
                    {
                        if(t==mainNativeTransform || (hasExternal && externalHudNativeRoots.count(t))){underHud=true;break;}
                        if(t==pagesNativeTransform || t==canvasNativeTransform)break;
                    }
                    if(underHud)nonHudParentCache.Clear();
                    else if(newParentNative!=pagesNativeTransform && newParentNative!=canvasNativeTransform)
                        nonHudParentCache.Insert(newParentNative);
                }
                if(rebindMasks)
                {
                    auto group=maskOwnership.below.find(movedNative);
                    if(group!=maskOwnership.below.end())
                        maskOwnership.pending.insert(group->second.begin(),group->second.end());
                }
                bool queueReparent=false;
                if(releaseHidden)
                {
                    nonVisParentCache.Clear();
                    hiddenEffectsScanned.clear();
                    // Immediately restore pooled drawings leaving a hidden branch.
                    if(auto group=hiddenCanvasBelow.find(movedNative);group!=hiddenCanvasBelow.end())
                    {
                        std::vector<void*> affected(group->second.begin(),group->second.end());
                        for(void* nativeComp:affected)
                        {
                            auto it=hiddenCanvases.find(nativeComp);
                            if(it==hiddenCanvases.end())continue;
                            auto entry=std::move(it->second);
                            hiddenCanvases.erase(it);
                            if(releasedHiddenIds.size()<RecordLimit)releasedHiddenIds.push_back(entry.id);
                            ReleaseCanvasEntry(nativeComp,std::move(entry),true);
                        }
                    }
                    if(auto group=hiddenRendererBelow.find(movedNative);group!=hiddenRendererBelow.end())
                    {
                        std::vector<void*> affected(group->second.begin(),group->second.end());
                        for(void* nativeComp:affected)
                        {
                            auto it=hiddenRenderers.find(nativeComp);
                            if(it==hiddenRenderers.end())continue;
                            auto entry=std::move(it->second);
                            hiddenRenderers.erase(it);
                            if(releasedHiddenIds.size()<RecordLimit)releasedHiddenIds.push_back(entry.id);
                            ReleaseRendererEntry(nativeComp,std::move(entry),true);
                        }
                    }
                    queueReparent=newParentNative!=nullptr && watchVisuals.load(std::memory_order_acquire);
                }
                else if(newParentNative && !visibilityNativeRoots.empty() && watchVisuals.load(std::memory_order_acquire) &&
                    !nonVisParentCache.Contains(newParentNative))
                {
                    for(void* t=newParentNative;t;t=NativeParent(t))
                    {
                        if(visRootBloom.MayContain(t) && visibilityNativeRoots.count(t)){queueReparent=true;break;}
                        if(t==mainNativeTransform || t==pagesNativeTransform || t==canvasNativeTransform)break;
                    }
                    if(queueReparent)
                    {
                        nonVisParentCache.Clear();
                        hiddenEffectsScanned.erase(newParentNative);
                    }
                    else if(newParentNative!=mainNativeTransform && newParentNative!=pagesNativeTransform &&
                        newParentNative!=canvasNativeTransform)
                    {
                        nonVisParentCache.Insert(newParentNative);
                    }
                }
                if(queueReparent && pendingReparents.size()<NodeLimit)
                    pendingReparents.push_back({NativeId(movedNative),movedNative});
            });
            return result;
        }
        bool Initialize(const Native::Profile& profile,uintptr_t base)
        {
            bool compatible=false;
            Guard([&]{const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);if(dos->e_magic!=IMAGE_DOS_SIGNATURE || dos->e_lfanew<=0 || dos->e_lfanew>0x1000)return;
                const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
                compatible=nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 &&
                    nt->OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
                    profile.MatchesFingerprint(nt->FileHeader.TimeDateStamp,nt->OptionalHeader.SizeOfImage);});
            if(!compatible)return false;bool valid=true;
            auto address=[&](const Native::Method& method)->void*{auto* p=reinterpret_cast<void*>(base+method.rva);const bool match=Support::MatchesEntryBytes(p,method.bytes);if(!match)valid=false;return match?p:nullptr;};
#define LOAD(field,method) api.field=reinterpret_cast<decltype(api.field)>(address(profile.method))
            questOwnerField=profile.questOwnerField;questContextField=profile.questContextField;
            LOAD(componentOfType,ComponentOfType);LOAD(typeFromName,TypeFromName);LOAD(drawingComponentsInChildren,DrawingComponentsInChildren);
            LOAD(canvasRegistry,CanvasRegistry);LOAD(clipRegistry,ClipRegistry);LOAD(gameObjectIsActive,GameObjectIsActive);
            LOAD(scriptClassName,MonoBehaviourGetScriptName);LOAD(unityFree,UnityFree);
            LOAD(className,ClassName);LOAD(classParent,ClassParent);
            LOAD(stringNew,StringNew);LOAD(find,FindObject);LOAD(resolve,FromId);LOAD(component,ComponentByName);LOAD(childPath,FindTransform);
            LOAD(scale,ReadScale);LOAD(local,ReadLocalPosition);LOAD(setScale,SetScale);
            LOAD(position,ReadPosition);LOAD(setPosition,SetPosition);LOAD(rect,ReadRect);LOAD(rotation,ReadRotation);
            LOAD(maskDirty,MaskSetParamsDirty);LOAD(maskRebuild,MaskRebuild);
            LOAD(rectClip,RectMaskPerformClipping);
#undef LOAD
            api.setLocal=reinterpret_cast<V3Set>(address(profile.SetLocalPosition));auto* target=address(profile.WillRender);auto* awake=address(profile.MainAwake);
            const Hook hooks[]={
                MaskLifecycle<false,MaskNotice::Enable>::Bind(address(profile.SmoothEnable)),
                MaskLifecycle<false,MaskNotice::Disable>::Bind(address(profile.SmoothDisable)),
                MaskLifecycle<false,MaskNotice::Parent>::Bind(address(profile.SmoothParent)),
                MaskLifecycle<false,MaskNotice::Canvas>::Bind(address(profile.SmoothCanvas)),
                MaskLifecycle<true,MaskNotice::Enable>::Bind(address(profile.RectEnable)),
                MaskLifecycle<true,MaskNotice::Disable>::Bind(address(profile.RectDisable)),
                MaskLifecycle<true,MaskNotice::Parent>::Bind(address(profile.RectParent)),
                MaskLifecycle<true,MaskNotice::Canvas>::Bind(address(profile.RectCanvas)),
                {address(profile.TransformSetParent),reinterpret_cast<void*>(&OnNativeSetParent),reinterpret_cast<void**>(&originalSetParent)},
                {address(profile.CanvasRendererSetColor),reinterpret_cast<void*>(&OnCRSetColor),reinterpret_cast<void**>(&originalCRSetColor)},
                {address(profile.CanvasRendererClear),reinterpret_cast<void*>(&OnCRClear),reinterpret_cast<void**>(&originalCRClear)},
                {address(profile.RendererUpdate),reinterpret_cast<void*>(&OnRendererUpdate),reinterpret_cast<void**>(&originalRendererUpdate)},
                {target,reinterpret_cast<void*>(&OnRender),reinterpret_cast<void**>(&originalRender)},
                {awake,reinterpret_cast<void*>(&OnAwake),reinterpret_cast<void**>(&originalAwake)},
                {address(profile.GraphicEnable),reinterpret_cast<void*>(&OnGraphicEnable),reinterpret_cast<void**>(&originalGraphicEnable)},
                {address(profile.GraphicLightActivate),reinterpret_cast<void*>(&OnGraphicLightActivate),reinterpret_cast<void**>(&originalGraphicLightActivate)},
                {address(profile.EffectEnable),reinterpret_cast<void*>(&OnEffectEnable),reinterpret_cast<void**>(&originalEffectEnable)},
                {address(profile.EffectSetObject),reinterpret_cast<void*>(&OnEffectSetObject),reinterpret_cast<void**>(&originalEffectSetObject)},
                {address(profile.EffectPlay),reinterpret_cast<void*>(&OnEffectPlay),reinterpret_cast<void**>(&originalEffectPlay)},
                {address(profile.FeatureEffectMount),reinterpret_cast<void*>(&OnFeatureEffectMount),reinterpret_cast<void**>(&originalFeatureEffectMount)},
                {address(profile.QuestContextInit),reinterpret_cast<void*>(&OnQuestContextInit),reinterpret_cast<void**>(&originalQuestContextInit)},
                {address(profile.QuestEnable),reinterpret_cast<void*>(&OnQuestEnable),reinterpret_cast<void**>(&originalQuestEnable)},
                {address(profile.QuestOwnerReady),reinterpret_cast<void*>(&OnQuestOwnerReady),reinterpret_cast<void**>(&originalQuestOwnerReady)},
                {address(profile.InteeDialogAdd),reinterpret_cast<void*>(&OnDialogAdd),reinterpret_cast<void**>(&originalDialogAdd)},
                {address(profile.InteePickupAdd),reinterpret_cast<void*>(&OnPickupAdd),reinterpret_cast<void**>(&originalPickupAdd)},
                {address(profile.InteeKeyRefresh),reinterpret_cast<void*>(&OnInteeKeyRefresh),reinterpret_cast<void**>(&originalInteeKeyRefresh)},
                {address(profile.InteeSwitchKeyRefresh),reinterpret_cast<void*>(&OnInteeSwitchKeyRefresh),reinterpret_cast<void**>(&originalInteeSwitchKeyRefresh)},
                {address(profile.PrefabInstance),reinterpret_cast<void*>(&OnPrefabInstance),reinterpret_cast<void**>(&originalPrefabInstance)}
            };
            if(!valid)return false;Support::HookSetupGuard setup;if(!setup || MH_Initialize()!=MH_OK)return false;
            auto rollback=[&]{for(const auto& hook:hooks){MH_DisableHook(hook.target);MH_RemoveHook(hook.target);}};
            for(const auto& hook:hooks)if(MH_CreateHook(hook.target,hook.callback,hook.original)!=MH_OK){rollback();return false;}
            for(const auto& hook:hooks)if(MH_EnableHook(hook.target)!=MH_OK){rollback();return false;}
            ready.store(true,std::memory_order_release);return true;
        }
        bool Reload()
        {
            std::ifstream file(Support::PluginDirectory()/L"config.ini",std::ios::binary);if(!file)return false;
            std::string text((std::istreambuf_iterator<char>(file)),{});UI::Settings next;std::string error;
            if(!file.bad() && text==acceptedConfig)return true;
            if(file.bad() || text.size()>262144 || !UI::ParseSettings(text,next,error))return false;
            const auto current=std::atomic_load_explicit(&pending,std::memory_order_acquire);
            if(!SameUi(*current,next) || current->restoreHotkey!=next.restoreHotkey ||
                current->exportHotkey!=next.exportHotkey || current->holdRestoreHotkey!=next.holdRestoreHotkey)
                Publish(std::make_shared<const UI::Settings>(std::move(next)));
            acceptedConfig=std::move(text);return true;
        }
    }
    void Publish(std::shared_ptr<const UI::Settings> value)
    {
        watchedPresets.store(SourceInterests(*value),std::memory_order_release);
        std::atomic_store_explicit(&pending,std::move(value),std::memory_order_release);
    }
    void Run(const Native::Profile& profile)
    {
        const auto directory=Support::PluginDirectory();if(directory.empty())return;
        auto notification=FindFirstChangeNotificationW(directory.c_str(),FALSE,FILE_NOTIFY_CHANGE_LAST_WRITE|FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_SIZE);
        Reload();
        if(!Initialize(profile,reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))))
        {
            if(notification!=INVALID_HANDLE_VALUE)FindCloseChangeNotification(notification);
            return;
        }
        bool restoreHeld=false,dumpHeld=false,reloadPending=false;uint64_t reloadAfter=0;
        std::array<uint64_t,XUSER_MAX_COUNT> retryPadAt{};
        uint64_t retryWatcherAt=0;
        for(;;)
        {
            const auto bindings=std::atomic_load_explicit(&pending,std::memory_order_acquire);
            const bool inputNeeded=bindings->restoreHotkey || bindings->exportHotkey || bindings->holdRestoreHotkey;
            DWORD timeout=inputNeeded?16:INFINITE;
            if(reloadPending)
            {
                const auto now=GetTickCount64();
                timeout=std::min(timeout,static_cast<DWORD>(now<reloadAfter?reloadAfter-now:0));
            }
            if(notification==INVALID_HANDLE_VALUE)
            {
                Sleep(std::min(timeout,DWORD{1000}));
                const auto now=GetTickCount64();
                if(now>=retryWatcherAt)
                {
                    notification=FindFirstChangeNotificationW(directory.c_str(),FALSE,FILE_NOTIFY_CHANGE_LAST_WRITE|FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_SIZE);
                    retryWatcherAt=now+1000;
                    if(notification!=INVALID_HANDLE_VALUE){reloadPending=true;reloadAfter=now+50;}
                }
            }
            else
            {
                const auto event=WaitForSingleObject(notification,timeout);
                if(event==WAIT_OBJECT_0)
                {reloadPending=true;reloadAfter=GetTickCount64()+50;}
                if(event==WAIT_FAILED || (event==WAIT_OBJECT_0 && !FindNextChangeNotification(notification)))
                {FindCloseChangeNotification(notification);notification=INVALID_HANDLE_VALUE;}
            }
            if(reloadPending && GetTickCount64()>=reloadAfter){reloadPending=false;Reload();}
            const auto keys=std::atomic_load_explicit(&pending,std::memory_order_acquire);
            DWORD foregroundPid=0;
            GetWindowThreadProcessId(GetForegroundWindow(),&foregroundPid);
            const bool foreground=foregroundPid==GetCurrentProcessId();
            std::array<XINPUT_GAMEPAD,XUSER_MAX_COUNT> pads{};
            if(foreground && (IsGamepadKey(keys->restoreHotkey) || IsGamepadKey(keys->exportHotkey) || IsGamepadKey(keys->holdRestoreHotkey)))
            {
                const auto now=GetTickCount64();
                for(DWORD i=0;i<XUSER_MAX_COUNT;++i)
                {
                    if(now<retryPadAt[i])continue;
                    XINPUT_STATE state{};
                    if(XInputGetState(i,&state)==ERROR_SUCCESS)pads[i]=state.Gamepad;
                    else retryPadAt[i]=now+1000;
                }
            }
            auto down=[&](int key){
                if(!foreground || !key)return false;
                if(IsGamepadKey(key))return std::any_of(pads.begin(),pads.end(),[&](const auto& pad){return GamepadKeyDown(key,pad);});
                return (GetAsyncKeyState(key)&0x8000)!=0;
            };
            const bool restoreDown=down(keys->restoreHotkey),dumpDown=down(keys->exportHotkey);
            holdRestoreDown.store(down(keys->holdRestoreHotkey),std::memory_order_release);
            if(restoreDown && !restoreHeld)commands.fetch_or(1,std::memory_order_release);
            if(dumpDown && !dumpHeld)commands.fetch_or(2,std::memory_order_release);
            restoreHeld=restoreDown;dumpHeld=dumpDown;
        }
    }

}
