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
        struct Api
        {
            StringFn stringNew=nullptr;ObjectFn find=nullptr,transform=nullptr,owner=nullptr,parent=nullptr,name=nullptr;
            IdFn id=nullptr,count=nullptr;ResolveFn resolve=nullptr;NamedFn component=nullptr,childPath=nullptr;ChildFn child=nullptr;
            BoolGet active=nullptr,rendererEnabled=nullptr;BoolSet setRendererEnabled=nullptr;
            ColorGet color=nullptr;FloatSet setAlpha=nullptr;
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
        AwakeFn originalGraphicEnable=nullptr,originalGraphicLightActivate=nullptr,originalEffectEnable=nullptr,originalQuestEnable=nullptr,originalQuestTraceTick=nullptr;
        AwakeFn originalInteeKeyRefresh=nullptr,originalInteeSwitchKeyRefresh=nullptr;
        AwakeFn originalFeatureEffectMount=nullptr;
        EffectSetObjectFn originalEffectSetObject=nullptr;
        BoolSet originalEffectPlay=nullptr;
        AddOptionFn originalDialogAdd=nullptr,originalPickupAdd=nullptr;
        PrefabFn originalPrefabInstance=nullptr;
        struct VisualEvent
        {
            int id;
            void* token;
            UI::Preset preset;
            const char* type=nullptr;
            bool subtree=false,gameObject=false,playback=false;
            bool operator==(const VisualEvent& other) const
            {
                return id==other.id && token==other.token && preset==other.preset && type==other.type &&
                    subtree==other.subtree && gameObject==other.gameObject && playback==other.playback;
            }
        };
        struct VisualEventHash
        {
            size_t operator()(const VisualEvent& event) const noexcept {return std::hash<int>{}(event.id);}
        };
        struct QuestProbe {int object=0,transform=0;void* token=nullptr;};
        struct QuestProbeResult {QuestProbe probe;int source=0;void* sourceToken=nullptr;};
        constexpr size_t VisualEventBudget=512,QuestProbeBudget=4;
        std::deque<QuestProbe> pendingQuestProbes;
        std::unordered_map<int,void*> queuedQuestProbes;
        std::array<QuestProbeResult,4096> checkedQuestProbes{};
        std::mutex visualMutex;
        std::unordered_set<VisualEvent,VisualEventHash> visualEvents;
        std::deque<VisualEvent> visualOrder,typedVisualOrder;
        std::atomic<bool> watchVisuals{false},haveVisualEvents{false};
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
        std::unordered_set<void*> externalHudRoots;
        std::unordered_set<void*> activeHudRoots;
        bool checkSourcesAfterFilter=false;
        std::vector<int> layoutIds;
        std::unordered_map<std::string,int> layoutPaths;
        uint32_t effectiveMask=0;
        std::vector<Region> regions;
        struct Record
        {
            int id=0,object=0,transform=0,graphic=0,anchor=0,anchorTransform=0,smoothMask=0,rectMask=0;
            int layoutSource=0;
            std::string path,kind,scopePath;Match match;
            std::vector<std::pair<int,int>> chain;
            bool renderer=false,rect=false,rectKnown=false,layoutTarget=false,layoutOnly=false,layoutRoot=false,marginRoot=false,scaleRoot=false,applyScale=false;
            bool alphaChanged=false,rendererChanged=false;
            float alpha=1;bool enabled=true;
            Layout layout;V3 local{};V2 currentPosition{},canvasShift{};float factor=1;
            void* token=nullptr;void* graphicToken=nullptr;void* smoothMaskToken=nullptr;void* rectMaskToken=nullptr;void* layoutSourceToken=nullptr;
        };
        std::unordered_map<int,Record> records;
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
        void* Component(void* object,const char* type)
        {if(!object)return nullptr;auto* text=api.stringNew(type);return text?api.component(object,text,nullptr):nullptr;}
        // Native type names resolve through a hash table, but script names make
        // Unity scan every loaded MonoScript. UGUI graphics require CanvasRenderer;
        // masks, key markers and quest hints live on RectTransforms. Check the
        // native component first so unrelated effect nodes avoid script scans.
        void* GraphicOf(void* object,void** canvasOut=nullptr)
        {
            auto* canvas=Component(object,"CanvasRenderer");
            auto* graphic=canvas?Component(object,"Graphic"):nullptr;
            if(canvasOut)*canvasOut=graphic?canvas:nullptr;
            return graphic;
        }
        void* UiComponent(void* object,bool rect,const char* type){return rect?Component(object,type):nullptr;}
        bool HasRect(void* object){return Component(object,"RectTransform")!=nullptr;}
        // Masks clip descendants; a leaf mask has nothing to refresh after layout.
        bool MaskHost(void* object,void* transform){return transform && api.count(transform,nullptr)>0 && HasRect(object);}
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
                constexpr size_t pcKeyGroupOffset=0x150;
                if(auto* row=static_cast<unsigned char*>(Component(object,"MonoTeamBtn")))
                    state.teamPcGroup=*reinterpret_cast<void**>(row+pcKeyGroupOffset);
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
            if(!component || component!=record.token || !object || !anchor || api.owner(component,nullptr)!=object)return false;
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
        void RefreshMasks()
        {
            if(changedLayouts.empty())return;
            std::unordered_set<int> refreshed;
            for(const auto& pair:records)
            {
                const auto& r=pair.second;if(!r.smoothMask && !r.rectMask)continue;
                const bool changed=changedLayouts.count(r.transform) || std::any_of(r.chain.begin(),r.chain.end(),
                    [](const auto& edge){return changedLayouts.count(edge.second)!=0;});
                if(!changed)continue;
                for(bool rectangular:{false,true})
                {
                    const int id=rectangular?r.rectMask:r.smoothMask;
                    if(!id || !refreshed.insert(id).second)continue;
                    Guard([&]{
                        auto* mask=Resolve(id);auto* object=Resolve(r.object);
                        if(!mask || mask!=(rectangular?r.rectMaskToken:r.smoothMaskToken) || !object || api.owner(mask,nullptr)!=object ||
                            api.transform(object,nullptr)!=Resolve(r.transform) || !Active(r.transform))return;
                        if(rectangular)api.rectClip(mask,nullptr);
                        else {api.maskDirty(mask,nullptr);api.maskRebuild(mask,nullptr);}
                    });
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
        bool RegionNeeded(const Region& region)
        {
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
            externalHudRoots.clear();activeHudRoots.clear();
            RestoreAll();layoutIds.clear();layoutPaths.clear();records.clear();nodes.clear();covered.clear();attempted.clear();unitBindings.clear();
            hiddenDrawings.clear();partialRegions.clear();nextNodeSweep=nextRecordSweep=512;
            pendingQuestProbes.clear();queuedQuestProbes.clear();checkedQuestProbes.fill({});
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
        {return std::any_of(regions.begin(),regions.end(),[&](const Region& r){return r.source==id && r.sourceToken==token && r.preset==preset;});}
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
                if(!canvasTransform || Path(transform,canvasTransform).empty())return false;
                region.object=Id(object);region.transform=Id(transform);region.token=object;
                region.canvasTransform=Id(canvasTransform);
                region.path=std::string("GrpMainPage/@")+type+"/"+std::to_string(region.object);
            }
            if(region.path=="GrpMainPage" || Forbidden(region.path) || preset==UI::AllMainUi)return false;
            const auto existing=std::find_if(regions.begin(),regions.end(),[&](const Region& r){return r.path==region.path && r.preset==preset && r.token==region.token;});
            if(existing!=regions.end())
            {existing->source=source;existing->sourceToken=component;return true;}
            else
            {
                if(regions.size()>=256)return false;
                regions.push_back(std::move(region));
                if(regions.back().transform && RegionNeeded(regions.back()))externalHudRoots.insert(transform);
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
        void DiscoverDrawings(Node& cached,void* object,void* transform,int anchorId,int anchorTransformId,const std::string& scopePath)
        {
            const int transformId=cached.transform;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas);
            cached.graphic=Id(graphic);cached.graphicToken=graphic;cached.canvasToken=canvas;
            const bool rect=HasRect(object);
            const bool maskHost=rect && api.count(transform,nullptr)>0;
            auto* smoothMask=UiComponent(object,maskHost,"SmoothMask");
            auto* rectMask=UiComponent(object,maskHost,"RectMask2D");
            cached.smoothMaskToken=smoothMask;cached.rectMaskToken=rectMask;
            const bool expected=ExpectedGraphic(object,graphic);
            struct Drawing {void* component;const char* kind;bool renderer=false,layoutOnly=false;};
            std::vector<Drawing> drawings;
            if(expected && canvas)drawings.push_back({canvas,"CanvasRenderer"});
            // Every approved HUD region owns its descendant drawing
            // components. Renderer covers particles, meshes, trails and
            // lines without region-specific names or MonoUIEffect checks.
            if(auto* renderer=Component(object,"Renderer"))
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
            for(const auto& drawing:drawings)
            {
                auto* component=drawing.component;
                const int id=Id(component);auto old=records.find(id);
                if(old==records.end() && records.size()>=RecordLimit)
                {
                    ReclaimOnGrowth();
                    if(records.size()>=RecordLimit)continue;
                }
                if(old==records.end() || old->second.token!=component || old->second.object!=cached.object || old->second.path!=cached.path ||
                    old->second.chain!=cached.chain || old->second.graphicToken!=graphic)
                {
                    if(old!=records.end())Restore(old->second);
                    Record r;r.id=id;r.object=cached.object;r.transform=transformId;r.graphic=Id(graphic);r.graphicToken=graphic;
                    r.anchor=anchorId;r.anchorTransform=anchorTransformId;r.path=cached.path;r.scopePath=scopePath;r.kind=drawing.kind;r.match=cached.match;
                    r.renderer=drawing.renderer;r.token=component;r.chain=cached.chain;r.layoutOnly=drawing.layoutOnly;
                    r.smoothMask=Id(smoothMask);r.smoothMaskToken=smoothMask;
                    r.rectMask=Id(rectMask);r.rectMaskToken=rectMask;
                    records[id]=std::move(r);added.insert(id);
                }
                else
                {
                    auto& r=old->second;
                    if(r.match.presets!=cached.match.presets){r.match=cached.match;added.insert(id);}
                    if(r.smoothMaskToken!=smoothMask || r.rectMaskToken!=rectMask)
                    {
                        r.smoothMask=Id(smoothMask);r.smoothMaskToken=smoothMask;
                        r.rectMask=Id(rectMask);r.rectMaskToken=rectMask;
                    }
                }
            }
            // Keep each complete row together. The enclosing container is
            // animated independently, so it must retain its native position.
            const std::string teamContent="GrpMainPage/TeamBtnContainer/Content";
            if(Within(cached.path,teamContent) && cached.path.size()>teamContent.size() &&
                cached.path.find('/',teamContent.size()+1)==std::string::npos && records.size()<RecordLimit &&
                !records.count(transformId) && rect)
            {
                Record r;r.id=transformId;r.object=cached.object;r.transform=transformId;r.token=transform;
                r.anchor=rootId;r.anchorTransform=rootTransformId;r.path=cached.path;r.kind="HUDLayout";
                r.match=cached.match;r.match.unit=cached.path;r.chain=cached.chain;r.layoutOnly=r.layoutRoot=r.marginRoot=r.rect=r.rectKnown=true;
                records.emplace(transformId,std::move(r));added.insert(transformId);layoutIds.push_back(transformId);layoutPaths.emplace(cached.path,transformId);
            }
        }
        // A play notification can arrive without a mount, even after a nested child or
        // component was replaced. Reuse classifications, but check live drawing identities.
        bool SamePlaybackDrawings(const Node& node,void* object,void* transform)
        {
            if(node.hasRenderer || Component(object,"Renderer") || Component(object,"ParticleSystemRenderer"))return false;
            void* canvas=nullptr;auto* graphic=GraphicOf(object,&canvas);
            if(graphic!=node.graphicToken || (graphic && canvas!=node.canvasToken))return false;
            const bool maskHost=MaskHost(object,transform);
            return UiComponent(object,maskHost,"SmoothMask")==node.smoothMaskToken && UiComponent(object,maskHost,"RectMask2D")==node.rectMaskToken;
        }
        // The caller can only reuse a complete scan of a concrete transform.
        int DiscoverRegion(const Region& region,bool refresh=false,bool descendants=true,void* knownTransform=nullptr,bool playback=false,bool structuralProbe=false)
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
                    if(structuralProbe && knownObject)
                    {
                        node.graphic=previous->second.graphic;
                        node.graphicToken=previous->second.graphicToken;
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
                    node.match.presets=(node.match.presets&~KeyHintsMask)|(hint.isHint?KeyHintsMask:0);
                }
                Node& cached=sameNode?node:(nodes[transformId]=std::move(fresh));
                if(!cached.match.presets){allDescendants=false;continue;}
                bool minimalDrawingCache=false;
                if(!(cached.match.presets&effectiveMask) && !CustomVisibilityOverlaps(cached.path))
                {
                    minimalDrawingCache=(cached.match.presets&KeyHintAreas) && !LayoutDemand();
                    // Children inside an existing scale unit inherit its transform.
                    // Drawings used for visibility, clipping and new layout units
                    // still need full registration.
                    if(!minimalDrawingCache && refresh && !descendants && !hadDrawings && settings->scale!=1 &&
                        cached.match.unit!=cached.path)
                    {
                        const auto unit=layoutPaths.find(cached.match.unit);
                        if(unit!=layoutPaths.end() && std::any_of(cached.chain.begin(),cached.chain.end(),
                            [&](const auto& edge){return edge.second==unit->second;}))
                        {
                            const auto record=records.find(unit->second);
                            minimalDrawingCache=record!=records.end() && record->second.applyScale && Resolve(unit->second)==record->second.token;
                            if(minimalDrawingCache && MaskHost(object,item.transform))
                                minimalDrawingCache=!Component(object,"SmoothMask") && !Component(object,"RectMask2D");
                        }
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
                        {cached.graphicToken=GraphicOf(object);cached.graphic=Id(cached.graphicToken);}
                        // A pooled object can lose its key marker while its drawing is still hidden.
                        if(hadDrawings)
                            DiscoverDrawings(cached,object,item.transform,anchorId,anchorTransformId,scopePath);
                    }
                }
                else if(!reuse || cached.minimalDrawingCache || !SamePlaybackDrawings(cached,object,item.transform))
                    DiscoverDrawings(cached,object,item.transform,anchorId,anchorTransformId,scopePath);
                cached.minimalDrawingCache=minimalDrawingCache;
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
        void EnsureRegions(std::unordered_map<int,std::string>& scanned)
        {
            for(const auto& region:regions)
            {
                if(!RegionNeeded(region) || Covered(region.path) || attempted.count(region.path))continue;
                bool nested=false;
                for(const auto& other:regions)if(other.path!=region.path && RegionNeeded(other) && Within(region.path,other.path)){nested=true;break;}
                if(!nested)if(const int transform=DiscoverRegion(region))scanned.emplace(transform,region.path);
            }
        }
        void RegisterVisualSources(const std::vector<VisualEvent>& events)
        {
            if(regions.empty())regions=FixedRegions();
            for(const auto& event:events)if(event.preset!=UI::PresetCount && Resolve(event.id)==event.token)
                RegisterTypedRegion(event.token,event.preset,event.type);
        }
        QuestProbeResult& QuestProbeCache(int object)
        {
            return checkedQuestProbes[static_cast<unsigned>(object)%checkedQuestProbes.size()];
        }
        void PruneDrawingCache()
        {
            activeHudRoots.clear();
            for(auto it=records.begin();it!=records.end();)
                if(Resolve(it->first)!=it->second.token)
                {hiddenDrawings.erase(it->first);it=records.erase(it);}else ++it;
            for(auto it=nodes.begin();it!=nodes.end();)
                if(Resolve(it->first)!=it->second.transformToken)it=nodes.erase(it);else ++it;
            nextNodeSweep=std::min(NodeLimit,nodes.size()+512);
            nextRecordSweep=std::min(RecordLimit,records.size()+512);
        }
        void PruneLayoutCache()
        {
            layoutIds.erase(std::remove_if(layoutIds.begin(),layoutIds.end(),[](int id){
                const auto it=records.find(id);
                if(it==records.end() || !it->second.layoutRoot)return true;
                if(Resolve(id)==it->second.token)return false;
                records.erase(it);return true;
            }),layoutIds.end());
            for(auto it=layoutPaths.begin();it!=layoutPaths.end();)
                if(const auto r=records.find(it->second);r==records.end() || !r->second.layoutRoot || r->second.path!=it->first)
                    it=layoutPaths.erase(it);else ++it;
            for(auto it=unitBindings.begin();it!=unitBindings.end();)
                if(Resolve(it->second.transform)!=it->second.token)it=unitBindings.erase(it);else ++it;
        }
        void RefreshAdmissionRoots()
        {
            activeHudRoots.clear();externalHudRoots.clear();
            for(const auto& region:regions)if(region.transform && RegionNeeded(region))
                if(auto* t=Resolve(region.transform))externalHudRoots.insert(t);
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
                DiscoverRegion({path,UI::AllMainUi},true,false,transform,false,true);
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
        bool DiscoverVisuals(const std::vector<VisualEvent>& events,const std::unordered_map<int,std::string>& scanned)
        {
            const bool probeQuest=settings->scale!=1 || (effectiveMask&QuestTrackingMask);
            if(events.empty() && (!probeQuest || pendingQuestProbes.empty()))return false;
            // Generic effects inherit scale from an owning HUD unit. Direct
            // graphics still register immediately, including new unit drawings.
            struct Request {std::string path;int transform;bool subtree,playback;};
            std::vector<Request> requests;
            std::unordered_map<int,size_t> requestIndex;
            auto request=[&](const std::string& path,int transform,bool subtree,bool playback=false){
                auto [it,inserted]=requestIndex.try_emplace(transform,requests.size());
                if(inserted)requests.push_back({path,transform,subtree,playback});
                else {
                    auto& existing=requests[it->second];
                    existing.subtree|=subtree;
                    existing.playback=existing.playback && playback;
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
                if(settings->scale!=1 && scope.preset==UI::QuestTracking)scopedQuestRoots.insert(scope.transform);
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
            std::unordered_map<int,bool> questPrefabScopes;
            auto inQuestPrefabScope=[&](auto&& self,int transform,unsigned depth)->bool {
                if(!transform || depth>=48)return false;
                if(const auto cached=questPrefabScopes.find(transform);cached!=questPrefabScopes.end())return cached->second;
                // Reject map descendants before asking for their names or component types.
                auto* object=self(self,Parent(transform),depth+1)?Resolve(transform):nullptr;
                const bool allowed=object && Name(object)!="InLevelMapPage";
                questPrefabScopes.emplace(transform,allowed);
                return allowed;
            };
            auto questProbeAllowed=[&](int transform){
                if(questPrefabScopes.empty())
                {
                    questPrefabScopes.emplace(rootTransformId,true);
                    if(auto* canvas=CanvasTransform())questPrefabScopes.emplace(Id(canvas),true);
                }
                return inQuestPrefabScope(inQuestPrefabScope,transform,0);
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
                const bool internalSubtree=scope!=regions.end() && !scope->transform && event.subtree && event.preset==UI::PresetCount;
                const bool structuralOnly=internalSubtree && !SubtreeHasVisibilityTarget(eventPaths.at(transformId));
                const bool questBranch=structuralOnly && probeQuest && std::any_of(regions.begin(),regions.end(),[&](const Region& r){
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
                // Generic prefab and effect notifications share an instance cache.
                if(probeQuest && event.subtree && event.preset==UI::PresetCount && objectId && transformId)
                {
                    const auto& checked=QuestProbeCache(objectId);
                    const bool known=checked.probe.object==objectId && checked.probe.transform==transformId && checked.probe.token==object &&
                        (!checked.source || Resolve(checked.source)==checked.sourceToken);
                    if(!known && questProbeAllowed(Parent(transformId)))
                    {
                        auto [entry,inserted]=queuedQuestProbes.try_emplace(objectId,object);
                        if(inserted || entry->second!=object)
                        {
                            entry->second=object;
                            pendingQuestProbes.push_back({objectId,transformId,object});
                        }
                    }
                }
                if(scope==regions.end())continue;
                const auto& path=eventPaths.at(transformId);
                if(Forbidden(path))continue;
                if(structuralOnly)
                {
                    partialRegions.insert(scope->path);
                    QueueStructuralNode(transformId,transform,0);
                }
                else request(path,transformId,event.subtree,event.playback);
            }
            const auto registeredRegionCount=regions.size();
            // The typed lifecycle events register immediately. Only the fallback
            // for unknown prefab roots shares this work across render passes.
            for(size_t i=0;probeQuest && i<QuestProbeBudget && !pendingQuestProbes.empty();++i)
            {
                const auto probe=pendingQuestProbes.front();pendingQuestProbes.pop_front();
                const auto queued=queuedQuestProbes.find(probe.object);
                if(queued==queuedQuestProbes.end() || queued->second!=probe.token)continue;
                queuedQuestProbes.erase(queued);
                auto* object=Resolve(probe.object);auto* transform=Resolve(probe.transform);
                if(object!=probe.token || !transform || api.owner(transform,nullptr)!=object || !questProbeAllowed(probe.transform))continue;
                QuestProbeResult result{probe};
                bool checked=true;
                const bool rect=HasRect(object);
                for(const char* type:QuestHintTypes)if(auto* hint=UiComponent(object,rect,type))
                {
                    checked=RegisterTypedRegion(hint,UI::QuestTracking,type);
                    if(checked)
                    {
                        const int source=Id(hint);
                        const auto region=std::find_if(regions.begin(),regions.end(),[&](const Region& candidate){
                            return candidate.preset==UI::QuestTracking && candidate.source==source && candidate.sourceToken==hint;
                        });
                        result.source=source;result.sourceToken=hint;
                        if(region!=regions.end())request(region->path,probe.transform,true);
                    }
                    break;
                }
                if(checked)QuestProbeCache(probe.object)=result;
            }
            // Known nodes are reused. A new Graphic caches just its own node;
            // explicit prefab/effect/row events may fill a changed small subtree.
            for(const auto& entry:requests)
            {
                if(!scanned.empty() && regions.size()==registeredRegionCount)
                {
                    int transform=entry.transform;
                    bool alreadyScanned=false;
                    for(unsigned depth=0;transform && depth<=32;++depth,transform=Parent(transform))
                    {
                        const auto scan=scanned.find(transform);
                        if(scan==scanned.end() || !Within(entry.path,scan->second))continue;
                        const auto node=nodes.find(entry.transform);
                        alreadyScanned=node!=nodes.end() && node->second.path==entry.path &&
                            Resolve(entry.transform)==node->second.transformToken;
                        break;
                    }
                    if(alreadyScanned)continue;
                }
                int ancestor=Parent(entry.transform);
                bool coveredByRequest=false;
                for(unsigned depth=0;ancestor && depth<48;++depth,ancestor=Parent(ancestor))
                    if(const auto it=requestIndex.find(ancestor);it!=requestIndex.end() && requests[it->second].subtree &&
                        (!requests[it->second].playback || entry.playback))
                    {coveredByRequest=true;break;}
                if(coveredByRequest)continue;
                auto* target=Resolve(entry.transform);
                if(!target)continue;
                DiscoverRegion({entry.path,UI::AllMainUi},true,entry.subtree,target,entry.playback);
                // A newly reported key graphic can own renderer-only children.
                // Follow this concrete target even if its effect was reported first.
                if(!entry.subtree && (effectiveMask&KeyHintsMask))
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
            }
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
        Record* CacheLayoutRoot(const std::string& path,const Match& match,bool margin,bool scale,const Region* scope=nullptr)
        {
            if(Forbidden(path) || path=="GrpMainPage")return nullptr;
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
                    r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;
                }
                r.match.presets|=match.presets;r.match.edges|=match.edges;
                r.match.topRight=r.match.topRight || match.topRight;r.marginRoot=r.marginRoot || margin;r.scaleRoot=r.scaleRoot || scale;return &r;
            }
            auto* transform=scope?Resolve(scope->transform):Relative(Resolve(rootTransformId),path);if(!transform)return nullptr;
            const int id=Id(transform);if(records.count(id))return nullptr;
            auto* object=api.owner(transform,nullptr);if(!object)return nullptr;
            const bool rect=Component(object,"RectTransform")!=nullptr;
            if(!rect && !scope)return nullptr;
            Record r;r.id=id;r.object=Id(object);r.transform=id;r.token=transform;r.path=path;r.kind="HUDLayout";
            r.anchor=rootId;r.anchorTransform=rootTransformId;r.layoutOnly=r.layoutRoot=r.rectKnown=true;r.rect=rect;
            r.marginRoot=margin;r.scaleRoot=scale;r.match=match;r.match.unit=path;
            if(scope)
            {
                r.anchor=r.anchorTransform=scope->canvasTransform;
                r.layoutSource=scope->source;r.layoutSourceToken=scope->sourceToken;
            }
            if(!SetLayoutChain(r))return nullptr;
            r.smoothMaskToken=UiComponent(object,rect,"SmoothMask");r.smoothMask=Id(r.smoothMaskToken);
            r.rectMaskToken=UiComponent(object,rect,"RectMask2D");r.rectMask=Id(r.rectMaskToken);
            auto inserted=records.emplace(id,std::move(r));added.insert(id);layoutIds.push_back(id);layoutPaths.emplace(path,id);return &inserted.first->second;
        }
        void EnsureScopedQuestLayouts()
        {
            std::unordered_map<int,const Region*> scopes;
            for(const auto& region:regions)
                if(region.preset==UI::QuestTracking && region.canvasTransform &&
                    Resolve(region.source)==region.sourceToken && Resolve(region.object)==region.token)
                    scopes.try_emplace(region.transform,&region);

            for(const auto& [transform,scope]:scopes)
            {
                // Follow live ancestry: generated scope paths do not encode nesting.
                int parent=Parent(transform);
                unsigned depth=0;
                for(;parent && parent!=scope->canvasTransform && parent!=rootTransformId && !scopes.count(parent) && depth<48;++depth)
                    parent=Parent(parent);
                if(parent!=scope->canvasTransform)continue;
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
        }
        void SelectLayoutTargets()
        {
            for(auto& pair:records)
            {
                auto& r=pair.second;const bool scale=r.layoutRoot && r.scaleRoot && settings->scale!=1;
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
            for(auto& pair:records)
            {
                auto& r=pair.second;if(!layoutDirty.count(r.id) || !r.layoutTarget || !Identity(r))continue;auto* transform=Resolve(r.transform);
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
            for(const auto& pair:records)
            {
                const auto& r=pair.second;if(!r.layoutTarget || r.layoutSource || !layoutDirty.count(r.id))continue;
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
                unit.center=Point(MatrixOf(unit.transform),{});
                unit.active=Active(unit.transform) && (!binding.button || (Resolve(binding.button)==binding.buttonToken && Active(binding.button)));
            }
            for(const auto& pair:records)
            {const auto& r=pair.second;auto it=result.find(r.match.unit);if(!r.layoutOnly && it!=result.end() && !it->second.visible && !HiddenNow(r))it->second.visible=Active(r.transform);}
            if(settings->alignRightButtons)
            {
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
            for(auto& pair:records)
            {
                auto& r=pair.second;if(!layoutDirty.count(r.id) || !r.layoutTarget || !Identity(r))continue;auto* transform=Resolve(r.transform);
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
            if(!settings || restored || faulted.load() || layoutIds.empty() || !LayoutDemand())return;
            if(api.resolve(rootId,nullptr)!=rootToken)return;
            std::unordered_map<int,Matrix> linears;
            // One controller owns each unit. Native animations keep all child
            // transforms; only the unit's position and scale are composed here.
            for(int id:layoutIds)
            {
                const auto it=records.find(id);if(it==records.end())continue;
                auto& r=it->second;if(!r.layoutTarget || (!r.applyScale && Same(r.canvasShift,V2{})))continue;
                if(r.layoutSource && (!Identity(r) || Resolve(r.layoutSource)!=r.layoutSourceToken))
                {RestoreLayout(r);scopedLayoutsChanged=true;continue;}
                auto* transform=api.resolve(r.transform,nullptr);if(!transform || transform!=r.token)continue;
                if(r.chain.empty() || api.parent(transform,nullptr)!=api.resolve(r.chain.front().second,nullptr))continue;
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
            if(command&1)restoreToggled=!restoreToggled;
            const bool nextRestored=restoreToggled || holdRestoreDown.load(std::memory_order_acquire);
            const bool restoreChanged=nextRestored!=restored;
            const bool retiredSource=std::exchange(checkSourcesAfterFilter,false) && events.empty() &&
                std::any_of(regions.begin(),regions.end(),ExpiredRegion);
            const bool scopedLayoutChange=std::exchange(scopedLayoutsChanged,false) || retiredSource;
            const bool questWork=!pendingQuestProbes.empty() && (next->scale!=1 || next->hiddenPresets[UI::QuestTracking] || next->hiddenPresets[UI::AllMainUi]);
            if(next==settings && !captured && !command && !restoreChanged && !scopedLayoutChange && !questWork && pendingStructuralNodes.empty() && events.empty())return;
            restored=nextRestored;
            const auto previous=settings;settings=next;
            const bool uiChanged=!previous || !SameUi(*previous,*settings);
            if(!uiChanged && !captured && !command && !restoreChanged && !scopedLayoutChange && !questWork && pendingStructuralNodes.empty() && events.empty())return;
            visibilityDirty.clear();layoutDirty.clear();added.clear();
            bool force=!previous || captured!=0 || restoreChanged;
            const auto oldMask=effectiveMask;
            if(uiChanged)
            {
                effectiveMask=HiddenMask(*settings);
                if(!Demand() && !pendingStructuralNodes.empty())
                {
                    pendingStructuralNodes.clear();queuedStructuralNodes.clear();
                }
                RefreshAdmissionRoots();
                watchVisuals.store(Demand(),std::memory_order_release);
            }
            bool replaced=false;
            if(captured && !DiscoverRoot(captured,replaced))return;
            if(!Demand() && events.empty() && !(command&2)){RestoreAll();return;}
            if(!captured && !DiscoverRoot(0,replaced))return;force=force || replaced;
            const auto regionCount=regions.size();
            const bool removedRegions=(retiredSource || !events.empty()) && PruneRegions();
            RegisterVisualSources(events);
            if(!Demand() && !(command&2)){RestoreAll();return;}
            if(command&2){LoadRegions(true);MaintainLayouts();Export();ResetCache();LoadRegions(true);force=true;}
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
            if(force || uiChanged || scopedLayoutChange || !events.empty())LoadRegions();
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
                (preset==UI::PresetCount && !watchVisuals.load(std::memory_order_acquire)))return false;
            const DWORD thread=uiThread.load();return !thread || thread==GetCurrentThreadId();
        }
        bool AcceptVisualSource(void* source,bool gameObject,bool subtree)
        {
            // Awake can establish new scopes at render.
            if(!mainTransform || pendingPage.load(std::memory_order_acquire))return true;
            auto* owner=gameObject?source:api.owner(source,nullptr);
            auto* target=owner?api.transform(owner,nullptr):nullptr;
            std::array<void*,49> ancestors;
            auto* t=target;
            bool knownRegion=false,canvasCandidate=false;
            for(size_t depth=0;t && depth<ancestors.size();++depth,t=api.parent(t,nullptr))
            {
                ancestors[depth]=t;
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
                    canvasCandidate=true;break;
                }
                if(t==pagesTransform || t==canvasTransformToken)
                {
                    canvasCandidate=true;
                    if(subtree && depth && (settings->scale!=1 || (effectiveMask&QuestTrackingMask)) &&
                        Name(ancestors[depth-1])=="InLevelMapPage")canvasCandidate=false;
                    break;
                }
            }
            // Unknown prefab roots may host quest types without a dedicated
            // callback. Only a positive typed probe can schedule HUD discovery.
            if(canvasCandidate && subtree && target && (settings->scale!=1 || (effectiveMask&QuestTrackingMask)))
            {
                const int object=Id(owner),transform=Id(target);
                const auto& checked=QuestProbeCache(object);
                if(checked.probe.object==object && checked.probe.token==owner && checked.probe.transform==transform &&
                    (!checked.source || api.resolve(checked.source,nullptr)==checked.sourceToken))return false;
                auto [entry,inserted]=queuedQuestProbes.try_emplace(object,owner);
                if(inserted || entry->second!=owner)
                {
                    entry->second=owner;pendingQuestProbes.push_back({object,transform,owner});
                }
            }
            return false;
        }
        bool QueueVisual(void* component,UI::Preset preset=UI::PresetCount,const char* type=nullptr,bool subtree=false,bool gameObject=false,bool playback=false)
        {
            if(!component || !CanQueueVisual(preset))return false;
            bool queued=false;
            try{Guard([&]{
                if(preset==UI::PresetCount && !AcceptVisualSource(component,gameObject,subtree))
                {checkSourcesAfterFilter=true;return;}
                const int id=Id(component);if(!id)return;
                std::lock_guard<std::mutex> lock(visualMutex);
                const VisualEvent event{id,component,preset,type,subtree,gameObject,playback};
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
        bool QueueEffectInstance(void* effect,bool playback=false)
        {
            if(!effect || !CanQueueVisual(UI::PresetCount))return false;
            bool queued=false;
            Guard([&]{
                // Both effect owners store the mounted GameObject at 0x20 in both 7.2 builds.
                auto* instance=*reinterpret_cast<void**>(static_cast<unsigned char*>(effect)+0x20);
                if(instance){QueueVisual(instance,UI::PresetCount,nullptr,true,true,playback);queued=true;}
            });
            return queued;
        }
        void __fastcall OnEffectEnable(void* effect,void* method)
        {originalEffectEnable(effect,method);if(!QueueEffectInstance(effect))QueueVisual(effect,UI::PresetCount,nullptr,true);}
        void __fastcall OnEffectSetObject(void* effect,void* prefab,void* method)
        {originalEffectSetObject(effect,prefab,method);QueueEffectInstance(effect);}
        void __fastcall OnEffectPlay(void* effect,bool includeChildren,void* method)
        {originalEffectPlay(effect,includeChildren,method);QueueEffectInstance(effect,true);}
        void __fastcall OnFeatureEffectMount(void* effect,void* method)
        {originalFeatureEffectMount(effect,method);QueueEffectInstance(effect);}
        void __fastcall OnQuestEnable(void* quest,void* method)
        {originalQuestEnable(quest,method);QueueVisual(quest,UI::QuestTracking,"MonoQuestHintText",true);}
        void __fastcall OnQuestTraceTick(void* trace,void* method)
        {
            originalQuestTraceTick(trace,method);
            if(!trace || !ready.load(std::memory_order_acquire))return;
            const DWORD thread=uiThread.load();if(thread && thread!=GetCurrentThreadId())return;
            // Report only instances missing from the ordinary region registry.
            // No separate quest rendering state or cache is maintained here.
            Guard([&]{if(!KnownRegionSource(Id(trace),trace,UI::QuestTracking))
                QueueVisual(trace,UI::QuestTracking,"MonoQuestTrace",true);});
        }
        void* __fastcall OnDialogAdd(void* panel,int index,void* method)
        {auto* result=originalDialogAdd(panel,index,method);QueueVisual(panel,UI::Interaction,"MonoInteePanel",true);return result;}
        void* __fastcall OnPickupAdd(void* panel,int index,void* method)
        {auto* result=originalPickupAdd(panel,index,method);QueueVisual(panel,UI::Interaction,"MonoInteePanel",true);return result;}
        void QueueInteeKeys(void* panel)
        {
            if(!panel || !ready.load(std::memory_order_acquire))return;
            const DWORD thread=uiThread.load();if(thread && thread!=GetCurrentThreadId())return;
            Guard([&]{
                if(!KnownRegionSource(Id(panel),panel,UI::Interaction))QueueVisual(panel,UI::Interaction,"MonoInteePanel",true);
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
        {auto* result=originalPrefabInstance(plugin,index,parent,mount,method);QueueVisual(result,UI::PresetCount,nullptr,true);return result;}
        void __fastcall OnRender(void* method)
        {
            originalRender(method);if(!ready.load(std::memory_order_acquire) || applying)return;
            DWORD empty=0;uiThread.compare_exchange_strong(empty,GetCurrentThreadId());if(uiThread.load()!=GetCurrentThreadId())return;
            applying=true;bool ok=false;try{ok=Guard([]{ClearFrame();Update();MaintainLayouts();MaintainVisibility();});}catch(...){}
            if(!ok){faulted.store(true);ready.store(false);try{RestoreAll();}catch(...){}}
            applying=false;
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
            LOAD(stringNew,StringNew);LOAD(find,FindObject);LOAD(transform,ObjectTransform);LOAD(owner,ComponentObject);LOAD(parent,Parent);LOAD(name,Name);
            LOAD(id,InstanceId);LOAD(resolve,FromId);LOAD(count,ChildCount);LOAD(component,ComponentByName);LOAD(childPath,FindTransform);LOAD(child,Child);LOAD(active,ActiveSelf);
            LOAD(rendererEnabled,ReadRendererEnabled);LOAD(setRendererEnabled,SetRendererEnabled);LOAD(scale,ReadScale);LOAD(local,ReadLocalPosition);LOAD(setScale,SetScale);
            LOAD(position,ReadPosition);LOAD(setPosition,SetPosition);LOAD(rect,ReadRect);LOAD(rotation,ReadRotation);
            LOAD(maskDirty,MaskSetParamsDirty);LOAD(maskRebuild,MaskRebuild);
            LOAD(rectClip,RectMaskPerformClipping);
#undef LOAD
            api.color=reinterpret_cast<ColorGet>(address(profile.ReadCanvasColor));api.setAlpha=reinterpret_cast<FloatSet>(address(profile.SetCanvasAlpha));
            api.setLocal=reinterpret_cast<V3Set>(address(profile.SetLocalPosition));auto* target=address(profile.WillRender);auto* awake=address(profile.MainAwake);
            struct Hook {void* target;void* callback;void** original;};
            const Hook hooks[]={
                {target,reinterpret_cast<void*>(&OnRender),reinterpret_cast<void**>(&originalRender)},
                {awake,reinterpret_cast<void*>(&OnAwake),reinterpret_cast<void**>(&originalAwake)},
                {address(profile.GraphicEnable),reinterpret_cast<void*>(&OnGraphicEnable),reinterpret_cast<void**>(&originalGraphicEnable)},
                {address(profile.GraphicLightActivate),reinterpret_cast<void*>(&OnGraphicLightActivate),reinterpret_cast<void**>(&originalGraphicLightActivate)},
                {address(profile.EffectEnable),reinterpret_cast<void*>(&OnEffectEnable),reinterpret_cast<void**>(&originalEffectEnable)},
                {address(profile.EffectSetObject),reinterpret_cast<void*>(&OnEffectSetObject),reinterpret_cast<void**>(&originalEffectSetObject)},
                {address(profile.EffectPlay),reinterpret_cast<void*>(&OnEffectPlay),reinterpret_cast<void**>(&originalEffectPlay)},
                {address(profile.FeatureEffectMount),reinterpret_cast<void*>(&OnFeatureEffectMount),reinterpret_cast<void**>(&originalFeatureEffectMount)},
                {address(profile.QuestEnable),reinterpret_cast<void*>(&OnQuestEnable),reinterpret_cast<void**>(&originalQuestEnable)},
                {address(profile.QuestTraceTick),reinterpret_cast<void*>(&OnQuestTraceTick),reinterpret_cast<void**>(&originalQuestTraceTick)},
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
    void Publish(std::shared_ptr<const UI::Settings> value){std::atomic_store_explicit(&pending,std::move(value),std::memory_order_release);}
    void Run(const Native::Profile& profile)
    {
        const auto directory=Support::PluginDirectory();if(directory.empty())return;Reload();
        if(!Initialize(profile,reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))))return;
        auto notification=FindFirstChangeNotificationW(directory.c_str(),FALSE,FILE_NOTIFY_CHANGE_LAST_WRITE|FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_SIZE);
        bool restoreHeld=false,dumpHeld=false,reloadPending=false;uint64_t reloadAfter=0;
        std::array<uint64_t,XUSER_MAX_COUNT> retryPadAt{};
        for(;;)
        {
            if(notification==INVALID_HANDLE_VALUE)Sleep(16);
            else
            {
                const auto event=WaitForSingleObject(notification,16);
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
