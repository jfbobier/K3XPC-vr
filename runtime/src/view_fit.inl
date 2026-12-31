// Physical IPD is the Euclidean distance between the two OpenXR views.
static void sampleOptics(const XrView* eyes, XrViewStateFlags flags) {
    static const int manual = opt("K3VR_IPD",0);
    static const bool automatic = opt("K3VR_AUTO_IPD",0) == 1;
    static const bool fit = opt("KZ_VR_LENS",0) == 1;
    if (manual >= 40 && manual <= 80) {
        spacingMM.store(float(manual), std::memory_order_relaxed);
    } else if (automatic && (flags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
        const auto &a = eyes[0].pose.position, &b = eyes[1].pose.position;
        const float dx = a.x-b.x, dy = a.y-b.y, dz = a.z-b.z;
        const float mm = 1000.f * std::sqrt(dx*dx + dy*dy + dz*dz);
        if (mm >= 40.f && mm <= 80.f && std::fabs(mm-spacingMM.load()) >= .1f) {
            kz_log("K3VR: OpenXR eye spacing %.2f mm",mm);
            spacingMM.store(mm,std::memory_order_relaxed);
        }
    }
    if (!fit) return;
    // Use the intersection of both eyes' angular coverage for the HUD.
    // Render the world at its original scale, including the aim marker.
    const float x = tanf(fov/(2*DEG)), y = x * 9.f/16.f;
    float safe = 1.f;
    for (int i=0; i<2; ++i) {
        const auto& v = eyes[i].fov;
        const float l = -tanf(v.angleLeft), r = tanf(v.angleRight);
        const float u = tanf(v.angleUp), d = -tanf(v.angleDown);
        if (!(l>.1f && r>.1f && u>.1f && d>.1f && l<=10 && r<=10 && u<=10 && d<=10)) {
            hudFactor.store(1.f);
            return;
        }
        safe = std::min({safe, l/x, r/x, u/y, d/y});
    }
    if (safe < .40f) safe = 1.f;
    if (std::fabs(safe-hudFactor.load()) > .005f) {
        kz_log("K3VR: common HUD scale %.3f",safe);
        hudFactor.store(safe,std::memory_order_relaxed);
    }
}

static void fitView(int eyeId,const XrFovf& lens,XrCompositionLayerProjectionView& dst){
    static const bool use=opt("KZ_VR_LENS",0)!=0;
    if(!use || hudFactor.load() >= 1.f)return;
    float x=tanf(dst.fov.angleRight),y=tanf(dst.fov.angleUp);
    if(!(x>0 && y>0))return;
    float l=tanf(lens.angleLeft),r=tanf(lens.angleRight);
    float u=tanf(lens.angleUp),d=tanf(lens.angleDown);
    if(!(l<-.1f && r>.1f && d<-.1f && u>.1f && l>=-10 && d>=-10 && r<=10 && u<=10))return;
    auto& rect=dst.subImage.imageRect;
    const int w=rect.extent.width,h=rect.extent.height;
    // Keep a 5% tangent-space margin for compositor reprojection.
    int left=std::clamp(int(floorf((1.f+l*1.05f/x)*w*.5f)),0,w-1);
    int right=std::clamp(int(ceilf((1.f+r*1.05f/x)*w*.5f)),left+1,w);
    int top=std::clamp(int(floorf((1.f-u*1.05f/y)*h*.5f)),0,h-1);
    int bottom=std::clamp(int(ceilf((1.f-d*1.05f/y)*h*.5f)),top+1,h);
    rect.offset={left,top};rect.extent={right-left,bottom-top};
    dst.fov={atanf(x*(2.f*left/w-1)),atanf(x*(2.f*right/w-1)),
             atanf(y*(1-2.f*top/h)),atanf(y*(1-2.f*bottom/h))};
    static bool logged[2]{};
    if(!logged[eyeId]){
        logged[eyeId]=true;
        kz_log("XR optics: eye %d rect %d,%d %dx%d of %dx%d angles %.2f %.2f %.2f %.2f",
            eyeId,left,top,right-left,bottom-top,w,h,dst.fov.angleLeft*DEG,
            dst.fov.angleRight*DEG,dst.fov.angleUp*DEG,dst.fov.angleDown*DEG);
    }
}
