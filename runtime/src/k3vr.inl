// K3XPC 1.2.1. Included once from vk.cpp outside namespace rsx.
// The renderer and XR use the same VkQueue. All submissions and handoffs
// are ordered by queue_lock. Never hold that lock during xrWaitFrame.
#include "k3vr.h"
#ifndef _WIN32
// The upstream Linux renderer also includes vk.cpp. Keep it independent
// of the Windows OpenXR loader and preserve its original desktop path.
namespace k3vr {
static constexpr bool enabled=false, timeline=false;
static constexpr VkPhysicalDevice target=nullptr;
static int opt(const char*, int d){return d;}
static bool initialize(std::vector<const char*>&, uint32_t&){return false;}
static void choose(){}
static bool extensions(std::vector<const char*>&, int){return false;}
static bool start(std::mutex&){return false;}
static bool copyScene(VkCommandBuffer, const rsx::Present&){return false;}
static void publish(const rsx::Present&){}
static void stop(){}
Look consume(bool, bool){return {};}
Look predict(){return {};}
bool pad(PadState&){return false;}
void center(){}
float eyeSpacingMM(){return 0;}
float hudScale(){return 1;}
Look cameraOffset(){return {};}
void markAim(float,float,float,float,float,float){}
}
#else
#include "pad.h"
#include <cmath>
#include <sstream>
#include <algorithm>
#include <chrono>
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
namespace k3vr {
using namespace rsx;
constexpr float DEG=57.29577951f;
static uint64_t ms(){ return GetTickCount64(); }
static int opt(const char *k,int d){auto p=getenv(k);return p?atoi(p):d;}
static bool ok(XrResult r,const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    static std::atomic<int> n{0};
    if(n++<30) kz_log("K3VR: %s failed %d",what,int(r));
    return false;
}
#define XRCHK(call) ok((call),#call)
static XrInstance xr{};
static XrSystemId systemId{};
static XrSession session{};
static XrSpace local{}, view{};
static XrSessionState state{};
static std::thread worker;
static std::atomic<bool> quitXR{},ready{},reset{};
static bool running{}, enabled{},timeline{}, seatswap{};
static int width,height;
static std::mutex* queueMutex;
static float fov;
static bool cinema;
static std::vector<char> vkExt[2];
static VkPhysicalDevice target{};
static uint64_t submitted{};
static XrQuaternionf rendered{0,0,0,1};
static bool immersive{},stereo{};
// Only the XR worker reads OpenXR views. Publish scalar values to the
// camera and render threads. Each pair uses one sample for both eyes.
static std::atomic<float> spacingMM{}, hudFactor{1.f};
static std::atomic<bool> worldActive{};
float eyeSpacingMM() {
    return worldActive.load(std::memory_order_relaxed) ? spacingMM.load(std::memory_order_relaxed) : 0.f;
}
float hudScale() {
    return worldActive.load(std::memory_order_relaxed) ? hudFactor.load(std::memory_order_relaxed) : 1.f;
}

struct Eye {
    XrSwapchain chain{};
    std::vector<XrSwapchainImageVulkanKHR> images;
    VkImage cache{};
    VkDeviceMemory memory{};
    uint32_t slot{};
};
static Eye eye[2];
static VkCommandPool pool{};
static VkCommandBuffer commands{};
static VkFence fence{};
struct Tracking {
    std::mutex guard;
    PadState pad;
    XrQuaternionf q{0,0,0,1},sampled{0,0,0,1};
    bool valid=false, initialized=false;
    uint64_t poseTime=0, inputTime=0, controlTime=0;
    float right=0,up=0,lastRight=0,lastUp=0;
    float yaw=0,pitch=0;
    bool hand=false,vehicle=false,sampleHand=false;
    float appliedX=0,appliedY=0,relX=0,relY=0,sampleX=0,sampleY=0,mx=0,my=0;
    uint64_t markTime=0;
};
// Headset and selected hand are measured in the same LOCAL reference space.
static int aimMode;
static XrAction handAction{};
static XrSpace handSpace{};
static XrPath handPath{};
static bool handValid;
static float handYaw,handPitch;
static void readHand(XrTime time){
    handValid=false;
    if(!aimMode||!handSpace)return;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action=handAction;gi.subactionPath=handPath;
    XrActionStatePose ps{XR_TYPE_ACTION_STATE_POSE};
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if(XR_FAILED(xrGetActionStatePose(session,&gi,&ps))||!ps.isActive||
       XR_FAILED(xrLocateSpace(handSpace,local,time,&loc))||
       !(loc.locationFlags&XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))return;
    const auto q=loc.pose.orientation;
    handYaw=atan2f(-2*(q.x*q.z+q.w*q.y),1-2*(q.x*q.x+q.y*q.y))*DEG;
    handPitch=asinf(std::clamp(2*(q.x*q.w-q.y*q.z),-1.f,1.f))*DEG;
    handValid=std::isfinite(handYaw)&&std::isfinite(handPitch);
}
static Tracking tracking;

static bool valid(uint64_t t){return tracking.valid && t-tracking.poseTime<250;}
void center(){reset=true;}
static Look sampleAim(Tracking& s,bool step){
    const bool active=s.hand && !s.vehicle;
    const float dx=active?s.relX:0.f,dy=active?s.relY:0.f;
    s.sampled=s.q;
    s.sampleX=dx;s.sampleY=dy;s.sampleHand=active;
    // Drive the original player aiming code. Subtract the hand-only rotation
    // later, on the rendered camera, keeping weapon and shot logic together.
    const float x=s.right+dx,y=s.up+dy;
    Look out{remainderf(x-s.lastRight,360.f),y-s.lastUp,true};
    if(step){s.lastRight=x;s.lastUp=y;s.appliedX=dx;s.appliedY=dy;}
    return out;
}
Look consume(bool allow,bool vehicle) {
    if(!ready)return {};
    auto& s=tracking;std::lock_guard g(s.guard);const auto t=ms();
    if(!allow||!valid(t)){s.controlTime=0;return {};}
    if(t-s.controlTime>300 || !s.controlTime || s.vehicle!=vehicle){
        s.lastRight=s.right+s.appliedX;s.lastUp=s.up+s.appliedY;
        kz_log("K3VR: %s aim engaged (%s)",s.hand&&!vehicle?(aimMode==1?"right":"left"):"head",vehicle?"vehicle":"soldier");
    }
    s.vehicle=vehicle;s.controlTime=t;
    return sampleAim(s,true);
}
Look predict(){
    if(!ready)return {};
    auto& s=tracking;std::lock_guard g(s.guard);
    auto t=ms(); if(!valid(t)||t-s.controlTime>200)return {};
    return sampleAim(s,false);
}
Look cameraOffset(){
    if(!ready || !aimMode)return {};
    auto& s=tracking;std::lock_guard g(s.guard);
    const auto t=ms();
    if(!s.sampleHand||!s.controlTime||t-s.controlTime>230||!valid(t))return {};
    return {-s.sampleX,-s.sampleY,true};
}
void markAim(float x,float y,float az,float el,float camAz,float camEl){
    auto& s=tracking;std::lock_guard g(s.guard);
    const auto t=ms();
    s.mx=x; s.my=y; s.markTime=t;
    static uint64_t last;
    if(t-last>500 && getenv("KZ_VR_TRACE")){
        last=t;
        kz_log("K3VR: aim %s head %.1f %.1f relative %.1f %.1f weapon %.2f %.2f view %.2f %.2f marker %.3f %.3f",aimMode==1?"right":"left",s.yaw,s.pitch,s.sampleX,s.sampleY,az,el,camAz,camEl,x,y);
    }
}
bool pad(PadState& p){
    if(!ready) return false;
    auto& s=tracking; std::lock_guard g(s.guard);
    if(ms()-s.inputTime>250)return false;
    auto& q=s.pad;
    p.d1|=q.d1; p.d2|=q.d2;
    auto mix=[](uint8_t& a,uint8_t b){if(abs(int(b)-128)>abs(int(a)-128))a=b;};
    mix(p.lx,q.lx);mix(p.ly,q.ly);mix(p.rx,q.rx);mix(p.ry,q.ry);
    p.l2=std::max(p.l2,q.l2); p.r2=std::max(p.r2,q.r2);
    return q.d1||q.d2||q.lx!=128||q.ly!=128||q.rx!=128||q.ry!=128;
}
static void updatePose(const XrQuaternionf& q,bool focus) {
    // OpenXR forward = rotated -Z. Positive game yaw is right, pitch is up.
    float yaw=atan2f(-2*(q.x*q.z+q.w*q.y),1-2*(q.x*q.x+q.y*q.y))*DEG;
    float pitch=asinf(std::clamp(2*(q.x*q.w-q.y*q.z),-1.f,1.f))*DEG;
    auto t=ms(); auto& s=tracking; std::lock_guard g(s.guard);
    float dy=remainderf(yaw-s.yaw,360.f),dp=pitch-s.pitch;
    bool recenter=reset.exchange(false);
    if(!focus||!valid(t)||!s.initialized||recenter||fabsf(dy)>65||fabsf(dp)>55){
        s.lastRight=s.right;s.lastUp=s.up; s.controlTime=0;
        if(recenter)kz_log("K3VR: recentered at yaw %.1f pitch %.1f",yaw,pitch);
    } else {s.right+=dy; s.up+=dp;}
    bool tracked=aimMode&&focus&&handValid;
    if(tracked!=s.hand)kz_log("K3VR: %s controller pose %s",aimMode==2?"left":"right",tracked?"active":"lost, using head aim");
    s.hand=tracked;
    // Clamp excursions near game limits instead of spinning the character
    // when a resting controller points behind the player.
    s.relX=tracked?std::clamp(remainderf(handYaw-yaw,360.f),-78.f,78.f):0.f;
    s.relY=tracked?std::clamp(handPitch-pitch,-55.f,55.f):0.f;
    s.yaw=yaw;s.pitch=pitch;s.initialized=true;s.poseTime=t;s.valid=focus;
    // The game tracks yaw/pitch. Leave roll to the compositor.
    float y=-yaw/(2*DEG),p=pitch/(2*DEG);
    s.q={sinf(p)*cosf(y),sinf(y)*cosf(p),-sinf(y)*sinf(p),cosf(y)*cosf(p)};
}
static PFN_xrGetVulkanGraphicsRequirementsKHR requirements;
static PFN_xrGetVulkanGraphicsDeviceKHR deviceFor;
static PFN_xrGetVulkanInstanceExtensionsKHR instExt;
static PFN_xrGetVulkanDeviceExtensionsKHR devExt;
static bool extensions(std::vector<const char*>& dst,int dev) {
    auto& buf=vkExt[dev];
    auto get=dev?devExt:instExt;
    uint32_t n=0;
    if(!XRCHK(get(xr,systemId,0,&n,nullptr)))return false;
    buf.resize(n+1);
    if(!XRCHK(get(xr,systemId,n,&n,buf.data())))return false;
    char* ctx=nullptr;
    for(char* k=strtok_s(buf.data()," ",&ctx);k;k=strtok_s(nullptr," ",&ctx)){
        if(!strcmp(k,"VK_KHR_timeline_semaphore")) timeline=true;
        if(std::none_of(dst.begin(),dst.end(),[&](auto u){return !strcmp(k,u);}))dst.push_back(k);
    }
    return true;
}
static bool initialize(std::vector<const char*>& names,uint32_t& version) {
    if(!opt("K3VR",0))return false;
    kz_log("K3VR: starting OpenXR Vulkan bridge");
    const char* ext=XR_KHR_VULKAN_ENABLE_EXTENSION_NAME;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(ci.applicationInfo.applicationName,"K3XPC VR");
    ci.applicationInfo.apiVersion=XR_MAKE_VERSION(1,0,0);
    ci.enabledExtensionCount=1;ci.enabledExtensionNames=&ext;
    if(!XRCHK(xrCreateInstance(&ci,&xr)))return false;
    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    if(XRCHK(xrGetInstanceProperties(xr,&props)))kz_log("K3VR: runtime %s",props.runtimeName);
    XrSystemGetInfo si{XR_TYPE_SYSTEM_GET_INFO};si.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if(!XRCHK(xrGetSystem(xr,&si,&systemId)))return false;
    auto fn=[](const char* name,auto& ptr){return XRCHK(xrGetInstanceProcAddr(xr,name,reinterpret_cast<PFN_xrVoidFunction*>(&ptr)));};
    if(!fn("xrGetVulkanGraphicsRequirementsKHR",requirements)||!fn("xrGetVulkanGraphicsDeviceKHR",deviceFor)||
       !fn("xrGetVulkanInstanceExtensionsKHR",instExt)||!fn("xrGetVulkanDeviceExtensionsKHR",devExt))return false;
    XrGraphicsRequirementsVulkanKHR gr{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if(!XRCHK(requirements(xr,systemId,&gr)))return false;
    version=std::max(version,VK_MAKE_VERSION(XR_VERSION_MAJOR(gr.minApiVersionSupported),XR_VERSION_MINOR(gr.minApiVersionSupported),0));
    if(!extensions(names,0))return false;
    enabled=true;return true;
}
static void choose(){
    if(enabled && !XRCHK(deviceFor(xr,systemId,vk.inst,&target)))enabled=false;
}
enum Key {MOVE,TURN,LT,RT,LG,RG,A,B,X,Y,LS,RS,PAUSE,NUM};
static XrActionSet actions{};
static XrAction keys[NUM]{};
static XrPath path(const std::string& s) {
    XrPath p=XR_NULL_PATH; XRCHK(xrStringToPath(xr,s.c_str(),&p));return p;
}
static bool setupActions(){
    XrActionSetCreateInfo ci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy_s(ci.actionSetName,"gamepad"); strcpy_s(ci.localizedActionSetName,"Killzone controls");
    if(!XRCHK(xrCreateActionSet(xr,&ci,&actions)))return false;
    const char* name[]={"move","turn","aim","fire","cover","grenade","jump","interact","reload","switch","sprint","melee","pause"};
    for(int k=0;k<NUM;++k) {
        XrActionCreateInfo i{XR_TYPE_ACTION_CREATE_INFO};
        i.actionType=k<=TURN?XR_ACTION_TYPE_VECTOR2F_INPUT:k<=RG?XR_ACTION_TYPE_FLOAT_INPUT:XR_ACTION_TYPE_BOOLEAN_INPUT;
        strcpy_s(i.actionName,name[k]); strcpy_s(i.localizedActionName,name[k]);
        if(!XRCHK(xrCreateAction(actions,&i,&keys[k])))return false;
    }
    if(aimMode){
        handPath=path(aimMode==1?"/user/hand/right":"/user/hand/left");
        XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
        ci.actionType=XR_ACTION_TYPE_POSE_INPUT;ci.countSubactionPaths=1;ci.subactionPaths=&handPath;
        strcpy_s(ci.actionName,"weapon_pointer");strcpy_s(ci.localizedActionName,"Weapon aim");
        if(!XRCHK(xrCreateAction(actions,&ci,&handAction)))return false;
    }
    auto suggest=[](const char* profile,int kind) {
        std::vector<XrActionSuggestedBinding> b;
        auto bind=[&](int k,int r,const char* suffix){
            b.push_back({keys[k],path(std::string(r?"/user/hand/right/input/":"/user/hand/left/input/")+suffix)});
        };
        if(aimMode)b.push_back({handAction,path(aimMode==1?"/user/hand/right/input/aim/pose":"/user/hand/left/input/aim/pose")});
        if(kind==2){bind(A,1,"select/click");bind(B,0,"select/click");bind(PAUSE,0,"menu/click");}
        else {
            for(int i=0;i<2;i++){
                bind(MOVE+i,i,"thumbstick");bind(LT+i,i,"trigger/value");
                bind(LG+i,i,"squeeze/value");bind(LS+i,i,"thumbstick/click");
            }
            bind(A,1,"a/click"); bind(B,1,"b/click");
            bind(X,0,kind?"a/click":"x/click");bind(Y,0,kind?"b/click":"y/click");
            if(!kind)bind(PAUSE,0,"menu/click");
        }
        XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        info.interactionProfile=path(profile); info.suggestedBindings=b.data();info.countSuggestedBindings=(uint32_t)b.size();
        auto result=xrSuggestInteractionProfileBindings(xr,&info);kz_log("K3VR: bindings %s %d",profile,result);
    };
    suggest("/interaction_profiles/oculus/touch_controller",0);
    suggest("/interaction_profiles/valve/index_controller",1);
    suggest("/interaction_profiles/khr/simple_controller",2);
    XrSessionActionSetsAttachInfo at{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    at.countActionSets=1;at.actionSets=&actions;
    if(!XRCHK(xrAttachSessionActionSets(session,&at)))return false;
    if(aimMode){
        XrActionSpaceCreateInfo sp{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        sp.action=handAction;sp.subactionPath=handPath;sp.poseInActionSpace.orientation.w=1;
        if(!XRCHK(xrCreateActionSpace(session,&sp,&handSpace)))handSpace=XR_NULL_HANDLE;
    }
    return true;
}
static bool hasActions;
static void controls(XrTime when){
    handValid=false;
    if(!hasActions)return;
    XrActiveActionSet active{actions,XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO}; sync.countActiveActionSets=1;sync.activeActionSets=&active;
    if(xrSyncActions(session,&sync)!=XR_SUCCESS)return;
    readHand(when);
    XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
    auto button=[&](Key k){XrActionStateBoolean v{XR_TYPE_ACTION_STATE_BOOLEAN};get.action=keys[k];return XR_SUCCEEDED(xrGetActionStateBoolean(session,&get,&v))&&v.isActive&&v.currentState;};
    auto analog=[&](Key k){XrActionStateFloat v{XR_TYPE_ACTION_STATE_FLOAT};get.action=keys[k];return XR_SUCCEEDED(xrGetActionStateFloat(session,&get,&v))&&v.isActive&&v.currentState>.5f;};
    auto stick=[&](Key k){XrActionStateVector2f v{XR_TYPE_ACTION_STATE_VECTOR2F};get.action=keys[k];return XR_SUCCEEDED(xrGetActionStateVector2f(session,&get,&v))&&v.isActive?v.currentState:XrVector2f{};};
    auto l=stick(MOVE),r=stick(TURN);
    auto axis=[](float a)->uint8_t{return fabsf(a)<.14f?128:uint8_t(std::clamp(128+int(128*a),0,255));};
    PadState p;
    p.lx=axis(l.x);p.ly=axis(-l.y);p.rx=axis(r.x);p.ry=axis(-r.y);
    // Original KZ3 layout. Two grips + right stick supply the d-pad.
    bool left=analog(LG),right=analog(RG),lt=analog(LT),rt=analog(RT),a=button(A),b=button(B);
    if(aimMode==2)std::swap(lt,rt);
    bool combo=left&&right;
    p.d1=(button(LS)?2:0)|(lt?4:0)|((button(PAUSE)||(a&&b))?8:0);
    p.d2=(rt?8:0)|(button(RS)?4:0)|((a&&!b)?64:0)|((b&&!a)?32:0)|(button(X)?128:0)|(button(Y)?16:0);
    if(combo){
        p.d1|=(r.y>.55f?16:r.y<-.55f?64:r.x>.55f?32:r.x<-.55f?128:0);
        p.rx=p.ry=128;
    }else{if(left){p.d2|=1;p.l2=255;}if(right){p.d2|=2;p.r2=255;}}
    if(button(LS)&&button(RS)){p.d1&=~2;p.d2&=~4;static uint64_t next;if(ms()>next){center();next=ms()+900;}}
    // A trigger tap can be shorter than one 15 Hz game logic tick.
    static uint64_t keep[2]{};
    static bool wasLT=false,wasRT=false;
    if(lt && !wasLT)keep[0]=ms()+100;
    if(rt && !wasRT)keep[1]=ms()+100;
    wasLT=lt;wasRT=rt;
    if(ms()<keep[0])p.d1|=4;
    if(ms()<keep[1])p.d2|=8;
    std::lock_guard g(tracking.guard);
    if(tracking.pad.d1!=p.d1||tracking.pad.d2!=p.d2)kz_log("K3VR: XR controls d1=%02x d2=%02x",p.d1,p.d2);
    tracking.pad=p;tracking.inputTime=ms();
}

static bool gfx(VkResult r,const char* what){
    if(r==VK_SUCCESS)return true;
    kz_log("K3VR: %s failed VkResult %d",what,int(r));return false;
}
static bool surfaces(){
    uint32_t n=0;
    XrViewConfigurationView cfg[2]={{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    if(!XRCHK(xrEnumerateViewConfigurationViews(xr,systemId,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,2,&n,cfg))||n!=2)return false;
    int request=opt("K3VR_WIDTH",int(cfg[0].recommendedImageRectWidth));
    width=std::min(std::max(320,request),int(std::min(cfg[0].maxImageRectWidth,cfg[1].maxImageRectWidth)));
    height=std::min((width*9/16)&~1,int(std::min(cfg[0].maxImageRectHeight,cfg[1].maxImageRectHeight)));
    if(!XRCHK(xrEnumerateSwapchainFormats(session,0,&n,nullptr)))return false;
    std::vector<int64_t> list(n);
    if(!XRCHK(xrEnumerateSwapchainFormats(session,n,&n,list.data())))return false;
    VkFormat fmt=VK_FORMAT_UNDEFINED, raw=VK_FORMAT_UNDEFINED;
    for(auto f:{VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM})
        if(std::find(list.begin(),list.end(),f)!=list.end()){
            fmt=f;raw=(f==VK_FORMAT_R8G8B8A8_SRGB||f==VK_FORMAT_R8G8B8A8_UNORM)?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_B8G8R8A8_UNORM; break;
        }
    if(!raw)return false;
    kz_log("K3VR: per eye %dx%d format %d, HMD recommends %ux%u",width,height,fmt,cfg[0].recommendedImageRectWidth,cfg[0].recommendedImageRectHeight);
    for(auto& e:eye){
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.format=fmt; ci.width=width;ci.height=height;ci.sampleCount=ci.faceCount=ci.arraySize=ci.mipCount=1;
        ci.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT|XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        if(!XRCHK(xrCreateSwapchain(session,&ci,&e.chain)))return false;
        if(!XRCHK(xrEnumerateSwapchainImages(e.chain,0,&n,nullptr)))return false;
        e.images.resize(n,{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
        if(!XRCHK(xrEnumerateSwapchainImages(e.chain,n,&n,(XrSwapchainImageBaseHeader*)e.images.data())))return false;
        // SDR source is already gamma encoded. Blit through UNORM, then
        // copy bits to the compatible sRGB format without double encoding.
        VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        i.imageType=VK_IMAGE_TYPE_2D;i.format=raw;i.extent={uint32_t(width),uint32_t(height),1};
        i.mipLevels=i.arrayLayers=1;i.samples=VK_SAMPLE_COUNT_1_BIT;
        i.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if(!gfx(vkCreateImage(vk.dev,&i,nullptr,&e.cache),"cache"))return false;
        VkMemoryRequirements m{};vkGetImageMemoryRequirements(vk.dev,e.cache,&m);
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=m.size;
        for(;a.memoryTypeIndex<vk.mem.memoryTypeCount;++a.memoryTypeIndex)
            if((m.memoryTypeBits&(1u<<a.memoryTypeIndex))&&(vk.mem.memoryTypes[a.memoryTypeIndex].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))break;
        if(a.memoryTypeIndex==vk.mem.memoryTypeCount||!gfx(vkAllocateMemory(vk.dev,&a,nullptr,&e.memory),"allocate")||
           !gfx(vkBindImageMemory(vk.dev,e.cache,e.memory,0),"bind"))return false;
    }
    VkCommandPoolCreateInfo c{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};c.queueFamilyIndex=vk.family;c.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if(!gfx(vkCreateCommandPool(vk.dev,&c,nullptr,&pool),"pool"))return false;
    VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    a.commandPool=pool;a.commandBufferCount=1;
    if(!gfx(vkAllocateCommandBuffers(vk.dev,&a,&commands),"commands"))return false;
    VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};f.flags=VK_FENCE_CREATE_SIGNALED_BIT;
    return gfx(vkCreateFence(vk.dev,&f,nullptr,&fence),"fence");
}
static void transition(VkCommandBuffer cb,VkImage i,VkImageLayout from,VkImageLayout to,
                       VkAccessFlags before,VkAccessFlags after){
    VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    m.srcAccessMask=before;m.dstAccessMask=after;m.oldLayout=from;m.newLayout=to;
    m.srcQueueFamilyIndex=m.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    m.image=i;m.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&m);
}
constexpr auto DST=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,SRC=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,COLOR=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
static bool copyScene(VkCommandBuffer cb,const Present& p){
    if(!ready||!p.src||!p.rect.extent.width||!p.rect.extent.height||p.hdr)return false;
    auto r=p.rect;
    if(p.read)transition(cb,p.src->i,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,SRC,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    for(int k=0;k<2;k++){
        auto image=eye[k].cache;
        transition(cb,image,VK_IMAGE_LAYOUT_UNDEFINED,DST,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit bl{};bl.srcSubresource=bl.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        int side=k^int(seatswap);
        int h=r.extent.height, w=r.extent.width, top=0, bottom=h;
        if(p.twin){
            top=int(lround(h*(side?750.:0.)/1472.));
            bottom=int(lround(h*(side?1470.:720.)/1472.));
        }
        int trim=p.twin?std::max(1,int(lround(w*2./640))):0;
        bl.srcOffsets[0]={r.offset.x+trim,r.offset.y+top,0};
        bl.srcOffsets[1]={r.offset.x+w-trim,r.offset.y+bottom,1};
        bl.dstOffsets[1]={width,height,1};
        vkCmdBlitImage(cb,p.src->i,SRC,image,DST,1,&bl,VK_FILTER_LINEAR);
        transition(cb,image,DST,SRC,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    }
    if(p.read)transition(cb,p.src->i,SRC,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT,VK_ACCESS_SHADER_READ_BIT);
    return true;
}
// Under queueMutex, immediately after the game's submission.
static void publish(const Present& p){
    auto& s=tracking;std::lock_guard g(s.guard);
    rendered=s.sampled;stereo=p.twin;
    bool mode=!cinema && p.twin && ms()-s.controlTime<240 && valid(ms());
    if(mode!=immersive||submitted==0||submitted%600==0)
        kz_log("K3VR: %s source %ux%u twin=%d head %.2f %.2f",mode?"projection":"screen",p.rect.extent.width,p.rect.extent.height,p.twin,s.yaw,s.pitch);
    worldActive.store(mode && ready,std::memory_order_relaxed);
    immersive=mode;++submitted;
}
static XrSwapchainSubImage sub(int i){
    XrSwapchainSubImage s{};s.swapchain=eye[i].chain;s.imageRect.extent={width,height};return s;
}
struct Picture{uint64_t id{};XrQuaternionf q{};bool world{},twin{};};
// A small immutable high-contrast aiming point in the XR images. The
// desktop mirror retains the original HUD. The buffer is never CPU-updated.
static VkBuffer dotBuffer{};
static VkDeviceMemory dotMemory{};
static int radius;
static bool makeDot(){
    radius=std::clamp(width/200,3,17);
    const int w=radius*2+1;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size=w*w*4;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if(vkCreateBuffer(vk.dev,&bi,nullptr,&dotBuffer)!=VK_SUCCESS)return false;
    VkMemoryRequirements r;vkGetBufferMemoryRequirements(vk.dev,dotBuffer,&r);
    VkPhysicalDeviceMemoryProperties p;vkGetPhysicalDeviceMemoryProperties(vk.phys,&p);
    unsigned k=0;constexpr uint32_t flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for(;k<p.memoryTypeCount;k++)if((r.memoryTypeBits&(1u<<k))&&(p.memoryTypes[k].propertyFlags&flags)==flags)break;
    if(k>=p.memoryTypeCount)return false;
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=r.size;a.memoryTypeIndex=k;
    if(vkAllocateMemory(vk.dev,&a,nullptr,&dotMemory)!=VK_SUCCESS||vkBindBufferMemory(vk.dev,dotBuffer,dotMemory,0)!=VK_SUCCESS)return false;
    void* ptr=nullptr;if(vkMapMemory(vk.dev,dotMemory,0,VK_WHOLE_SIZE,0,&ptr)!=VK_SUCCESS)return false;
    uint32_t* pixels=(uint32_t*)ptr;
    for(int y=-radius;y<=radius;y++)for(int x=-radius;x<=radius;x++){
        float d=float(x*x+y*y)/(radius*radius);
        *pixels++=d<.07f?0xffffffffu:d<.65f?0xff54ff54u:0xff101010u;
    }
    vkUnmapMemory(vk.dev,dotMemory);return true;
}
static bool dotReady=false;
static void drawDot(VkImage image,int x,int y){
    if(x<radius||x>=width-radius||y<radius||y>=height-radius)return;
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask=b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(commands,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&b,0,nullptr,0,nullptr);
    VkBufferImageCopy c{};c.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    c.imageOffset={x-radius,y-radius,0};c.imageExtent={unsigned(radius*2+1),unsigned(radius*2+1),1};
    vkCmdCopyBufferToImage(commands,dotBuffer,image,DST,1,&c);
}
static bool transfer(Picture& frame){
    int dotX=-1,dotY=-1;
    if(dotReady){
        auto& s=tracking;std::lock_guard g(s.guard);
        if(s.sampleHand && s.hand && ms()-s.markTime<240 && ms()-s.controlTime<230 && !cinema && fabsf(s.mx)<1 && fabsf(s.my)<1){
            dotX=int((1.f+s.mx)*width*.5f);dotY=int((1.f+s.my)*height*.5f);
        }
    }
    if(!gfx(vkWaitForFences(vk.dev,1,&fence,VK_TRUE,2000000000ull),"XR previous frame"))return false;
    for(auto& e:eye){
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        { std::lock_guard lock(*queueMutex);if(!XRCHK(xrAcquireSwapchainImage(e.chain,&ai,&e.slot)))return false; }
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wi.timeout=XR_INFINITE_DURATION;
        if(!XRCHK(xrWaitSwapchainImage(e.chain,&wi)))return false;
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if(!gfx(vkBeginCommandBuffer(commands,&bi),"begin"))return false;
    for(auto& e:eye){
        auto i=e.images[e.slot].image;
        transition(commands,i,VK_IMAGE_LAYOUT_UNDEFINED,DST,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageCopy c{};c.srcSubresource=c.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; c.extent={uint32_t(width),uint32_t(height),1};
        vkCmdCopyImage(commands,e.cache,SRC,i,DST,1,&c);
        if(dotX>=0)drawDot(i,dotX,dotY);
        transition(commands,i,DST,COLOR,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
    }
    if(!gfx(vkEndCommandBuffer(commands),"end"))return false;
    std::lock_guard g(*queueMutex);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&commands;
    if(!gfx(vkResetFences(vk.dev,1,&fence),"reset")||!gfx(vkQueueSubmit(vk.queue,1,&si,fence),"submit"))return false;
    frame={submitted,rendered,immersive,stereo};
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    for(auto& e:eye)if(!XRCHK(xrReleaseSwapchainImage(e.chain,&ri)))return false;
    return true;
}
static bool events(){
    XrEventDataBuffer buf{XR_TYPE_EVENT_DATA_BUFFER};
    while(xrPollEvent(xr,&buf)==XR_SUCCESS){
        if(buf.type==XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)return false;
        if(buf.type==XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)center();
        if(buf.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED){
            state=((XrEventDataSessionStateChanged*)&buf)->state;
            kz_log("K3VR: session state %d",state);
            if(state==XR_SESSION_STATE_READY&&!running) {
                XrSessionBeginInfo b{XR_TYPE_SESSION_BEGIN_INFO};b.primaryViewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if(!XRCHK(xrBeginSession(session,&b)))return false;
                running=true; center();
            }else if(state==XR_SESSION_STATE_STOPPING){
                if(running)XRCHK(xrEndSession(session));
                running=false;
            }else if(state==XR_SESSION_STATE_EXITING||state==XR_SESSION_STATE_LOSS_PENDING)return false;
            if(state!=XR_SESSION_STATE_FOCUSED){std::lock_guard g(tracking.guard);tracking.valid=false;tracking.inputTime=tracking.controlTime=0;}
        }
        buf={XR_TYPE_EVENT_DATA_BUFFER};
    }
    return true;
}
#include "view_fit.inl"
static void run(){
    uint64_t report=ms(), start=0, shown=0, unique=0, last=0; Picture picture{};
    while(!quitXR&&events()){
        if(!running){Sleep(10);continue;}
        XrFrameWaitInfo w{XR_TYPE_FRAME_WAIT_INFO};XrFrameState fs{XR_TYPE_FRAME_STATE};
        if(!XRCHK(xrWaitFrame(session,&w,&fs)))break;
        XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
        {std::lock_guard lock(*queueMutex);if(!XRCHK(xrBeginFrame(session,&bi)))break;}
        if(state==XR_SESSION_STATE_FOCUSED)controls(fs.predictedDisplayTime);
        static bool held; bool key=(GetAsyncKeyState(VK_F7)&0x8000)!=0;
        if(key&&!held)center();held=key;
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerProjectionView pv[2]{};
        XrCompositionLayerQuad quad[2]{};
        const XrCompositionLayerBaseHeader* layers[2]{};
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        end.displayTime=fs.predictedDisplayTime;end.layers=layers;
        XrView v[2]={{XR_TYPE_VIEW},{XR_TYPE_VIEW}};
        XrViewLocateInfo loc{XR_TYPE_VIEW_LOCATE_INFO};loc.space=local;loc.displayTime=end.displayTime;loc.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        XrViewState vs{XR_TYPE_VIEW_STATE};uint32_t count=0;
        bool validViews=XR_SUCCEEDED(xrLocateViews(session,&loc,&vs,2,&count,v))&&count==2&&(vs.viewStateFlags&XR_VIEW_STATE_ORIENTATION_VALID_BIT);
        XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
        bool tracked=XR_SUCCEEDED(xrLocateSpace(view,local,end.displayTime,&head))&&(head.locationFlags&XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
        if(validViews)sampleOptics(v,vs.viewStateFlags);
        if(tracked)updatePose(head.pose.orientation,state==XR_SESSION_STATE_FOCUSED);
        uint64_t gameId;{std::lock_guard g(*queueMutex);gameId=submitted;}
        bool good=true;
        if(fs.shouldRender && validViews && gameId){
            if(gameId!=picture.id||!picture.id)good=transfer(picture);
            if(good&&picture.id){
                if(last!=picture.id){unique++;last=picture.id;}
                ++shown;
                if(picture.world&&tracked){
                    layer.space=local;layer.viewCount=2;layer.views=pv;
                    float half=fov/(2*DEG),vertical=atanf(tanf(half)*9/16);
                    for(int i=0;i<2;i++){
                        pv[i].type=XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                        pv[i].pose=v[i].pose;pv[i].pose.orientation=picture.q;
                        pv[i].fov={-half,half,vertical,-vertical};pv[i].subImage=sub(i);
                        fitView(i,v[i].fov,pv[i]);
                    }
                    layers[0]=(XrCompositionLayerBaseHeader*)&layer;end.layerCount=1;
                }else{
                    for(int i=0;i<2;i++){
                        auto& q=quad[i];q.type=XR_TYPE_COMPOSITION_LAYER_QUAD;q.space=view;
                        q.eyeVisibility=i?XR_EYE_VISIBILITY_RIGHT:XR_EYE_VISIBILITY_LEFT;
                        q.pose.orientation.w=1;q.pose.position.z=-2.0f;
                        q.size={2.8f,1.575f};q.subImage=sub(i);
                        layers[i]=(XrCompositionLayerBaseHeader*)&q;
                    }
                    end.layerCount=2;
                }
            }
        }
        {std::lock_guard lock(*queueMutex);if(!XRCHK(xrEndFrame(session,&end)))break;}
        if(!good)break;
        if(ms()-report>=3000){
            double s=1000./(ms()-report);
            std::lock_guard g(tracking.guard);
            kz_log("K3VR: game %.1f/s unique %.1f/s XR %.1f/s, %s stereo=%d pose=%.1f,%.1f focused=%d",
                (gameId-start)*s,unique*s,shown*s,picture.world?"projection":"screen",picture.twin,tracking.yaw,tracking.pitch,state==XR_SESSION_STATE_FOCUSED);
            report=ms();start=gameId;unique=shown=0;
        }
    }
    worldActive.store(false);
    ready=false;kz_log("K3VR: frame loop ended");
}
static bool start(std::mutex& m){
    if(!enabled)return false;
    queueMutex=&m; fov=float(std::clamp(opt("K3VR_FOV",110),80,135));seatswap=opt("K3VR_SWAP",0)!=0;cinema=opt("K3VR_CINEMA",0)!=0;
    XrGraphicsBindingVulkanKHR bind{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    bind.instance=vk.inst;bind.physicalDevice=vk.phys;bind.device=vk.dev;bind.queueFamilyIndex=vk.family;
    XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO};ci.systemId=systemId;ci.next=&bind;
    if(!XRCHK(xrCreateSession(xr,&ci,&session)))return false;
    XrReferenceSpaceCreateInfo sc{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};sc.poseInReferenceSpace.orientation.w=1;
    sc.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;
    if(!XRCHK(xrCreateReferenceSpace(session,&sc,&local)))return false;
    sc.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_VIEW;
    if(!XRCHK(xrCreateReferenceSpace(session,&sc,&view)))return false;
    aimMode=std::clamp(opt("KZ_VR_AIM",0),0,2);
    kz_log("VR: requested aim=%s",aimMode==1?"right":aimMode==2?"left":"head");
    hasActions=setupActions();
    if(!surfaces())return false;
    if(aimMode){dotReady=makeDot();if(!dotReady)kz_log("VR: aim point unavailable");}
    ready=true;worker=std::thread(run);return true;
}
static void stop(){
    if(!xr)return;
    quitXR=true;ready=false;worldActive.store(false);
    if(worker.joinable())worker.join();
    if(session){
        if(running){xrRequestExitSession(session);for(int i=0;i<25&&running;++i){if(!events())break;Sleep(5);}}
        vkDeviceWaitIdle(vk.dev);
        if(fence)vkDestroyFence(vk.dev,fence,nullptr);
        if(pool)vkDestroyCommandPool(vk.dev,pool,nullptr);
        for(auto& e:eye){
            if(e.cache)vkDestroyImage(vk.dev,e.cache,nullptr);
            if(e.memory)vkFreeMemory(vk.dev,e.memory,nullptr);
            if(e.chain)xrDestroySwapchain(e.chain);
        }
        if(dotBuffer)vkDestroyBuffer(vk.dev,dotBuffer,nullptr);
        if(dotMemory)vkFreeMemory(vk.dev,dotMemory,nullptr);
        if(handSpace)xrDestroySpace(handSpace);
        if(view)xrDestroySpace(view);
        if(local)xrDestroySpace(local);
        xrDestroySession(session);
    }
    if(actions)xrDestroyActionSet(actions);
    xrDestroyInstance(xr);xr=XR_NULL_HANDLE;
}
#undef XRCHK
} // namespace k3vr
#endif
