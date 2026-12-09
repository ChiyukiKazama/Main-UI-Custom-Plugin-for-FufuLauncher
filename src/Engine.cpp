// HUD drawing and complete-region layouts use separate per-page caches.
#include "Engine.h"
#include "ElementPolicy.h"
#include "LayoutMath.h"
#include "Native.h"
#include "Support.h"
#include "HookSetupGuard.h"
#include "HotkeyInput.h"
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <chrono>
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
        using IdFn=int(__fastcall*)(void*,void*);
        using ResolveFn=void*(__fastcall*)(int,void*);
        using NamedFn=void*(__fastcall*)(void*,void*,void*);
        using ChildFn=void*(__fastcall*)(void*,int,void*);
        using BoolGet=bool(__fastcall*)(void*,void*);
        using BoolSet=void(__fastcall*)(void*,bool,void*);
        using FloatSet=void(__fastcall*)(void*,float,void*);
        using ColorGet=void(__fastcall*)(void*,Color*,void*);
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
        using PrefabFn=void*(__fastcall*)(void*,int,void*,void*,void*);
        using RegistryFn=void*(__fastcall*)(void*);
        struct Api
        {
            NamedFn componentOfType=nullptr;
            ObjectFn typeFromName=nullptr;
            void* (__fastcall* drawingComponentsInChildren)(void*,void*,bool,void*)=nullptr;
            RegistryFn canvasRegistry=nullptr,clipRegistry=nullptr;
            StringFn stringNew=nullptr;ObjectFn find=nullptr,transform=nullptr,owner=nullptr,parent=nullptr,name=nullptr;
            IdFn id=nullptr,count=nullptr;ResolveFn resolve=nullptr;NamedFn component=nullptr,childPath=nullptr;ChildFn child=nullptr;
            BoolGet active=nullptr,rendererEnabled=nullptr;BoolSet setRendererEnabled=nullptr;
            ColorGet color=nullptr;FloatSet setAlpha=nullptr;
            V3Get scale=nullptr,local=nullptr;V3Set setScale=nullptr,setLocal=nullptr;
            V2Get position=nullptr;V2Set setPosition=nullptr;RectGet rect=nullptr;RotationGet rotation=nullptr;
            void* (__fastcall* mountedPrefab)(void*,int,void*)=nullptr;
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
        using QuestInitFn=void(__fastcall*)(void*,void*,void*);
        QuestInitFn originalQuestContextInit=nullptr;
        size_t questOwnerField=0,questContextField=0;
        PrefabFn originalPrefabInstance=nullptr;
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
        void* pagesTransform=nullptr;
        void* canvasTransformToken=nullptr;
        std::unordered_set<void*> externalHudRoots,directHudRoots;
        std::unordered_set<void*> activeHudRoots;
        bool checkSourcesAfterFilter=false;
        std::vector<int> layoutIds;
        std::vector<int> maintainedLayouts;
        std::unordered_map<std::string,int> layoutPaths;
        // Only concrete transforms on the current main page enter these bindings.
        struct CombatBindings
        {
            std::unordered_map<void*,std::string> areas;
            struct Branch {int id;std::string path;};
            std::unordered_map<void*,Branch> fallbacks;
            std::unordered_set<void*> branches;
            std::unordered_map<void*,bool> slotParents;
            std::unordered_map<void*,int> units,hints;
            std::unordered_map<void*,int> hintMembers,knownKeys,hintAncestors;
            std::unordered_map<int,std::pair<int,void*>> rowDigits;
            std::unordered_set<void*> visibleAreas;
            std::unordered_map<int,void*> reportedKeys,moved;
            std::unordered_map<int,std::pair<void*,bool>> createdUnits;
            // Only sources actually reported by Unity are indexed. A mount and its subsequent
            // plays use the same Transform even when different components report the event.
            struct Route {int id;std::vector<void*> chain;};
            std::unordered_map<void*,Route> routes;
            std::unordered_map<void*,std::unordered_set<void*>> routedBelow;
            bool hierarchyChanged=false,detached=false;
        } combat;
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
            bool alphaChanged=false,rendererChanged=false;
            float alpha=1;bool enabled=true;
            Layout layout;V3 local{};V2 currentPosition{},canvasShift{};float factor=1;
            void* token=nullptr;void* objectToken=nullptr;void* graphicToken=nullptr;void* smoothMaskToken=nullptr;void* rectMaskToken=nullptr;void* layoutSourceToken=nullptr;
        };
        std::unordered_map<int,Record> records;
        std::unordered_set<int> maskRecords;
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
        FrameCache<int> parents;
        FrameCache<bool> activeCache;
        std::unordered_map<int,Matrix> matrices;
        std::unordered_map<int,Record*> layoutByTransform;
        std::unordered_set<int> invalidMatrices;
        struct KeyHintState {void* teamPcGroup=nullptr;bool isHint=false;};
        struct Node
        {
            int transform=0,object=0,graphic=0;
            uint64_t discoveredFrame=0;
            void* transformToken=nullptr;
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
        std::unordered_set<int> hiddenDrawings;
        std::unordered_set<std::string> partialRegions;
        size_t nextNodeSweep=512,nextRecordSweep=512;
        constexpr size_t NodeLimit=8192,RecordLimit=4096;
        // Shape changes may arrive without Graphic activation (e.g. a renderer-only
        // hint). Inspect these descendants incrementally; direct graphics stay urgent.
        struct StructuralProbe {int id;void* token;unsigned depth;};
        std::deque<StructuralProbe> pendingStructuralNodes;
        std::unordered_map<int,void*> queuedStructuralNodes;
        uint64_t lastSweep=0;
        std::unordered_set<int> changedLayouts;
        void* rootToken=nullptr;
        void* pageToken=nullptr;
        template<class Fn> bool Guard(Fn&& fn)
        {__try{fn();return true;}__except(EXCEPTION_EXECUTE_HANDLER){return false;}}

        int Id(void* object){return object?api.id(object,nullptr):0;}
        void* Resolve(int id)
        {
            if(!id)return nullptr;
            if(const auto* cached=resolved.Find(id))return *cached;
            auto* object=api.resolve(id,nullptr);resolved.Store(id,object);return object;
        }
        void ClearFrame(){++frameGeneration;matrices.clear();invalidMatrices.clear();layoutByTransform.clear();}
        int Parent(int transform)
        {
            if(const auto* cached=parents.Find(transform))return *cached;
            auto* t=Resolve(transform);auto* p=t?api.parent(t,nullptr):nullptr;const int parent=Id(p);
            if(parent)resolved.Store(parent,p);
            parents.Store(transform,parent);return parent;
        }
        bool Active(int transform,int depth=0)
        {
            if(!transform)return true;if(depth>48)return false;
            if(const auto* cached=activeCache.Find(transform))return *cached;
            auto* t=Resolve(transform);auto* object=t?api.owner(t,nullptr):nullptr;
            const bool active=object && api.active(object,nullptr) && Active(Parent(transform),depth+1);
            activeCache.Store(transform,active);return active;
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
                {"MonoActionPanelContainer",{"MoleMole.MonoActionPanelContainer, Assembly-CSharp-firstpass"}},
                {"MonoQuestHintActiveController",{"MoleMole.MonoQuestHintActiveController, Assembly-CSharp"}},
                {"MonoHandbookQuestGuideHint",{"MoleMole.MonoHandbookQuestGuideHint, Assembly-CSharp"}},
                {"MonoReturnToQuestBtn",{"MoleMole.MonoReturnToQuestBtn, Assembly-CSharp"}},
                {"MonoInLevelMainPage",{"MoleMole.MonoInLevelMainPage, Assembly-CSharp"}},
                {"MonoActionBtnPanel",{"MoleMole.MonoActionBtnPanel, Assembly-CSharp"}},
                {"MonoTeamButtonContainer",{"MoleMole.MonoTeamButtonContainer, Assembly-CSharp"}},
                {"MonoInteePanel",{"MoleMole.MonoInteePanel, Assembly-CSharp"}},
                {"Graphic",{"UnityEngine.UI.Graphic, UnityEngine.UI"}},
                {"Image",{"UnityEngine.UI.Image, UnityEngine.UI"}},
                {"RawImage",{"UnityEngine.UI.RawImage, UnityEngine.UI"}},
                {"Text",{"UnityEngine.UI.Text, UnityEngine.UI"}},
                {"SmoothMask",{"UnityEngine.UI.SmoothMask, UnityEngine.UI"}},
                {"RectMask2D",{"UnityEngine.UI.RectMask2D, UnityEngine.UI"}},
                {"SimpleText",{"UnityEngine.UI.SimpleText, Assembly-CSharp-firstpass"}},
                {"Renderer",{"UnityEngine.Renderer, UnityEngine.CoreModule"}},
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
        void* Component(void* object,const char* type)
        {
            if(!object)return nullptr;
            if(api.componentOfType)
                if(auto* reflected=HudComponentType(type))return api.componentOfType(object,reflected,nullptr);
            auto* text=api.stringNew(type);return text?api.component(object,text,nullptr):nullptr;
        }
        // Native type names resolve through a hash table, but script names make
        // Unity scan every loaded MonoScript. UGUI graphics require CanvasRenderer;
        // masks, key markers and quest hints live on RectTransforms. Check the
        // native component first so unrelated effect nodes avoid script scans.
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
        DrawingMasks FindDrawingMasks(void* object,void* transform,bool rect,bool hasDrawing)
        {
            if(!rect)return {};
            const bool hasChildren=api.count(transform,nullptr)>0;
            // SmoothMask can fill the graphic on the same node. RectMask2D
            // clips descendants, so a childless rectangle needs no refresh.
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
        KeyHintState FindKeyHint(int transformId, std::string_view path, std::string_view area)
        {
            if(!transformId || path==area)return {};
            if(const auto hint=combat.hints.find(Resolve(transformId));hint!=combat.hints.end() && hint->second==transformId)return {nullptr,true};
            const int parentId=Parent(transformId);
            const auto parentPath=path.substr(0,path.rfind('/'));
            const auto parent=nodes.find(parentId);
            auto state=parent!=nodes.end() && parent->second.path==parentPath
                ?parent->second.keyHint:FindKeyHint(parentId,parentPath,area);
            if(state.isHint)return state;

            auto* transform=Resolve(transformId);
            if(!transform)return state;
            auto* object=api.owner(transform,nullptr);
            const bool rect=object && HasRect(object);
            state.isHint=transform==state.teamPcGroup || UiComponent(object,rect,"MonoControlElement")!=nullptr;
            if(!state.isHint && !state.teamPcGroup && rect && area==TeamHudPath)
            {
                // MonoTeamBtn serializes its keyboard number separately from the controller hint.
                if(auto* row=static_cast<unsigned char*>(Component(object,"MonoTeamBtn")))
                    state.teamPcGroup=*reinterpret_cast<void**>(row+Native::Combat72::TeamPcGroup);
            }
            return state;
        }
        std::string Name(void* object)
        {
            auto* s=static_cast<const unsigned char*>(api.name(object,nullptr));if(!s)return {};
            const int count=*reinterpret_cast<const int*>(s+16);if(count<=0 || count>512)return {};
            const auto* chars=reinterpret_cast<const wchar_t*>(s+20);
            const int bytes=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,chars,count,nullptr,0,nullptr,nullptr);if(bytes<=0)return {};
            std::string result(static_cast<size_t>(bytes),'\0');WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,chars,count,result.data(),bytes,nullptr,nullptr);return result;
        }
        std::string Path(void* transform,void* anchor)
        {
            std::string path;
            for(unsigned depth=0;transform && transform!=anchor && depth<48;++depth)
            {const auto name=Name(transform);if(name.empty())return {};path=name+(path.empty()?"":"/"+path);transform=api.parent(transform,nullptr);}
            return transform==anchor?path:std::string{};
        }
        void* Find(const char* path)
        {auto* text=api.stringNew(path);return text?api.find(text,nullptr):nullptr;}
        void* Relative(void* anchor,const std::string& path)
        {auto* text=api.stringNew(path.c_str());return anchor && text?api.childPath(anchor,text,nullptr):nullptr;}
        // GameObject.Find walks scene roots; keep the UI canvas while its ID is live.
        int canvasTransformId=0;void* canvasTransformCache=nullptr;
        void* CanvasTransform()
        {
            if(canvasTransformId && Resolve(canvasTransformId)==canvasTransformCache)return canvasTransformCache;
            auto* canvas=Find("/Canvas");auto* transform=canvas?api.transform(canvas,nullptr):nullptr;
            canvasTransformId=Id(transform);canvasTransformCache=transform;
            return transform;
        }
        bool Identity(const Record& record,bool full=false)
        {
            auto* component=Resolve(record.id);auto* object=Resolve(record.object);auto* anchor=Resolve(record.anchor);
            // A component's GameObject is fixed for its lifetime. A pooled
            // object's parent can change, so its parent chain is checked below.
            if(!component || component!=record.token || !object || object!=record.objectToken || !anchor)return false;
            if(!record.renderer && Resolve(record.graphic)!=record.graphicToken)return false;
            for(const auto& pair:record.chain)if(!Resolve(pair.first) || Parent(pair.first)!=pair.second)return false;
            if(full)
            {
                auto* anchorTransform=Resolve(record.anchorTransform);auto* transform=Resolve(record.transform);
                const auto relative=record.scopePath.empty()?record.path:
                    (record.path==record.scopePath?std::string{}:record.path.substr(record.scopePath.size()+1));
                if(!anchorTransform || !transform || Path(transform,anchorTransform)!=relative)return false;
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
        // Both 7.2 clients keep enabled masks in IndexedSet<T>. Its List<T>
        // holds the managed array at 0x10 and logical size at 0x18.
        template<class T> T ReadField(void* value,size_t offset)
        {return *reinterpret_cast<T*>(static_cast<unsigned char*>(value)+offset);}
        struct TrackedMask
        {
            void* token=nullptr;
            bool rectangular=false;
            std::vector<void*> ancestors;
        };
        struct MaskOwnership
        {
            bool seeded=false;
            std::unordered_map<int,TrackedMask> masks;
            std::unordered_map<void*,std::unordered_set<int>> below;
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
        void TrackMask(void* mask,bool rectangular)
        {
            const int id=Id(mask);
            if(!id)return;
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
            {
                TrackMask(ReadField<void*>(array,0x20+sizeof(void*)*i),rectangular);
            }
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
            // Process the final hierarchy once, before applying masks. Unity may
            // report the same reparent through both parent and canvas notifications.
            std::unordered_set<int> changedMasks;
            changedMasks.swap(maskOwnership.pending);
            for(int id:changedMasks)
            {
                auto it=maskOwnership.masks.find(id);
                if(it==maskOwnership.masks.end())continue;
                auto& mask=it->second;
                if(api.resolve(id,nullptr)!=mask.token){ForgetMask(id,mask.token);continue;}
                auto* object=api.owner(mask.token,nullptr);
                auto* t=object?api.transform(object,nullptr):nullptr;
                std::vector<void*> ancestors;
                bool underAppliedRoot=false;
                for(unsigned depth=0;t && depth<48;++depth,t=api.parent(t,nullptr))
                {
                    ancestors.push_back(t);
                    if(!underAppliedRoot)
                    {
                        auto r=records.find(Id(t));
                        underAppliedRoot=r!=records.end() && r->second.token==t && r->second.layoutRoot && r->second.layout.changed;
                    }
                }
                if(ancestors!=mask.ancestors)
                {
                    UnlinkMask(id,mask);
                    for(auto* ancestor:ancestors)maskOwnership.below[ancestor].insert(id);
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
                        if(!mask || mask!=(rectangular?r.rectMaskToken:r.smoothMaskToken) || !object || api.owner(mask,nullptr)!=object ||
                            api.transform(object,nullptr)!=Resolve(r.transform) || !Active(r.transform))return;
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
                const auto group=maskOwnership.below.find(it->second.token);
                if(group!=maskOwnership.below.end())owned.insert(group->second.begin(),group->second.end());
            }
            for(int id:owned)
            {
                auto it=maskOwnership.masks.find(id);
                if(it==maskOwnership.masks.end() || !refreshed.insert(id).second)continue;
                auto* mask=it->second.token;
                if(api.resolve(id,nullptr)!=mask){ForgetMask(id,mask);continue;}
                if(it->second.rectangular)
                {
                    api.rectClip(mask,nullptr);
                }
                else
                {
                    api.maskDirty(mask,nullptr);api.maskRebuild(mask,nullptr);
                }
            }
            changedLayouts.clear();
        }
        void Restore(Record& record)
        {
            if(!record.alphaChanged && !record.rendererChanged && !record.layout.changed)return;
            auto* component=Resolve(record.id);auto* object=Resolve(record.object);auto* transform=Resolve(record.transform);
            // A pooled visual may have left its old UI branch. Release only our
            // saved property on the exact same typed component, never a new ID owner.
            if(!component || component!=record.token || !object || !transform || api.owner(component,nullptr)!=object ||
                api.transform(object,nullptr)!=transform ||
                (!record.renderer && Resolve(record.graphic)!=record.graphicToken))return;
            if(record.alphaChanged)
            {Color color{};api.color(component,&color,nullptr);if(Near(color.a,0,.00001f))api.setAlpha(component,record.alpha,nullptr);record.alphaChanged=false;}
            if(record.rendererChanged)
            {if(!api.rendererEnabled(component,nullptr))api.setRendererEnabled(component,record.enabled,nullptr);record.rendererChanged=false;}
            if(record.layout.changed && transform)
            {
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
        }
        void RestoreAll(){hiddenDrawings.clear();for(auto& pair:records)Guard([&]{Restore(pair.second);});RefreshMasks();}
        void RestoreLayout(Record& record)
        {auto layoutOnly=record;layoutOnly.alphaChanged=layoutOnly.rendererChanged=false;Restore(layoutOnly);record.layout=layoutOnly.layout;}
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
            externalHudRoots.clear();directHudRoots.clear();activeHudRoots.clear();combat={};
            RestoreAll();maskOwnership={};layoutIds.clear();layoutPaths.clear();maskRecords.clear();records.clear();nodes.clear();covered.clear();attempted.clear();unitBindings.clear();
            hiddenDrawings.clear();partialRegions.clear();nextNodeSweep=nextRecordSweep=512;
            maintainedLayouts.clear();
            pendingStructuralNodes.clear();queuedStructuralNodes.clear();
            regions.clear();boundFields.clear();visibilityDirty.clear();layoutDirty.clear();added.clear();ClearFrame();
        }
        bool DiscoverRoot(int captured,bool& replaced)
        {
            if(!captured && rootId && Resolve(rootId)==rootToken && Resolve(pageId)==pageToken)return true;
            auto* page=captured?Resolve(captured):nullptr;
            auto* root=page?api.owner(page,nullptr):Find(UI::MainPagePath);
            if(root && (Name(root)!="InLevelMainPage" || !(page=Component(root,"MonoInLevelMainPage"))))return false;
            const int id=Id(root);
            if(root!=rootToken || id!=rootId || page!=pageToken)
            {
                ResetCache();rootId=id;rootToken=root;pageToken=page;
                mainTransform=root?api.transform(root,nullptr):nullptr;
                pagesTransform=mainTransform?api.parent(mainTransform,nullptr):nullptr;
                canvasTransformToken=pagesTransform?api.parent(pagesTransform,nullptr):nullptr;
                rootTransformId=Id(mainTransform);pageId=Id(page);replaced=true;
            }
            return rootId && rootTransformId && pageId;
        }
        bool KnownRegionSource(int id,void* token,UI::Preset preset)
        {
            const auto matches=[&](const Region& r){return r.source==id && r.sourceToken==token && r.preset==preset;};
            // Tick can report the same trace every frame. Recheck its actual
            // registry entry directly, including after compaction or page replacement.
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
            auto* object=component?api.owner(component,nullptr):nullptr;
            if(!object || Component(object,type)!=component)return false;
            auto* transform=api.transform(object,nullptr);if(!transform)return false;
            Region region;region.preset=preset;region.edges=Edges(preset);region.source=source;region.sourceToken=component;
            region.path=Path(transform,Resolve(rootTransformId));
            if(region.path.empty())
            {
                // Some HUD hints are mounted on another page. Only this exact
                // typed component under the UI canvas may become an extra scope.
                auto* canvasTransform=CanvasTransform();
                if(!canvasTransform || transform==mainTransform || transform==pagesTransform ||
                    api.parent(transform,nullptr)==pagesTransform)return false;
                const auto canvasPath=Path(transform,canvasTransform);
                if(canvasPath.empty() || (preset==UI::QuestTracking &&
                    ("/"+canvasPath+"/").find("/InLevelMapPage/")!=std::string::npos))return false;
                region.object=Id(object);region.transform=Id(transform);region.token=object;
                region.canvasTransform=Id(canvasTransform);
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
                if(DirectLayoutOnly(regions.back()))directHudRoots.insert(transform);
                else if(regions.back().transform && RegionNeeded(regions.back()))externalHudRoots.insert(transform);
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
            return *reinterpret_cast<void**>(static_cast<unsigned char*>(page)+binding.offset);
        }
        void LoadRegions(bool all=false)
        {
            if(regions.empty())regions=FixedRegions();
            if(boundFields.empty())boundFields.resize(Bindings().size());
            auto* rootTransform=Resolve(rootTransformId);auto* page=Resolve(pageId);bool changed=false;
            if(page)for(size_t i=0;i<Bindings().size();++i)
            {
                const auto& binding=Bindings()[i];
                auto* value=BindingValue(page,i,all);
                if(!value)continue;
                if(binding.type){boundFields[i]=RegisterTypedRegion(value,binding.preset,binding.type);continue;}
                auto* object=value && !binding.gameObject?api.owner(value,nullptr):value;if(!object)continue;
                auto* transform=api.transform(object,nullptr);
                const auto base=Path(transform,rootTransform);if(base.empty() || Forbidden(base))continue;
                if(binding.child){transform=Relative(transform,binding.child);if(!transform)continue;}
                const auto path=Path(transform,rootTransform);if(!ValidRegion(path,binding.preset))continue;
                boundFields[i]=true;
                if(std::none_of(regions.begin(),regions.end(),[&](const Region& r){return r.path==path && r.preset==binding.preset;}))
                {
                    regions.push_back({path,binding.preset,Edges(binding.preset)});changed=true;
                    if(!partialRegions.empty() && RegionNeeded(regions.back()))InvalidateCoverage(path);
                }
            }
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
        void DiscoverDrawings(Node& cached,void* object,void* transform,int anchorId,int anchorTransformId,
            const std::string& scopePath,void* knownGraphic,std::optional<DrawingMasks>& masks,void* reportedRenderer=nullptr)
        {
            const int transformId=cached.transform;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas,knownGraphic);
            cached.graphic=Id(graphic);cached.graphicToken=graphic;cached.canvasToken=canvas;
            const bool rect=HasRect(object);
            if(!masks)masks=FindDrawingMasks(object,transform,rect,canvas!=nullptr);
            auto* smoothMask=masks->smooth;
            auto* rectMask=masks->rectangular;
            cached.smoothMaskToken=smoothMask;cached.rectMaskToken=rectMask;
            const bool expected=ExpectedGraphic(object,graphic);
            struct Drawing {void* component;const char* kind;bool renderer=false,layoutOnly=false;};
            std::vector<Drawing> drawings;
            if(expected && canvas)drawings.push_back({canvas,"CanvasRenderer"});
            // Every approved HUD region owns its descendant drawing
            // components. Renderer covers particles, meshes, trails and
            // lines without region-specific names or MonoUIEffect checks.
            if(reportedRenderer)drawings.push_back({reportedRenderer,"Renderer",true});
            else if(auto* renderer=Component(object,"Renderer"))
            {
                drawings.push_back({renderer,"Renderer",true});
                // Preserve multiple drawing components on the same object.
                for(const char* type:{"ParticleSystemRenderer","MeshRenderer","SkinnedMeshRenderer","TrailRenderer","LineRenderer","SpriteRenderer","BillboardRenderer","GPUParticleSystemRenderer"})if(auto* extra=Component(object,type))
                    if(std::none_of(drawings.begin(),drawings.end(),[&](const Drawing& d){return d.component==extra;}))
                        drawings.push_back({extra,type,true});
            }
            else if(auto* particles=Component(object,"ParticleSystemRenderer"))
                drawings.push_back({particles,"ParticleSystemRenderer",true});
            cached.hasRenderer=std::any_of(drawings.begin(),drawings.end(),[](const Drawing& d){return d.renderer;});
            // Non-drawing masks are cached for parameter refresh only.
            if(drawings.empty() && smoothMask)drawings.push_back({smoothMask,"SmoothMask",false,true});
            if(drawings.empty() && rectMask)drawings.push_back({rectMask,"RectMask2D",false,true});
            bool newMask=false;
            for(const auto& drawing:drawings)
            {
                auto* component=drawing.component;
                const int id=Id(component);auto old=records.find(id);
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
                    if(r.smoothMaskToken!=smoothMask || r.rectMaskToken!=rectMask)
                    {
                        SetRecordMasks(r,smoothMask,rectMask);
                        newMask|=smoothMask!=nullptr || rectMask!=nullptr;
                    }
                }
            }
            if(newMask)
            {
                // A dynamic fill can appear after its layout root was moved.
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
                Record r;r.id=transformId;r.object=cached.object;r.objectToken=object;r.transform=transformId;r.token=transform;
                r.anchor=rootId;r.anchorTransform=rootTransformId;r.path=cached.path;r.kind="HUDLayout";
                r.match=cached.match;r.match.unit=cached.path;r.chain=cached.chain;r.layoutOnly=r.layoutRoot=r.marginRoot=r.rect=r.rectKnown=true;
                records.emplace(transformId,std::move(r));added.insert(transformId);layoutIds.push_back(transformId);layoutPaths.emplace(cached.path,transformId);
            }
        }
        // A play notification can arrive without a mount, even after a nested child or
        // component was replaced. Reuse classifications, but check live drawing identities.
        bool SamePlaybackDrawings(const Node& node,void* object,void* transform,void* knownGraphic,
            std::optional<DrawingMasks>& masks)
        {
            if(node.hasRenderer || Component(object,"Renderer") || Component(object,"ParticleSystemRenderer"))return false;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas,knownGraphic);
            if(graphic!=node.graphicToken || (graphic && canvas!=node.canvasToken))return false;
            masks=FindDrawingMasks(object,transform,HasRect(object),canvas!=nullptr);
            return masks->smooth==node.smoothMaskToken && masks->rectangular==node.rectMaskToken;
        }
        // The caller can only reuse a complete scan of a concrete transform.
        int DiscoverRegion(const Region& region,bool refresh=false,bool descendants=true,void* knownTransform=nullptr,
            bool playback=false,bool structuralProbe=false,int reportedGraphic=0,void* reportedRenderer=nullptr)
        {
            const Region* scope=nullptr;
            for(const auto& candidate:regions)if(candidate.transform && Within(region.path,candidate.path)){scope=&candidate;break;}
            const int anchorId=scope?scope->object:rootId,anchorTransformId=scope?scope->transform:rootTransformId;
            const std::string scopePath=scope?scope->path:std::string{};
            if(scope && Resolve(scope->object)!=scope->token)return 0;
            auto* anchorTransform=Resolve(anchorTransformId);
            const auto relative=scope?(region.path==scopePath?std::string{}:region.path.substr(scopePath.size()+1)):region.path;
            auto* transform=knownTransform?knownTransform:(relative.empty()?anchorTransform:Relative(anchorTransform,relative));
            if(!refresh)attempted.insert(region.path);
            if(!transform)return 0;
            struct Item{void* transform;std::string path;unsigned depth;};
            std::vector<Item> work{{transform,region.path,0}};std::unordered_set<int> visited;
            bool complete=true,allDescendants=true;
            while(!work.empty() && visited.size()<NodeLimit)
            {
                auto item=std::move(work.back());work.pop_back();const int transformId=Id(item.transform);
                if(!transformId || !visited.insert(transformId).second || (!refresh && Covered(item.path)))
                {allDescendants=false;continue;}
                auto* object=api.owner(item.transform,nullptr);if(!object){allDescendants=false;continue;}
                const int objectId=Id(object);
                if(!nodes.count(transformId))
                {
                    ReclaimOnGrowth();
                    if(nodes.size()>=NodeLimit){complete=false;continue;}
                }
                auto previous=nodes.find(transformId);
                const bool knownObject=previous!=nodes.end() && previous->second.transformToken==item.transform && previous->second.object==objectId;
                auto* graphic=item.depth==0?Resolve(reportedGraphic):nullptr;
                if(!graphic && knownObject)
                {
                    auto* cachedGraphic=Resolve(previous->second.graphic);
                    if(cachedGraphic==previous->second.graphicToken)graphic=cachedGraphic;
                }
                // An enable event or a live cached Graphic can supply the
                // component directly. Unity permits only one per GameObject.
                if(graphic && api.owner(graphic,nullptr)!=object)graphic=nullptr;
                const bool hadDrawings=previous!=nodes.end() && !previous->second.minimalDrawingCache;
                const bool sameNode=playback && knownObject &&
                    previous->second.path==item.path && !previous->second.chain.empty() &&
                    previous->second.chain.back().second==anchorTransformId &&
                    std::all_of(previous->second.chain.begin(),previous->second.chain.end(),
                        [](const auto& edge){return Parent(edge.first)==edge.second;});
                Node fresh;
                Node& node=sameNode?previous->second:fresh;
                bool reuse=sameNode;
                if(!sameNode)
                {
                    node.transform=transformId;node.transformToken=item.transform;node.object=objectId;node.path=item.path;
                    if(structuralProbe && graphic)
                    {
                        node.graphic=Id(graphic);
                        node.graphicToken=graphic;
                    }
                    node.match=Classify(item.path,regions);
                    int current=transformId;
                    for(unsigned depth=0;current && current!=anchorTransformId && depth<48;++depth)
                    {const int parent=Parent(current);node.chain.push_back({current,parent});current=parent;}
                    if(current!=anchorTransformId){allDescendants=false;continue;}
                }
                if((effectiveMask&KeyHintsMask) && (node.match.presets&KeyHintAreas))
                {
                    const auto area=(node.match.presets&(uint32_t{1}<<UI::Team))?TeamHudPath:SkillHudPath;
                    const auto hint=FindKeyHint(transformId,item.path,area);
                    reuse=reuse && hint.isHint==node.keyHint.isHint;
                    node.keyHint=hint;
                    if(hint.isHint && !combat.hints.empty())combat.hintMembers[item.transform]=transformId;
                    else combat.hintMembers.erase(item.transform);
                    node.match.presets=(node.match.presets&~KeyHintsMask)|(hint.isHint?KeyHintsMask:0);
                }
                Node& cached=sameNode?node:(nodes[transformId]=std::move(fresh));
                if(!cached.match.presets){allDescendants=false;continue;}
                bool minimalDrawingCache=false;
                std::optional<DrawingMasks> masks;
                if(!(cached.match.presets&effectiveMask) && !CustomVisibilityOverlaps(cached.path))
                {
                    minimalDrawingCache=(cached.match.presets&KeyHintAreas) && !LayoutDemand();
                    // External quest layouts scale the typed root directly. Its children
                    // inherit that scale even on the very first registration.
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
                        const bool rect=HasRect(object);
                        const bool drawing=rect && (graphic || Component(object,"CanvasRenderer"));
                        masks=FindDrawingMasks(object,item.transform,rect,drawing);
                        minimalDrawingCache=!masks->smooth && !masks->rectangular;
                    }
                }
                if(minimalDrawingCache)
                {
                    partialRegions.insert(cached.match.unit);
                    if(!reuse || !cached.minimalDrawingCache)
                    {
                        // A non-hint needs no drawing lookup during the fallback walk.
                        // A future Graphic enable will identify a new or replaced component.
                        if(!structuralProbe)
                        {
                            cached.graphicToken=masks?graphic:GraphicOf(object,nullptr,graphic);
                            cached.graphic=Id(cached.graphicToken);
                        }
                        // A pooled object can lose its key marker while its drawing is still hidden.
                        if(hadDrawings)
                            DiscoverDrawings(cached,object,item.transform,anchorId,anchorTransformId,scopePath,graphic,masks,reportedRenderer);
                    }
                }
                else if(!reuse || cached.minimalDrawingCache || !SamePlaybackDrawings(cached,object,item.transform,graphic,masks))
                    DiscoverDrawings(cached,object,item.transform,anchorId,anchorTransformId,scopePath,graphic,masks,reportedRenderer);
                cached.minimalDrawingCache=minimalDrawingCache;
                cached.discoveredFrame=frameGeneration;
                if(!descendants)continue;
                const int count=api.count(item.transform,nullptr);
                if(count==0)continue;
                if(item.depth>=32 || count<0 || count>1024){allDescendants=false;continue;}
                for(int i=0;i<count;++i)
                {
                    auto* child=api.child(item.transform,i,nullptr);const int id=Id(child);
                    if(!child){allDescendants=false;continue;}
                    resolved.Store(id,child);parents.Store(id,transformId);
                    work.push_back({child,item.path+"/"+Name(child),item.depth+1});
                }
            }
            const bool finished=descendants && complete && work.empty() && records.size()<RecordLimit;
            if(!refresh && finished)covered.insert(region.path);
            return finished && allDescendants?Id(transform):0;
        }
        bool BoundCombatPath(const std::string& path)
        {
            for(const auto& branch:combat.fallbacks)if(Within(path,branch.second.path))return false;
            for(const auto& area:combat.areas)if(Within(path,area.second))return true;
            return false;
        }
        void EnsureRegions(std::unordered_map<int,std::string>& scanned)
        {
            for(const auto& region:regions)
            {
                if(!RegionNeeded(region) || Covered(region.path) || attempted.count(region.path))continue;
                if((region.preset==UI::Team || region.preset==UI::SkillControls) &&
                    BoundCombatPath(region.path) && !SubtreeHasVisibilityTarget(region.path))continue;
                bool nested=false;
                for(const auto& other:regions)if(other.path!=region.path && RegionNeeded(other) && Within(region.path,other.path)){nested=true;break;}
                if(!nested)if(const int transform=DiscoverRegion(region))scanned.emplace(transform,region.path);
            }
        }
        // Trace owners can initialize before the main page, or outlive its replacement.
        // Keep weak instance identities until a page can adopt them.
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
            activeHudRoots.clear();
            for(auto it=records.begin();it!=records.end();)
                if(Resolve(it->first)!=it->second.token)
                {hiddenDrawings.erase(it->first);maskRecords.erase(it->first);it=records.erase(it);}else ++it;
            for(auto it=nodes.begin();it!=nodes.end();)
                if(Resolve(it->first)!=it->second.transformToken)it=nodes.erase(it);else ++it;
            const auto pruneWeak=[](auto& entries){
                for(auto it=entries.begin();it!=entries.end();)
                    if(Resolve(it->second)!=it->first)it=entries.erase(it);else ++it;
            };
            pruneWeak(combat.hintMembers);pruneWeak(combat.hintAncestors);pruneWeak(combat.hints);pruneWeak(combat.knownKeys);
            nextNodeSweep=std::min(NodeLimit,nodes.size()+512);
            nextRecordSweep=std::min(RecordLimit,records.size()+512);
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
            activeHudRoots.clear();externalHudRoots.clear();directHudRoots.clear();
            for(const auto& region:regions)if(region.transform)
                if(auto* t=Resolve(region.transform))
                {
                    if(DirectLayoutOnly(region))directHudRoots.insert(t);
                    else if(RegionNeeded(region))externalHudRoots.insert(t);
                }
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
        void QueueStructuralNode(int id,void* transform,unsigned depth)
        {
            if(!id || !transform || pendingStructuralNodes.size()>=NodeLimit)return;
            auto [it,inserted]=queuedStructuralNodes.try_emplace(id,transform);
            if(!inserted && it->second==transform)return;
            it->second=transform;
            pendingStructuralNodes.push_back({id,transform,depth});
        }
        void DiscoverPendingStructure()
        {
            if(pendingStructuralNodes.empty())return;
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::microseconds(750);
            for(unsigned i=0;i<4 && !pendingStructuralNodes.empty();++i)
            {
                if(i && std::chrono::steady_clock::now()>=deadline)break;
                const auto probe=pendingStructuralNodes.front();pendingStructuralNodes.pop_front();
                const auto it=queuedStructuralNodes.find(probe.id);
                if(it==queuedStructuralNodes.end() || it->second!=probe.token)continue;
                queuedStructuralNodes.erase(it);
                auto* transform=Resolve(probe.id);
                if(transform!=probe.token)continue;
                // Check current ancestry: the object may have been pooled since enqueue.
                const auto path=Path(transform,Resolve(rootTransformId));
                if(Forbidden(path) || std::none_of(regions.begin(),regions.end(),[&](const Region& r){
                    return !r.transform && Within(path,r.path) && RegionNeeded(r);}))continue;
                const auto current=nodes.find(probe.id);
                if(current==nodes.end() || current->second.transformToken!=transform ||
                    current->second.path!=path || current->second.discoveredFrame!=frameGeneration)
                    DiscoverRegion({path,UI::AllMainUi},true,false,transform,false,true);
                // A direct event may already have registered the node itself.
                // Its pending descendants still need to be checked.
                auto cached=nodes.find(probe.id);
                if(cached==nodes.end() || cached->second.transformToken!=transform)continue;
                const int count=api.count(transform,nullptr);
                if(probe.depth>=32 || count<0 || count>1024)continue;
                for(int child=0;child<count;++child)
                {
                    auto* value=api.child(transform,child,nullptr);const int id=Id(value);
                    QueueStructuralNode(id,value,probe.depth+1);
                }
            }
        }
        bool NeedsQuestLayoutOrVisibility(const UI::Settings& config)
        {
            return config.scale!=1 || config.hiddenPresets[UI::QuestTracking] || config.hiddenPresets[UI::AllMainUi];
        }
        enum class CombatRoute { None, HintOrFallback, Area };
        CombatRoute CombatRouteAt(void* t)
        {
            if(combat.fallbacks.count(t) || ((effectiveMask&KeyHintsMask) && combat.hints.count(t)))
                return CombatRoute::HintOrFallback;
            return combat.areas.count(t)?CombatRoute::Area:CombatRoute::None;
        }
        void ForgetCombatRoute(void* target)
        {
            const auto found=combat.routes.find(target);
            if(found==combat.routes.end())return;
            for(auto* t:found->second.chain)
            {
                const auto group=combat.routedBelow.find(t);
                if(group!=combat.routedBelow.end() && group->second.erase(target) && group->second.empty())
                    combat.routedBelow.erase(group);
            }
            combat.routes.erase(found);
        }
        using VisualChain=std::array<void*,49>;
        void RememberCombatRoute(const VisualChain& ancestors,size_t depth)
        {
            // Bound storage even if short-lived effect objects die without a disable notification.
            if(combat.routes.size()>=NodeLimit)ForgetCombatRoute(combat.routes.begin()->first);
            auto* target=ancestors.front();
            CombatBindings::Route route{Id(target),{ancestors.begin(),ancestors.begin()+depth+1}};
            for(auto* t:route.chain)combat.routedBelow[t].insert(target);
            combat.routes.emplace(target,std::move(route));
        }
        using RouteSources=std::vector<std::pair<void*,int>>;
        struct ReparentScope
        {
            inline static thread_local ReparentScope* active=nullptr;
            ReparentScope* previous=active;
            void* moved;
            RouteSources& deferred;
            ReparentScope(void* t,RouteSources& sources):moved(t),deferred(previous?previous->deferred:sources){active=this;}
            ~ReparentScope(){active=previous;}
            static bool Affects(void* target)
            {
                for(auto* scope=active;scope;scope=scope->previous)
                {
                    const auto group=combat.routedBelow.find(scope->moved);
                    if(group!=combat.routedBelow.end() && group->second.count(target))return true;
                }
                return false;
            }
        };
        RouteSources TakeCombatRoutes(void* moved)
        {
            RouteSources sources;
            const auto group=combat.routedBelow.find(moved);
            if(group==combat.routedBelow.end())return sources;
            sources.reserve(group->second.size());
            for(auto* t:group->second)sources.emplace_back(t,combat.routes.at(t).id);
            for(const auto& source:sources)ForgetCombatRoute(source.first);
            return sources;
        }
        void LearnCombatRoute(void* target)
        {
            VisualChain ancestors;
            auto* t=target;
            for(size_t depth=0;t && depth<ancestors.size();++depth,t=api.parent(t,nullptr))
            {
                ancestors[depth]=t;
                if(CombatRouteAt(t)!=CombatRoute::None){RememberCombatRoute(ancestors,depth);break;}
                if(t==mainTransform || t==pagesTransform || t==canvasTransformToken || externalHudRoots.count(t))break;
            }
        }
        void RebindCombatRoutes(const RouteSources& sources)
        {
            for(const auto& [target,id]:sources)
            {
                if(api.resolve(id,nullptr)!=target)continue;
                ForgetCombatRoute(target);
                LearnCombatRoute(target);
            }
        }
        bool InheritsBoundLayout(const std::string& path,int transform)
        {
            if(!maskOwnership.seeded || settings->scale==1 || SubtreeHasVisibilityTarget(path))return false;
            const auto match=Classify(path,regions);
            if(match.unit==path || ((effectiveMask&KeyHintsMask) && (match.presets&KeyHintAreas)))return false;
            const auto layout=layoutPaths.find(match.unit);
            if(layout==layoutPaths.end())return false;
            const auto& owner=records.at(layout->second);
            if(!owner.applyScale || Resolve(owner.transform)!=owner.token)return false;
            // Different live instances can have identical paths.
            for(int parent=Parent(transform);parent && parent!=rootTransformId;parent=Parent(parent))
                if(parent==owner.transform)
                {
                    partialRegions.insert(match.unit);
                    return true;
                }
            return false;
        }
        bool DiscoverVisuals(const std::vector<VisualEvent>& events,const std::unordered_map<int,std::string>& scanned)
        {
            const bool questInterested=NeedsQuestLayoutOrVisibility(*settings);
            if(events.empty())return false;
            // Generic effects inherit scale from an owning HUD unit. Direct
            // graphics still register immediately, including new unit drawings.
            struct Request {std::string path;int transform;bool subtree,playback;int graphic;bool drawingsOnly;};
            std::vector<Request> requests;
            std::unordered_map<int,size_t> requestIndex;
            auto request=[&](const std::string& path,int transform,bool subtree,bool playback=false,int graphic=0,bool drawingsOnly=false){
                auto [it,inserted]=requestIndex.try_emplace(transform,requests.size());
                if(inserted)requests.push_back({path,transform,subtree,playback,graphic,drawingsOnly});
                else {
                    auto& existing=requests[it->second];
                    if(subtree && existing.subtree)existing.drawingsOnly&=drawingsOnly;
                    else if(subtree)existing.drawingsOnly=drawingsOnly;
                    existing.subtree|=subtree;
                    existing.playback=existing.playback && playback;
                    if(graphic)existing.graphic=graphic;
                }
            };
            std::unordered_map<int,std::string> eventPaths;
            std::unordered_set<int> outside;
            std::unordered_set<int> scopedQuestRoots;
            bool scopedQuestTouched=false;
            eventPaths.emplace(rootTransformId,"");
            for(const auto& scope:regions)if(scope.transform && Resolve(scope.object)==scope.token)
            {
                eventPaths.emplace(scope.transform,scope.path);
                if(settings->scale!=1 && scope.preset==UI::QuestTracking && !scope.visibilityOnly)scopedQuestRoots.insert(scope.transform);
            }
            auto eventPath=[&](auto&& self,int transform,unsigned depth)->bool {
                if(eventPaths.count(transform))return true;
                if(!transform || depth>=48 || outside.count(transform))return false;
                const int parent=Parent(transform);
                if(!self(self,parent,depth+1)){outside.insert(transform);return false;}
                auto* value=Resolve(transform);if(!value){outside.insert(transform);return false;}
                const auto& prefix=eventPaths.at(parent);
                eventPaths.emplace(transform,prefix+(prefix.empty()?"":"/")+Name(value));return true;
            };
            const auto registeredRegionCount=regions.size();
            auto coveredByInitialScan=[&](int transform,const std::string& path){
                if(scanned.empty() || regions.size()!=registeredRegionCount)return false;
                const auto node=nodes.find(transform);
                if(node==nodes.end() || node->second.path!=path || Resolve(transform)!=node->second.transformToken)return false;
                for(unsigned depth=0;transform && depth<=32;++depth,transform=Parent(transform))
                    if(const auto scan=scanned.find(transform);scan!=scanned.end() && Within(path,scan->second))return true;
                return false;
            };
            for(const auto& event:events)
            {
                auto* component=Resolve(event.id);if(!component || component!=event.token)continue;
                auto* object=event.gameObject?component:api.owner(component,nullptr);
                auto* transform=object?api.transform(object,nullptr):nullptr;if(!transform)continue;
                const int transformId=Id(transform),objectId=Id(object);
                resolved.Store(transformId,transform);
                if(scopedQuestRoots.count(transformId))scopedQuestTouched=true;
                if(const auto cached=nodes.find(transformId);cached!=nodes.end() && cached->second.transformToken==transform && cached->second.object==objectId)
                {
                    const auto& node=cached->second;
                    if(!node.chain.empty() && scopedQuestRoots.count(node.chain.back().second))scopedQuestTouched=true;
                    if(!event.subtree && node.graphic==event.id && node.graphicToken==component &&
                        std::all_of(node.chain.begin(),node.chain.end(),[](const auto& edge){return Parent(edge.first)==edge.second;}))continue;
                }
                const bool onHud=eventPath(eventPath,transformId,0);
                const auto scope=onHud?std::find_if(regions.begin(),regions.end(),[&](const Region& r){
                    return Within(eventPaths.at(transformId),r.path) && RegionNeeded(r);
                }):regions.end();
                if(onHud && event.preset==UI::PresetCount && BoundCombatPath(eventPaths.at(transformId)) && !SubtreeHasVisibilityTarget(eventPaths.at(transformId)))
                {
                    // An early mount can precede page binding. Adopt that source at render as well.
                    if(!combat.routes.count(transform))LearnCombatRoute(transform);
                    const auto route=combat.routes.find(transform);
                    bool underHint=route!=combat.routes.end() && combat.hints.count(route->second.chain.back());
                    if((effectiveMask&KeyHintsMask) && route==combat.routes.end())
                        for(int t=transformId;t && t!=rootTransformId;t=Parent(t))
                            if(combat.hints.count(Resolve(t))){underHint=true;break;}
                    if((effectiveMask&KeyHintsMask) && underHint)
                        request(eventPaths.at(transformId),transformId,event.subtree,event.playback,
                            !event.subtree && !event.gameObject?event.id:0);
                    continue;
                }
                if(event.drawingsOnly && onHud && scope!=regions.end() && BoundCombatPath(eventPaths.at(transformId)))
                {
                    const auto& path=eventPaths.at(transformId);
                    if(!Forbidden(path))request(path,transformId,true,event.playback,0,true);
                    continue;
                }
                const bool internalSubtree=scope!=regions.end() && !scope->transform && event.subtree && event.preset==UI::PresetCount;
                const bool structuralOnly=internalSubtree && !SubtreeHasVisibilityTarget(eventPaths.at(transformId));
                const bool questBranch=structuralOnly && questInterested && std::any_of(regions.begin(),regions.end(),[&](const Region& r){
                    return r.preset==UI::QuestTracking && Within(eventPaths.at(transformId),r.path);
                });
                if(structuralOnly && event.gameObject && !questBranch)
                {
                    const auto& path=eventPaths.at(transformId);
                    if(Forbidden(path))continue;
                    bool hintBranch=false;
                    if((effectiveMask&KeyHintsMask) && (Within(path,SkillHudPath) || Within(path,TeamHudPath)))
                    {
                        int t=transformId;
                        for(unsigned depth=0;t && t!=rootTransformId && depth<48;++depth,t=Parent(t))
                        {
                            const auto n=nodes.find(t);
                            if(n!=nodes.end() && n->second.keyHint.isHint && Resolve(t)==n->second.transformToken &&
                                Within(path,n->second.path)){hintBranch=true;break;}
                        }
                    }
                    if(!hintBranch)
                    {
                        partialRegions.insert(scope->path);
                        continue;
                    }
                }
                if(scope==regions.end())continue;
                const auto& path=eventPaths.at(transformId);
                if(Forbidden(path))continue;
                if(!event.subtree && event.preset==UI::PresetCount && InheritsBoundLayout(path,transformId))
                {
                    continue;
                }
                if(event.rowId)
                {
                    // The option may be pooled or reparented between the add and render callbacks.
                    auto* row=Resolve(event.rowId);
                    if(row!=event.rowToken)continue;
                    auto* owner=api.owner(row,nullptr);
                    auto* target=owner?api.transform(owner,nullptr):nullptr;
                    const auto relative=Path(target,transform);
                    if(!relative.empty())
                    {
                        const auto rowPath=path+"/"+relative;
                        const int rowTransform=Id(target);
                        if(!Forbidden(rowPath) && !InheritsBoundLayout(rowPath,rowTransform))
                        {
                            const bool drawingsOnly=SubtreeHasVisibilityTarget(rowPath) && (!LayoutDemand() || maskOwnership.seeded);
                            request(rowPath,rowTransform,true,false,0,drawingsOnly);
                        }
                    }
                    continue;
                }
                if(structuralOnly)
                {
                    if(coveredByInitialScan(transformId,path))continue;
                    partialRegions.insert(scope->path);
                    QueueStructuralNode(transformId,transform,0);
                }
                else request(path,transformId,event.subtree,event.playback,
                    !event.subtree && !event.gameObject && event.preset==UI::PresetCount?event.id:0);
            }
            // If an ancestor scan reaches a limit, keep its nested requests.
            // Playback can reuse drawing metadata, so it only covers playback.
            const auto discoverDrawingComponents=[&](void* root,const std::string& rootPath){
                if(!api.drawingComponentsInChildren)return false;
                void* types[]={HudComponentType("Graphic"),HudComponentType("Renderer")};
                if(!types[0] || !types[1])return false;
                auto* rootObject=api.owner(root,nullptr);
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
                        auto* object=api.owner(component,nullptr);
                        auto* transform=object?api.transform(object,nullptr):nullptr;
                        const int id=Id(transform);
                        if(!id || !eventPath(eventPath,id,0))continue;
                        const auto& path=eventPaths.at(id);
                        if(!Within(path,rootPath) || Forbidden(path))continue;
                        auto* drawing=graphic?Component(object,"CanvasRenderer"):component;
                        if(!drawing)continue;
                        const auto known=records.find(Id(drawing));
                        if(known!=records.end() && known->second.token==drawing && known->second.objectToken==object &&
                            known->second.path==path && (!graphic || known->second.graphicToken==component) && Identity(known->second))continue;
                        DiscoverRegion({path,UI::AllMainUi},true,false,transform,false,false,graphic?Id(component):0,graphic?nullptr:component);
                    }
                }
                return true;
            };
            std::unordered_set<int> completedRequests,completedDrawingRequests;
            auto discover=[&](const Request& entry)
            {
                if(coveredByInitialScan(entry.transform,entry.path))return;
                int ancestor=Parent(entry.transform);
                for(unsigned depth=0;ancestor && depth<32;++depth,ancestor=Parent(ancestor))
                    if(completedRequests.count(ancestor) || (entry.drawingsOnly && completedDrawingRequests.count(ancestor)))
                    {
                        const auto& scan=requests[requestIndex.at(ancestor)];
                        if((!scan.playback || entry.playback) && Within(entry.path,scan.path))return;
                    }
                auto* target=Resolve(entry.transform);
                if(!target)return;
                if(entry.drawingsOnly && discoverDrawingComponents(target,entry.path))
                {
                    completedDrawingRequests.insert(entry.transform);
                    return;
                }
                if(const int scannedRoot=DiscoverRegion({entry.path,UI::AllMainUi},true,entry.subtree,target,
                    entry.playback,false,entry.graphic))
                    completedRequests.insert(scannedRoot);
                // A newly reported key graphic can own renderer-only children.
                // Follow this concrete target even if its effect was reported first.
                if(!entry.subtree && (effectiveMask&KeyHintsMask) && !BoundCombatPath(entry.path))
                {
                    const auto node=nodes.find(entry.transform);
                    if(node!=nodes.end() && node->second.transformToken==target && node->second.keyHint.isHint)
                    {
                        const int count=api.count(target,nullptr);
                        for(int i=0;count<=1024 && i<count;++i)
                        {
                            auto* child=api.child(target,i,nullptr);
                            QueueStructuralNode(Id(child),child,1);
                        }
                    }
                }
            };
            std::vector<size_t> nestedRequests;
            for(size_t index=0;index<requests.size();++index)
            {
                const auto& entry=requests[index];
                int ancestor=Parent(entry.transform);
                bool nested=false;
                for(unsigned depth=0;ancestor && depth<32;++depth,ancestor=Parent(ancestor))
                    if(const auto it=requestIndex.find(ancestor);it!=requestIndex.end())
                    {
                        const auto& parent=requests[it->second];
                        if(parent.subtree && (!parent.playback || entry.playback) && Within(entry.path,parent.path))
                        {nested=true;break;}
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
        bool SetLayoutChain(Record& r)
        {
            r.chain.clear();
            int current=r.transform;
            for(unsigned depth=0;current && current!=r.anchorTransform && depth<48;++depth)
            {
                const int parent=Parent(current);
                if(r.layoutSource && parent==rootTransformId)return false;
                r.chain.push_back({current,parent});current=parent;
            }
            return current==r.anchorTransform;
        }
        Record* CacheLayoutRoot(const std::string& path,const Match& match,bool margin,bool scale,const Region* scope=nullptr,void* boundTransform=nullptr)
        {
            if(Forbidden(path) || path=="GrpMainPage")return nullptr;
            if(scope && scope->directLayout)SeedMaskOwnership();
            if(boundTransform)
            {
                const auto cached=layoutPaths.find(path);
                if(cached!=layoutPaths.end() && (cached->second!=Id(boundTransform) || records.at(cached->second).token!=boundTransform))
                {
                    auto& previous=records.at(cached->second);
                    RestoreLayout(previous);maskRecords.erase(previous.id);records.erase(previous.id);
                    layoutIds.erase(std::remove(layoutIds.begin(),layoutIds.end(),cached->second),layoutIds.end());
                    layoutPaths.erase(cached);unitBindings.erase(path);
                }
            }
            if(const auto cached=layoutPaths.find(path);cached!=layoutPaths.end())
            {
                auto& r=records.at(cached->second);
                if(scope)
                {
                    if(Resolve(r.id)!=r.token || Resolve(scope->object)!=scope->token)return nullptr;
                    if(!Identity(r))
                    {
                        RestoreLayout(r);
                        if(!SetLayoutChain(r))return nullptr;
                        added.insert(r.id);
                    }
                    r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;r.registryMasks=scope->directLayout;
                }
                r.match.presets|=match.presets;r.match.edges|=match.edges;
                r.match.topRight=r.match.topRight || match.topRight;r.marginRoot=r.marginRoot || margin;r.scaleRoot=r.scaleRoot || scale;return &r;
            }
            auto* transform=boundTransform?boundTransform:(scope?Resolve(scope->transform):Relative(Resolve(rootTransformId),path));if(!transform)return nullptr;
            const int id=Id(transform);if(records.count(id))return nullptr;
            auto* object=api.owner(transform,nullptr);if(!object)return nullptr;
            const bool rect=Component(object,"RectTransform")!=nullptr;
            if(!rect && !scope)return nullptr;
            Record r;r.id=id;r.object=Id(object);r.objectToken=object;r.transform=id;r.token=transform;r.path=path;r.kind="HUDLayout";
            r.anchor=rootId;r.anchorTransform=rootTransformId;r.layoutOnly=r.layoutRoot=r.rectKnown=true;r.rect=rect;
            r.marginRoot=margin;r.scaleRoot=scale;r.match=match;r.match.unit=path;
            if(scope)
            {
                r.anchor=r.anchorTransform=scope->canvasTransform;
                r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;r.registryMasks=scope->directLayout;
            }
            if(!SetLayoutChain(r))return nullptr;
            auto& stored=records.emplace(id,std::move(r)).first->second;
            if(!stored.registryMasks)SetRecordMasks(stored,UiComponent(object,rect,"SmoothMask"),UiComponent(object,rect,"RectMask2D"));
            added.insert(id);layoutIds.push_back(id);layoutPaths.emplace(path,id);return &stored;
        }
        void EnsureScopedQuestLayouts()
        {
            std::unordered_map<int,const Region*> scopes;
            for(const auto& region:regions)
                if(region.preset==UI::QuestTracking && region.canvasTransform && !region.visibilityOnly &&
                    Resolve(region.source)==region.sourceToken && Resolve(region.object)==region.token)
                    scopes.try_emplace(region.transform,&region);

            for(const auto& [transform,scope]:scopes)
            {
                // Follow live ancestry: generated scope paths do not encode nesting.
                int parent=Parent(transform);
                if(Resolve(parent)==pagesTransform)continue;
                unsigned depth=0;
                for(;parent && parent!=scope->canvasTransform && parent!=rootTransformId && !scopes.count(parent) && depth<48;++depth)
                    parent=Parent(parent);
                if(parent!=scope->canvasTransform)continue;
                Match match;match.presets=QuestTrackingMask;
                CacheLayoutRoot(scope->path,match,false,true,scope);
            }
        }
        void BindCombatHint(void* t)
        {
            if(!t || !(effectiveMask&KeyHintsMask))return;
            const int id=Id(t);
            const auto known=combat.hints.find(t);
            if(known!=combat.hints.end() && known->second==id)return;
            const auto path=Path(t,mainTransform);
            if(!BoundCombatPath(path) || Forbidden(path))return;
            combat.hints[t]=id;combat.knownKeys[t]=id;
            RebindCombatRoutes(TakeCombatRoutes(t));
            for(auto* a=t;a && !combat.areas.count(a);a=api.parent(a,nullptr))
                combat.hintAncestors[a]=Id(a);
            // Include renderer-only descendants of this particular key prefab.
            DiscoverRegion({path,UI::KeyHints},true,true,t);
        }
        template<class F> void CombatChildren(void* parent,F visit)
        {
            if(!parent)return;
            const int count=api.count(parent,nullptr);
            if(count<0 || count>1024)return;
            for(int i=0;i<count;++i)if(auto* t=api.child(parent,i,nullptr))visit(t);
        }
        void BindUnrecognizedBranch(void* t)
        {
            if(!(effectiveMask&KeyHintsMask))return;
            const auto path=Path(t,mainTransform);
            if(Forbidden(path))return;
            if(combat.fallbacks.emplace(t,CombatBindings::Branch{Id(t),path}).second)
            {
                RebindCombatRoutes(TakeCombatRoutes(t));
                if(!SubtreeHasVisibilityTarget(path))DiscoverRegion({path,UI::KeyHints},true,true,t);
            }
        }
        void BindCombatUnit(void* t,bool team)
        {
            const auto path=Path(t,mainTransform);
            auto match=Classify(path,regions);
            if(Forbidden(path))return;
            if(match.unit!=path){BindUnrecognizedBranch(t);return;}
            if(settings->scale!=1 || MarginNeeded(match.edges))
            {
                if(auto* r=CacheLayoutRoot(path,match,team,true,nullptr,t))
                {r->registryMasks=true;combat.units[t]=r->id;}
            }
            if(team && (effectiveMask&KeyHintsMask))
            {
                auto* row=Component(api.owner(t,nullptr),"MonoTeamBtn");
                if(!row){BindUnrecognizedBranch(t);return;}
                auto* pc=ReadField<void*>(row,Native::Combat72::TeamPcGroup);
                auto& previous=combat.rowDigits[Id(t)];
                if(previous.second && previous.second!=pc && Resolve(previous.first)==previous.second)
                {
                    // Reusing a row can switch its serialized number group without moving either object.
                    combat.hints.erase(previous.second);combat.knownKeys.erase(previous.second);
                    RebindCombatRoutes(TakeCombatRoutes(previous.second));
                    const auto oldPath=Path(previous.second,mainTransform);
                    if(BoundCombatPath(oldPath) && !Forbidden(oldPath))
                        DiscoverRegion({oldPath,UI::Team},true,true,previous.second);
                }
                previous={Id(pc),pc};
                if(pc && !Path(pc,t).empty())BindCombatHint(pc);
                // TryGetInstance(index) only reads an already mounted slot.
                auto* plugin=ReadField<void*>(row,Native::Combat72::TeamPrefabPlugin);
                auto* slots=plugin?ReadField<void*>(plugin,Native::Combat72::PrefabSlots):nullptr;
                const auto count=slots?ReadField<size_t>(slots,0x18):0;
                for(size_t i=0;i<count && count<=1024;++i)
                {
                    auto* key=api.mountedPrefab(plugin,static_cast<int>(i),nullptr);
                    if(key && !Path(key,t).empty() && Component(api.owner(key,nullptr),"MonoControlElement"))
                        BindCombatHint(key);
                }
            }
        }
        void BindCombat(bool settingsChanged)
        {
            if(!api.canvasRegistry || !api.clipRegistry)return;
            for(const auto& [id,source]:combat.createdUnits)
            {
                if(Resolve(id)!=source.first)continue;
                auto* t=source.first;
                RebindCombatRoutes(TakeCombatRoutes(t));
                const auto path=Path(t,mainTransform);
                if(!Within(path,source.second?TeamHudPath:SkillHudPath) || Forbidden(path))continue;
                if(!BoundCombatPath(path))combat.hierarchyChanged=true;
                if(!source.second)
                {
                    while(t && !combat.slotParents.count(api.parent(t,nullptr)))t=api.parent(t,nullptr);
                    if(!t){combat.hierarchyChanged=true;continue;}
                    if(combat.units.count(t))continue;
                }
                combat.moved[Id(t)]=t;
            }
            combat.createdUnits.clear();
            const bool rebuild=settingsChanged || combat.hierarchyChanged;
            // A pooled transform can keep its instance ID and acquire a new owner.
            if(std::exchange(combat.detached,false))
            {
                for(auto it=records.begin();it!=records.end();)
                {
                    auto& r=it->second;
                    const bool touched=(r.match.presets&KeyHintAreas) && std::any_of(r.chain.begin(),r.chain.end(),
                        [](const auto& edge){return combat.moved.count(edge.first);});
                    if(!touched || Identity(r)){++it;continue;}
                    Restore(r);hiddenDrawings.erase(r.id);maskRecords.erase(r.id);
                    if(r.layoutRoot)
                    {
                        const auto cached=layoutPaths.find(r.path);
                        if(cached!=layoutPaths.end() && cached->second==r.id)layoutPaths.erase(cached);
                        unitBindings.erase(r.path);combat.units.erase(r.token);
                    }
                    it=records.erase(it);
                }
                PruneLayoutCache();
                for(auto it=combat.knownKeys.begin();it!=combat.knownKeys.end();)
                {
                    const int id=it->second;
                    if(Resolve(id)!=it->first){combat.hints.erase(it->first);it=combat.knownKeys.erase(it);continue;}
                    const auto node=nodes.find(id);
                    if(combat.moved.count(id) || (node!=nodes.end() &&
                        std::any_of(node->second.chain.begin(),node->second.chain.end(),
                            [](const auto& e){return combat.moved.count(e.first);})))
                    {
                        combat.hints.erase(it->first);combat.moved[id]=it->first;
                    }
                    ++it;
                }
            }
            if(rebuild)
            {
                combat.hierarchyChanged=false;
                for(const auto& [area,path]:combat.areas)
                    if(!SubtreeHasVisibilityTarget(path))InvalidateCoverage(path);
                for(auto it=combat.fallbacks.begin();it!=combat.fallbacks.end();)
                {
                    const auto known=nodes.find(it->second.id);
                    if(!(effectiveMask&KeyHintsMask) || Resolve(it->second.id)!=it->first ||
                        Path(it->first,mainTransform)!=it->second.path || known==nodes.end())it=combat.fallbacks.erase(it);
                    else ++it;
                }
                combat.areas.clear();combat.units.clear();combat.branches.clear();combat.slotParents.clear();
                if(!(effectiveMask&KeyHintsMask)){combat.hints.clear();combat.hintMembers.clear();}
                for(bool team:{false,true})
                {
                    const auto areaPath=team?TeamHudPath:SkillHudPath;
                    const auto preset=team?UI::Team:UI::SkillControls;
                    if(!RegionNeeded({areaPath,preset,Edges(preset)}))continue;
                    auto* area=Relative(mainTransform,areaPath);
                    if(!area)continue;
                    combat.branches.insert(area);
                    auto* owner=Component(api.owner(area,nullptr),team?"MonoTeamButtonContainer":"MonoActionPanelContainer");
                    if(!owner)continue;
                    auto* slots=team?Relative(area,"Content"):nullptr;
                    if(!team)
                    {
                        auto* active=ReadField<void*>(owner,Native::Combat72::ActivePanel);
                        auto* go=active?api.owner(active,nullptr):nullptr;
                        auto* t=go?api.transform(go,nullptr):nullptr;
                        if(t && !Path(t,area).empty() && Name(t)=="ActionBtnPanel")slots=t;
                        else slots=Relative(area,"ActionBtnPanel");
                    }
                    if(!slots)continue;
                    auto* panel=team?nullptr:Component(api.owner(slots,nullptr),"MonoActionBtnPanel");
                    if(!team && !panel)continue;
                    combat.areas.emplace(area,areaPath);
                    for(auto* t=slots;t && t!=area;t=api.parent(t,nullptr))combat.branches.insert(t);
                    if(effectiveMask&KeyHintsMask)
                    {
                        // Co-op and alternate layouts can live beside the normal slots.
                        // Only the branches outside the verified owner keep structural discovery.
                        for(auto* branch=slots;branch!=area;)
                        {
                            auto* parent=api.parent(branch,nullptr);
                            if(!parent)break;
                            CombatChildren(parent,[&](void* sibling){if(sibling!=branch)BindUnrecognizedBranch(sibling);});
                            branch=parent;
                        }
                    }
                    combat.slotParents[slots]=team;
                    const bool layout=settings->scale!=1 || MarginNeeded(Edges(preset));
                    if(layout)SeedMaskOwnership();
                    if(layout && !team)
                    {
                        auto match=Classify(areaPath,regions);
                        if(auto* r=CacheLayoutRoot(areaPath,match,true,false))r->registryMasks=true;
                    }
                    CombatChildren(slots,[&](void* t){
                        if(!team && Name(t)=="GrpSkill")
                        {
                            combat.branches.insert(t);combat.slotParents[t]=false;
                            CombatChildren(t,[](void* slot){BindCombatUnit(slot,false);});
                        }
                        else BindCombatUnit(t,team);
                    });
                    if(panel && (effectiveMask&KeyHintsMask))
                    {
                        // MonoActionBtnPanel's live MonoControlElement slot fields in CN/OS 7.2.
                        for(size_t offset=Native::Combat72::FirstSlotKey;offset<=Native::Combat72::LastSlotKey;offset+=sizeof(void*))
                        {
                            auto* key=ReadField<void*>(panel,offset);
                            auto* go=key?api.owner(key,nullptr):nullptr;
                            auto* t=go?api.transform(go,nullptr):nullptr;
                            if(t && !Path(t,slots).empty())BindCombatHint(t);
                        }
                    }
                }
            }

            for(const auto& [id,t]:combat.reportedKeys)if(Resolve(id)==t)BindCombatHint(t);
            combat.reportedKeys.clear();
            for(const auto& [id,t]:combat.moved)
            {
                if(Resolve(id)!=t)continue;
                const auto path=Path(t,mainTransform);
                if(!BoundCombatPath(path) || Forbidden(path))continue;
                auto* destination=api.parent(t,nullptr);
                const auto slot=combat.slotParents.find(destination);
                if(slot!=combat.slotParents.end())BindCombatUnit(t,slot->second);
                if((effectiveMask&KeyHintsMask) && combat.knownKeys.count(t))
                {
                    bool valid=Component(api.owner(t,nullptr),"MonoControlElement")!=nullptr;
                    if(!valid && Within(path,TeamHudPath))
                    {
                        const auto match=Classify(path,regions);
                        auto* unit=Relative(mainTransform,match.unit);
                        auto* row=unit?Component(api.owner(unit,nullptr),"MonoTeamBtn"):nullptr;
                        valid=row && ReadField<void*>(row,Native::Combat72::TeamPcGroup)==t;
                    }
                    if(valid){BindCombatHint(t);continue;}
                }
                if(SubtreeHasVisibilityTarget(path))DiscoverRegion({path,UI::AllMainUi},true,true,t);
                else if(effectiveMask&KeyHintsMask)
                {
                    for(auto* parent=t;parent && parent!=mainTransform;parent=api.parent(parent,nullptr))
                        if(combat.hints.count(parent)){DiscoverRegion({path,UI::KeyHints},true,true,t);break;}
                }
            }
            // Settings or a page-layout rebuild can change which branch is authoritative.
            // Preserve warm bindings for the very first play after that transition.
            if(rebuild)
            {
                RouteSources sources;sources.reserve(combat.routes.size());
                for(const auto& [t,route]:combat.routes)sources.emplace_back(t,route.id);
                combat.routes.clear();combat.routedBelow.clear();
                RebindCombatRoutes(sources);
            }
            else for(const auto& [id,t]:combat.moved)RebindCombatRoutes(TakeCombatRoutes(t));
            combat.moved.clear();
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
            for(const auto& [transform,id]:combat.units)
            {
                auto found=records.find(id);
                if(found!=records.end() && found->second.token==transform)found->second.scaleRoot=true;
            }
            if(settings->scale==1 && !settings->alignRightButtons)return;
            std::unordered_map<std::string,Match> requests;
            for(const auto& pair:records)
            {
                const auto& r=pair.second;if(r.layoutOnly || (r.match.presets&KeyHintAreas && std::any_of(combat.areas.begin(),combat.areas.end(),
                    [&](const auto& area){return Within(r.path,area.second);})) || !r.scopePath.empty() || !LayoutNeeded(r.match) || r.match.unit.empty())continue;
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
                {r.rect=Component(Resolve(r.object),"RectTransform")!=nullptr;r.rectKnown=true;}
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
            const int parent=Parent(transform);const auto result=Product(MatrixOf(parent,depth+1),Transform({local.x,local.y},scale,rotation));
            if(invalidMatrices.count(parent))invalidMatrices.insert(transform);matrices[transform]=result;return result;
        }
        struct Unit {int transform=0;V2 center{};bool active=false,visible=false,topRight=false;float alignment=0;};
        std::unordered_map<std::string,Unit> Units()
        {
            std::unordered_map<std::string,Unit> result;
            for(int id:layoutDirty)
            {
                const auto& r=records.at(id);if(!r.layoutTarget || r.layoutSource)continue;
                auto& unit=result[r.match.unit];unit.topRight=r.match.topRight;if(unit.transform)continue;
                auto it=unitBindings.find(r.match.unit);
                if(it==unitBindings.end())
                {
                    UnitBinding binding;auto* t=Relative(Resolve(rootTransformId),r.match.unit);
                    if(t){binding.transform=Id(t);binding.token=t;binding.rect=Component(api.owner(t,nullptr),"RectTransform")!=nullptr;binding.buttonToken=Relative(t,"Button");binding.button=Id(binding.buttonToken);}
                    it=unitBindings.emplace(r.match.unit,binding).first;
                }
                const auto& binding=it->second;auto* t=Resolve(binding.transform);
                if(!t || t!=binding.token || Path(t,Resolve(rootTransformId))!=r.match.unit)continue;
                unit.transform=binding.transform;
                if(settings->alignRightButtons)
                {
                    unit.center=Point(MatrixOf(unit.transform),{});
                    unit.active=Active(unit.transform) && (!binding.button || (Resolve(binding.button)==binding.buttonToken && Active(binding.button)));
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
                std::sort(slots.begin(),slots.end(),[](const Unit* a,const Unit* b){return a->center.x<b->center.x;});
                const auto visible=static_cast<size_t>(std::count_if(slots.begin(),slots.end(),[](const Unit* unit){return unit->visible;}));
                size_t next=slots.size()-visible;for(auto* unit:slots)if(unit->visible)unit->alignment=slots[next++]->center.x-unit->center.x;
            }
            return result;
        }

        void ApplyLayouts()
        {
            ObserveLayouts();auto units=Units();Rect rootRect{};api.rect(Resolve(rootTransformId),&rootRect,nullptr);
            const bool horizontal=rootRect.width-settings->marginLeft-settings->marginRight>1;
            const bool vertical=rootRect.height-settings->marginTop-settings->marginBottom>1;
            for(int id:layoutDirty)
            {
                auto& r=records.at(id);if(!r.layoutTarget || !Identity(r))continue;auto* transform=Resolve(r.transform);
                if(!r.layoutRoot && !Active(r.transform))continue;
                V2 shift{},delta{};
                if(!r.layoutSource)
                {
                    const int parent=Parent(r.transform);const auto parentMatrix=MatrixOf(parent);if(invalidMatrices.count(parent))continue;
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
                // Scale at the native pivot. Large layout rectangles and empty
                // placeholder slots must not introduce a centering translation.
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
        }
        void UpdateHiddenDrawings(const std::unordered_set<int>& dirty)
        {
            for(int id:dirty)
            {
                const auto it=records.find(id);
                if(it==records.end())continue;
                auto& r=it->second;
                if(!r.layoutOnly && HiddenNow(r))hiddenDrawings.insert(id);
                else {
                    hiddenDrawings.erase(id);
                    if(r.alphaChanged || r.rendererChanged)Guard([&]{Restore(r);});
                }
            }
        }
        void MaintainVisibility()
        {
            if(restored || faulted.load() || hiddenDrawings.empty())return;
            if(Resolve(rootId)!=rootToken || Resolve(pageId)!=pageToken)return;
            for(auto it=hiddenDrawings.begin();it!=hiddenDrawings.end();)
            {
                auto record=records.find(*it);
                if(record==records.end() || Resolve(*it)!=record->second.token)
                {it=hiddenDrawings.erase(it);continue;}
                ++it;
                auto& r=record->second;
                Guard([&]{
                    if(!Identity(r)){Restore(r);return;}
                    auto* component=r.token;
                    if(r.renderer)
                    {
                        if(api.rendererEnabled(component,nullptr) && Active(r.transform))
                        {r.enabled=true;r.rendererChanged=true;api.setRendererEnabled(component,false,nullptr);}
                    }
                    else
                    {
                        Color color{};api.color(component,&color,nullptr);
                        if(std::isfinite(color.a) && !Near(color.a,0,.00001f) && Active(r.transform))
                        {r.alpha=color.a;r.alphaChanged=true;api.setAlpha(component,0.f,nullptr);}
                    }
                });
            }
        }
        bool ParentLinear(const Record& r,std::unordered_map<int,Matrix>& cache,Matrix& result)
        {
            result={};
            for(auto edge=r.chain.rbegin();edge!=r.chain.rend();++edge)
            {
                if(!Resolve(edge->first) || Parent(edge->first)!=edge->second)return false;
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
            if(maskOwnership.seeded && !LayoutDemand())maskOwnership={};
            if(!settings || restored || faulted.load() || maintainedLayouts.empty() || !LayoutDemand())return;
            if(Resolve(rootId)!=rootToken)return;
            std::unordered_map<int,Matrix> linears;
            // One controller owns each unit. Native animations keep all child
            // transforms; only the unit's position and scale are composed here.
            for(int id:maintainedLayouts)
            {
                const auto it=records.find(id);if(it==records.end())continue;
                auto& r=it->second;if(!r.layoutTarget || (!r.applyScale && Same(r.canvasShift,V2{})))continue;
                if(r.layoutSource && (!Identity(r) || Resolve(r.layoutSource)!=r.layoutSourceToken))
                {RestoreLayout(r);scopedLayoutsChanged=true;continue;}
                auto* transform=Resolve(r.transform);if(!transform || transform!=r.token)continue;
                if(r.chain.empty() || Parent(r.transform)!=r.chain.front().second)continue;
                V3 scale=r.layout.applied?r.layout.appliedScale:r.layout.scale;
                if(r.applyScale)
                {
                    api.scale(transform,&scale,nullptr);
                    // Without a translation, the animation owns the unit's position.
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
                        if(!std::all_of(r.chain.begin(),r.chain.end(),[](const auto& edge){return Parent(edge.first)==edge.second;}))continue;
                    }
                    else
                    {
                        Matrix parent{};
                        if(!ParentLinear(r,linears,parent) || !InverseVector(parent,r.canvasShift,translation))continue;
                    }
                }
                V3 desiredScale=scale;
                if(r.applyScale)
                {
                    desiredScale={r.layout.scale.x*r.factor,r.layout.scale.y*r.factor,r.layout.scale.z};
                }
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
            struct Item{void* transform;std::string path,scopePath;unsigned depth;};
            auto* canvas=Find("/Canvas");auto* exportRoot=canvas?api.transform(canvas,nullptr):nullptr;
            std::vector<Item> work{{exportRoot?exportRoot:Resolve(rootTransformId),exportRoot?"/Canvas":UI::MainPagePath,"",0}};size_t count=0;
            while(!work.empty() && count++<20000)
            {
                auto item=std::move(work.back());work.pop_back();if(!item.transform)continue;
                const int transform=Id(item.transform);auto* object=api.owner(item.transform,nullptr);
                if(Within(item.path,UI::MainPagePath))item.scopePath=item.path==UI::MainPagePath?std::string{}:item.path.substr(std::char_traits<char>::length(UI::MainPagePath)+1);
                for(const auto& scope:regions)if(scope.transform==transform && Resolve(scope.object)==scope.token){item.scopePath=scope.path;break;}
                const auto match=Classify(item.scopePath,regions);
                file<<(api.active(object,nullptr)?1:0)<<'\t'<<item.path<<"\tapproved_region="<<(match.presets!=0);
                bool questHint=false;
                for(const char* type:QuestHintTypes)if(Component(object,type)){file<<"\tquest_component="<<type;questHint=true;}
                if(match.presets || questHint || byTransform.count(transform))
                {
                    file<<"\tid="<<transform<<"\tcomponents=";
                    for(const char* type:{"Image","RawImage","Text","SimpleText","SmoothMask","Mask","RectMask2D","Selectable","EventTrigger","ScrollRect",
                        "MonoActionBtn","MonoBaseSkillBtn","MonoTeamButtonContainer","MonoTeamBtn","MonoControlElement","Animator","ContentSizeFitter","HorizontalLayoutGroup","VerticalLayoutGroup","LayoutElement"})
                        if(Component(object,type))file<<type<<',';
                    if(!item.scopePath.empty())file<<"\tscope="<<item.scopePath;
                    V3 local{},scale{};api.local(item.transform,&local,nullptr);api.scale(item.transform,&scale,nullptr);
                    file<<"\tlocal="<<local.x<<','<<local.y<<','<<local.z<<"\tscale="<<scale.x<<','<<scale.y<<','<<scale.z;
                    if(Component(object,"RectTransform"))
                    {
                        V2 anchored{};Rect rect{};api.position(item.transform,&anchored,nullptr);api.rect(item.transform,&rect,nullptr);
                        file<<"\tanchored="<<anchored.x<<','<<anchored.y<<"\trect="<<rect.x<<','<<rect.y<<','<<rect.width<<','<<rect.height;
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
                const int children=api.count(item.transform,nullptr);if(item.depth>=48 || children<0 || children>4096)continue;
                for(int i=children-1;i>=0;--i){auto* child=api.child(item.transform,i,nullptr);if(child){const auto name=Name(child);work.push_back({child,item.path+"/"+name,item.scopePath.empty()?std::string{}:item.scopePath+"/"+name,item.depth+1});}}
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
            if(command&1)restoreToggled=!restoreToggled;
            const bool nextRestored=restoreToggled || holdRestoreDown.load(std::memory_order_acquire);
            const bool restoreChanged=nextRestored!=restored;
            const bool retiredSource=std::exchange(checkSourcesAfterFilter,false) && events.empty() &&
                std::any_of(regions.begin(),regions.end(),ExpiredRegion);
            const bool scopedLayoutChange=std::exchange(scopedLayoutsChanged,false) || retiredSource;
            if(next==settings && !captured && !command && !restoreChanged && !scopedLayoutChange && pendingStructuralNodes.empty() && events.empty())return;
            restored=nextRestored;
            const auto previous=settings;settings=next;
            const bool uiChanged=!previous || !SameUi(*previous,*settings);
            if(!uiChanged && !captured && !command && !restoreChanged && !scopedLayoutChange && pendingStructuralNodes.empty() && events.empty())return;
            visibilityDirty.clear();layoutDirty.clear();added.clear();
            bool force=!previous || captured!=0 || restoreChanged;
            const auto oldMask=effectiveMask;
            if(uiChanged)
            {
                effectiveMask=HiddenMask(*settings);
                // A dormant region can acquire rows without our observing them.
                // Revisit its known root once when the user enables its feature.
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
                if(uiChanged || restoreChanged){RestoreAll();combat={};}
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
            if(force || uiChanged || scopedLayoutChange || !events.empty())LoadRegions();
            if(replaced || uiChanged || (command&2) || combat.hierarchyChanged || !combat.createdUnits.empty() || !combat.reportedKeys.empty() || !combat.moved.empty())
                BindCombat(replaced || uiChanged || (command&2));
            if(force || uiChanged || scopedLayoutChange || regionCount!=regions.size())
            {
                combat.visibleAreas.clear();
                for(const auto& [area,path]:combat.areas)
                    if(SubtreeHasVisibilityTarget(path))combat.visibleAreas.insert(area);
            }
            std::unordered_map<int,std::string> scanned;
            if(force || uiChanged || scopedLayoutChange || removedRegions || regionCount!=regions.size())EnsureRegions(scanned);
            const bool visualsChanged=DiscoverVisuals(events,scanned);
            DiscoverPendingStructure();
            if(!force && !uiChanged && !scopedLayoutChange && !visualsChanged && !removedRegions && added.empty() && regionCount==regions.size())return;
            if(!force && !uiChanged && !restored && !scopedLayoutChange && !LayoutDemand())
            {
                UpdateHiddenDrawings(added);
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
            if(topVisibility && (old.alignRightButtons || settings->alignRightButtons))
                for(const auto& pair:records)if(pair.second.match.topRight)layoutDirty.insert(pair.first);
            if(!layoutDirty.empty())
            {
                SelectLayoutTargets();
                for(int id:layoutDirty){auto& r=records.at(id);if(!r.layoutTarget && r.layout.changed)RestoreLayout(r);}
                if(LayoutDemand())ApplyLayouts();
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
        bool AcceptVisualSource(void* source,bool gameObject,bool subtree,bool playback,bool& checkSources,bool& drawingsOnly)
        {
            // Awake can establish new scopes at render.
            if(!mainTransform || pendingPage.load(std::memory_order_acquire))return true;
            auto* owner=gameObject?source:api.owner(source,nullptr);
            auto* target=owner?api.transform(owner,nullptr):nullptr;
            const auto admit=[&](CombatRoute route,void* anchor){
                if(route==CombatRoute::HintOrFallback)return true;
                checkSources=false;
                if(!combat.visibleAreas.count(anchor))return false;
                const auto preset=combat.areas.at(anchor)==SkillHudPath?UI::SkillControls:UI::Team;
                if(!(effectiveMask&(uint32_t{1}<<preset)))
                {
                    // A custom selector can match a single sibling and pooled nodes can be renamed.
                    const auto path=Path(target,mainTransform);
                    if(Forbidden(path) || !SubtreeHasVisibilityTarget(path))return false;
                }
                // A hidden area admits its concrete drawings. Mounting an effect does
                // not make its transforms new layout units, key hints or quest owners.
                drawingsOnly=subtree;
                return true;
            };
            if(const auto found=combat.routes.find(target);found!=combat.routes.end() && !ReparentScope::Affects(target))
            {
                auto* anchor=found->second.chain.back();
                const auto route=CombatRouteAt(anchor);
                // Mount/assignment is a reuse signal even when the pool bypasses SetParent.
                if((playback || !subtree) && route!=CombatRoute::None && Id(target)==found->second.id)
                    return admit(route,anchor);
                ForgetCombatRoute(target);
            }
            VisualChain ancestors;
            auto* t=target;
            bool knownRegion=false;
            for(size_t depth=0;t && depth<ancestors.size();++depth,t=api.parent(t,nullptr))
            {
                ancestors[depth]=t;
                const auto route=CombatRouteAt(t);
                if(route!=CombatRoute::None)
                {
                    if(ReparentScope::active)ReparentScope::active->deferred.emplace_back(target,Id(target));
                    else RememberCombatRoute(ancestors,depth);
                    return admit(route,t);
                }
                if(externalHudRoots.count(t))return true;
                knownRegion=knownRegion || activeHudRoots.count(t);
                if(t==mainTransform)
                {
                    if(knownRegion)return true;
                    const auto path=Path(target,mainTransform);
                    if(Forbidden(path))return false;
                    for(const auto& region:regions)if(Within(path,region.path) && RegionNeeded(region))
                    {
                        const auto suffix=path.begin()+region.path.size();
                        const auto levels=static_cast<size_t>(std::count(suffix,path.end(),'/'));
                        if(levels<=depth)activeHudRoots.insert(ancestors[levels]);
                        return true;
                    }
                    // Serialized HUD slots can be populated after Awake. Let the
                    // normal binding resolver inspect events under those exact owners.
                    if(api.resolve(pageId,nullptr)!=pageToken)return false;
                    for(size_t i=0;i<Bindings().size();++i)
                    {
                        const auto& binding=Bindings()[i];
                        auto* value=BindingValue(pageToken,i);
                        if(!value)continue;
                        auto* go=binding.gameObject?value:api.owner(value,nullptr);
                        auto* anchor=go?api.transform(go,nullptr):nullptr;
                        if(anchor && binding.child)anchor=Relative(anchor,binding.child);
                        if(anchor && std::find(ancestors.begin(),ancestors.begin()+depth,anchor)!=ancestors.begin()+depth)return true;
                    }
                    return false;
                }
                if(t==pagesTransform || t==canvasTransformToken)break;
            }
            return false;
        }
        void RegisterQuestPrefab(void* object);
        bool QueueVisual(void* component,UI::Preset preset=UI::PresetCount,const char* type=nullptr,bool subtree=false,bool gameObject=false,bool playback=false,void* row=nullptr,bool newInstance=false)
        {
            if(!component || !CanQueueVisual(preset))return false;
            bool queued=false;
            try{Guard([&]{
                bool checkSources=true,drawingsOnly=false;
                const bool accepted=preset!=UI::PresetCount || AcceptVisualSource(component,gameObject,subtree,playback,checkSources,drawingsOnly);
                if(newInstance && checkSources && (watchedPresets.load(std::memory_order_relaxed)&QuestTrackingMask))
                    RegisterQuestPrefab(gameObject?component:api.owner(component,nullptr));
                if(!accepted)
                {checkSourcesAfterFilter|=checkSources;return;}
                const int id=Id(component);if(!id)return;
                std::lock_guard<std::mutex> lock(visualMutex);
                const int rowId=Id(row);
                if(row && !rowId)return;
                const VisualEvent event{id,component,preset,type,subtree,gameObject,playback,rowId,row,drawingsOnly};
                // Distinct sources or scan modes must survive until discovery.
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
        void RegisterQuestPrefab(void* object)
        {
            if(!object)return;
            Guard([&]{
                if(!HasRect(object))return;
                for(const char* type:QuestHintTypes)if(auto* marker=Component(object,type))
                {
                    // The factory can return before SetParent. Registration validates
                    // the final HUD or canvas scope on the next render.
                    QueueVisual(marker,UI::QuestTracking,type,true);
                    return;
                }
            });
        }
        void* MountedEffect(void* effect)
        {return effect?ReadField<void*>(effect,0x20):nullptr;}
        bool QueueEffectInstance(void* effect,bool playback=false,void* previous=nullptr)
        {
            if(!effect || !CanQueueVisual(UI::PresetCount))return false;
            bool queued=false;
            Guard([&]{
                // Both effect owners store the mounted GameObject at 0x20 in both 7.2 builds.
                auto* instance=MountedEffect(effect);
                if(instance){QueueVisual(instance,UI::PresetCount,nullptr,true,true,playback,nullptr,!playback && instance!=previous);queued=true;}
            });
            return queued;
        }
        void __fastcall OnEffectEnable(void* effect,void* method)
        {auto* previous=MountedEffect(effect);originalEffectEnable(effect,method);if(!QueueEffectInstance(effect,false,previous))QueueVisual(effect,UI::PresetCount,nullptr,true);}
        void __fastcall OnEffectSetObject(void* effect,void* prefab,void* method)
        {auto* previous=MountedEffect(effect);originalEffectSetObject(effect,prefab,method);QueueEffectInstance(effect,false,previous);}
        void __fastcall OnEffectPlay(void* effect,bool includeChildren,void* method)
        {originalEffectPlay(effect,includeChildren,method);QueueEffectInstance(effect,true);}
        void __fastcall OnFeatureEffectMount(void* effect,void* method)
        {auto* previous=MountedEffect(effect);originalFeatureEffectMount(effect,method);QueueEffectInstance(effect,false,previous);}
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
        {
            originalQuestOwnerReady(owner,method);
            RegisterQuestSlot(owner,questOwnerField);
        }
        void __fastcall OnQuestContextInit(void* owner,void* object,void* method)
        {
            originalQuestContextInit(owner,object,method);
            RegisterQuestSlot(owner,questContextField);
        }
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
                // MonoInteePanel owns the current-option and switch-key
                // instances. They can be cloned or reparented after row setup.
                for(size_t offset:{size_t{0x50},size_t{0x68}})
                    QueueVisual(*reinterpret_cast<void**>(static_cast<unsigned char*>(panel)+offset),UI::PresetCount,nullptr,true);
            });
        }
        void __fastcall OnInteeKeyRefresh(void* panel,void* method)
        {originalInteeKeyRefresh(panel,method);QueueInteeKeys(panel);}
        void __fastcall OnInteeSwitchKeyRefresh(void* panel,void* method)
        {originalInteeSwitchKeyRefresh(panel,method);QueueInteeKeys(panel);}
        void* __fastcall OnPrefabInstance(void* plugin,int index,void* parent,void* mount,void* method)
        {auto* result=originalPrefabInstance(plugin,index,parent,mount,method);QueueVisual(result,UI::PresetCount,nullptr,true,false,false,nullptr,true);return result;}
        void __fastcall OnRender(void* method)
        {
            originalRender(method);if(!ready.load(std::memory_order_acquire) || applying)return;
            DWORD empty=0;uiThread.compare_exchange_strong(empty,GetCurrentThreadId());if(uiThread.load()!=GetCurrentThreadId())return;
            applying=true;bool ok=false;try{ok=Guard([]{ClearFrame();Update();MaintainLayouts();MaintainVisibility();});}catch(...){}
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
                    if(mask && WatchingMaskLifecycle())Guard([&]{ForgetMask(Id(mask),mask);});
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
                        }
                    });
                }
            }
            static Hook Bind(void* address)
            {return {address,reinterpret_cast<void*>(&Invoke),reinterpret_cast<void**>(&original)};}
        };
        using BindSkillKeyFn=void(__fastcall*)(void*,void**,void*,void*);
        BindSkillKeyFn originalBindSkillKey=nullptr;
        using TeamPadKeyFn=void*(__fastcall*)(void*,void*);
        TeamPadKeyFn originalTeamPadKey=nullptr;
        void ReportCombatKey(void* key)
        {
            if(!key || !CanQueueVisual(UI::KeyHints) || !uiThread.load())return;
            Guard([&]{
                auto* object=api.owner(key,nullptr);
                auto* t=object?api.transform(object,nullptr):nullptr;
                const int id=Id(t);
                if(!id)return;
                auto found=combat.hints.find(t);
                if(found!=combat.hints.end() && found->second==id)return;
                combat.reportedKeys[id]=t;scopedLayoutsChanged=true;
            });
        }
        void __fastcall OnBindSkillKey(void* panel,void** slot,void* parent,void* method)
        {
            // MonoActionBtnPanel passes the address of its serialized slot to the lazy factory.
            auto* previous=slot?*slot:nullptr;
            originalBindSkillKey(panel,slot,parent,method);
            if(slot && *slot!=previous)ReportCombatKey(*slot);
        }
        void* __fastcall OnTeamPadKey(void* row,void* method)
        {auto* key=originalTeamPadKey(row,method);ReportCombatKey(key);return key;}

        TeamPadKeyFn originalTeamAcquire=nullptr;
        AwakeFn originalSkillAwake=nullptr;
        void ReportCombatUnit(void* component,bool team)
        {
            if(!component || !CanQueueVisual(UI::PresetCount) || !uiThread.load())return;
            Guard([&]{
                auto* object=api.owner(component,nullptr);
                auto* t=object?api.transform(object,nullptr):nullptr;
                if(!t)return;
                // The pool may return the row before the game sets its final parent and name.
                combat.createdUnits[Id(t)]={t,team};scopedLayoutsChanged=true;
            });
        }
        void* __fastcall OnTeamAcquire(void* container,void* method)
        {auto* row=originalTeamAcquire(container,method);ReportCombatUnit(row,true);return row;}
        void __fastcall OnSkillAwake(void* skill,void* method)
        {originalSkillAwake(skill,method);ReportCombatUnit(skill,false);}
        using SetParentFn=void(__fastcall*)(void*,void*,bool);
        SetParentFn originalSetParent=nullptr;
        void __fastcall OnSetParent(void* moved,void* parent,bool keepWorld)
        {
            bool rebind=false;
            if(WatchingMaskLifecycle() && maskOwnership.below.count(moved))
                Guard([&]{rebind=api.parent(moved,nullptr)!=parent;});
            const bool watch=moved && !applying && uiThread.load(std::memory_order_relaxed)==GetCurrentThreadId();
            const bool topology=watch && (combat.fallbacks.count(moved) || combat.branches.count(parent) || combat.branches.count(moved) || combat.units.count(moved));
            const bool keyMove=watch && (combat.hintAncestors.count(moved) || combat.hintMembers.count(moved) || combat.hintMembers.count(parent));
            const bool watchRoutes=moved && uiThread.load(std::memory_order_relaxed)==GetCurrentThreadId();
            const bool routed=watchRoutes && combat.routedBelow.count(moved);
            const bool parentChanged=(topology || keyMove || routed) && api.parent(moved,nullptr)!=parent;
            const bool changed=parentChanged && (topology || keyMove);
            if(watchRoutes && !combat.areas.empty())
            {
                // Native enable/play can run on either side of the actual move. Read the live
                // hierarchy inside the call, then bind those reports to its final state.
                RouteSources deferred;
                {ReparentScope scope(moved,deferred);originalSetParent(moved,parent,keepWorld);}
                if((parentChanged || !routed) && combat.routedBelow.count(moved))RebindCombatRoutes(TakeCombatRoutes(moved));
                RebindCombatRoutes(deferred);
            }
            else originalSetParent(moved,parent,keepWorld);
            if(changed)
            {
                combat.detached=true;
                if(combat.fallbacks.count(moved) || combat.branches.count(moved) || (combat.branches.count(parent) && !combat.slotParents.count(parent)) ||
                    (combat.slotParents.count(parent) && !combat.slotParents.at(parent) && Name(moved)=="GrpSkill"))
                    combat.hierarchyChanged=true;
                combat.moved[Id(moved)]=moved;scopedLayoutsChanged=true;
            }
            if(!rebind)return;
            // Moving a group within one canvas need not re-enable its masks.
            // Only masks indexed beneath the moved transform require rebinding.
            Guard([&]{
                auto group=maskOwnership.below.find(moved);
                if(group!=maskOwnership.below.end())
                    maskOwnership.pending.insert(group->second.begin(),group->second.end());
            });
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
            LOAD(canvasRegistry,CanvasRegistry);LOAD(clipRegistry,ClipRegistry);
            LOAD(stringNew,StringNew);LOAD(find,FindObject);LOAD(transform,ObjectTransform);LOAD(owner,ComponentObject);LOAD(parent,Parent);LOAD(name,Name);
            LOAD(id,InstanceId);LOAD(resolve,FromId);LOAD(count,ChildCount);LOAD(component,ComponentByName);LOAD(childPath,FindTransform);LOAD(child,Child);LOAD(active,ActiveSelf);
            LOAD(rendererEnabled,ReadRendererEnabled);LOAD(setRendererEnabled,SetRendererEnabled);LOAD(scale,ReadScale);LOAD(local,ReadLocalPosition);LOAD(setScale,SetScale);
            LOAD(position,ReadPosition);LOAD(setPosition,SetPosition);LOAD(rect,ReadRect);LOAD(rotation,ReadRotation);
            LOAD(maskDirty,MaskSetParamsDirty);LOAD(maskRebuild,MaskRebuild);
            LOAD(rectClip,RectMaskPerformClipping);LOAD(mountedPrefab,MountedPrefab);
#undef LOAD
            api.color=reinterpret_cast<ColorGet>(address(profile.ReadCanvasColor));api.setAlpha=reinterpret_cast<FloatSet>(address(profile.SetCanvasAlpha));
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
                {address(profile.TeamAcquire),reinterpret_cast<void*>(&OnTeamAcquire),reinterpret_cast<void**>(&originalTeamAcquire)},
                {address(profile.SkillAwake),reinterpret_cast<void*>(&OnSkillAwake),reinterpret_cast<void**>(&originalSkillAwake)},
                {address(profile.BindSkillKey),reinterpret_cast<void*>(&OnBindSkillKey),reinterpret_cast<void**>(&originalBindSkillKey)},
                {address(profile.TeamPadKey),reinterpret_cast<void*>(&OnTeamPadKey),reinterpret_cast<void**>(&originalTeamPadKey)},
                {address(profile.SetTransformParent),reinterpret_cast<void*>(&OnSetParent),reinterpret_cast<void**>(&originalSetParent)},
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
