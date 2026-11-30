// Inline image captions use the same target, projection and draw order as the source sprite.
struct CgCaption{mh::Box anchor,slot;int px;const wchar_t* text;};
struct CgAsset{
    const char* name;
    mh::Box japanese;
    int locale;
    bool requiresJapanese,light;
    const CgCaption* captions;
    size_t count;
};
struct CgSample{uint16_t x,y;uint32_t argb;};
struct CgProfile{
    unsigned asset,width,height;
    mh::Box image;
    const CgSample* samples;
    unsigned count;
};
#include "../build/cg_captions.inc"

constexpr GUID cgTag{0xef6c7744,0x259e,0x4032,{0xbd,0x4e,0x51,0x00,0x46,0x2d,0x2f,0x08}};
constexpr GUID cgWriteTag{0x00761cb6,0x8afd,0x4d21,{0xa1,0x52,0x1f,0x5e,0x14,0x66,0x76,0x83}};
struct CgTag{int profile=-1;UINT width=0,height=0;};
struct CgWrite{D3DSURFACE_DESC desc;D3DLOCKED_RECT lock;};
std::map<const CgCaption*,StudyTexture> cgTextures;
using CgLockFn=HRESULT(WINAPI*)(IDirect3DTexture9*,UINT,D3DLOCKED_RECT*,const RECT*,DWORD);
using CgUnlockFn=HRESULT(WINAPI*)(IDirect3DTexture9*,UINT);
using CgCreateFn=HRESULT(WINAPI*)(IDirect3DDevice9*,UINT,UINT,UINT,DWORD,D3DFORMAT,D3DPOOL,IDirect3DTexture9**,HANDLE*);
std::map<void*,CgLockFn> cgLocks;
std::map<void*,CgUnlockFn> cgUnlocks;
CgCreateFn originalCgCreate{};

mh::Box clipCg(mh::Box a,mh::Box b){
    return {std::max(a.l,b.l),std::max(a.t,b.t),std::min(a.r,b.r),std::min(a.b,b.b)};
}
bool sameCgBox(mh::Box a,mh::Box b){return a.l==b.l&&a.t==b.t&&a.r==b.r&&a.b==b.b;}

bool cgDimension(UINT actual,UINT source){
    if(actual==source)return true;
    UINT padded=1;
    while(padded<source)padded<<=1;
    return actual==padded;
}
bool matchesCgSize(const CgProfile& p,const D3DSURFACE_DESC& desc){
    return cgDimension(desc.Width,p.width)&&cgDimension(desc.Height,p.height);
}
bool cgCandidate(const D3DSURFACE_DESC& desc){
    return (desc.Format==D3DFMT_A8R8G8B8||desc.Format==D3DFMT_X8R8G8B8)&&
           std::any_of(std::begin(cgProfiles),std::end(cgProfiles),[&](const auto& p){return matchesCgSize(p,desc);});
}
bool cgSampleMatches(uint32_t actual,uint32_t expected,bool opaque){
    if(!expected){
        if(!opaque)return actual>>24<=40;
        return (actual&0xffffffu)<=0x181818u;
    }
    if(!opaque&&actual>>24<170)return false;
    for(auto shift:{0,8,16})
        if(std::abs(int((actual>>shift)&255)-int((expected>>shift)&255))>34)return false;
    return true;
}
bool sameCgPlacement(const CgProfile& a,const CgProfile& b){
    if(a.width!=b.width||a.height!=b.height||a.image.l!=b.image.l||a.image.t!=b.image.t)return false;
    // A one-pixel gutter on either edge can produce the same uploaded tile as the cropped band.
    if(a.asset==b.asset&&std::abs(a.image.r-b.image.r)<=2&&std::abs(a.image.b-b.image.b)<=2)return true;
    if(!sameCgBox(a.image,b.image))return false;
    const auto& left=cgAssets[a.asset];
    const auto& right=cgAssets[b.asset];
    if(left.locale!=right.locale||left.requiresJapanese!=right.requiresJapanese||left.light!=right.light||
       left.count!=right.count||!sameCgBox(left.japanese,right.japanese))return false;
    for(size_t i=0;i<left.count;i++){
        const auto& x=left.captions[i];const auto& y=right.captions[i];
        if(x.px!=y.px||wcscmp(x.text,y.text)||!sameCgBox(x.anchor,y.anchor)||!sameCgBox(x.slot,y.slot))return false;
    }
    return true;
}
int identifyCgPixels(const D3DSURFACE_DESC& desc,const D3DLOCKED_RECT& lock){
    if(!lock.pBits||lock.Pitch<int(desc.Width)*4)return -1;
    int best=-1;
    std::pair<int,int> score{100,0};
    bool ambiguous=false;
    for(size_t i=0;i<std::size(cgProfiles);i++){
        const auto& p=cgProfiles[i];
        if(!matchesCgSize(p,desc))continue;
        int differences=0,colorDistance=0;
        for(unsigned j=0;j<p.count;j++){
            const auto& s=p.samples[j];
            const auto* pos=static_cast<const uint8_t*>(lock.pBits)+size_t(s.y)*lock.Pitch+size_t(s.x)*4;
            uint32_t pixel;
            memcpy(&pixel,pos,sizeof(pixel));
            if(!cgSampleMatches(pixel,s.argb,desc.Format==D3DFMT_X8R8G8B8)&&++differences>2)break;
            if(s.argb)for(auto shift:{0,8,16})
                colorDistance+=std::abs(int((pixel>>shift)&255)-int((s.argb>>shift)&255));
        }
        if(differences>2)continue;
        // Different layouts can fall within the same tolerance. Prefer the closer RGB signature.
        const std::pair<int,int> cost{differences*2+(p.width!=desc.Width||p.height!=desc.Height),colorDistance};
        if(cost<score){score=cost;best=int(i);ambiguous=false;}
        else if(cost==score&&!sameCgPlacement(p,cgProfiles[best]))ambiguous=true;
    }
    return ambiguous?-1:best;
}
HRESULT WINAPI onCgLock(IDirect3DTexture9* texture,UINT level,D3DLOCKED_RECT* out,const RECT* rect,DWORD flags){
    CgLockFn original{};
    {
        std::lock_guard<std::recursive_mutex> guard(stateMutex);
        auto found=cgLocks.find((*(void***)texture)[19]);
        if(found==cgLocks.end())return D3DERR_INVALIDCALL;
        original=found->second;
    }
    HRESULT status=original(texture,level,out,rect,flags);
    if(FAILED(status)||level||!out||!out->pBits||(flags&D3DLOCK_READONLY)||!ready)return status;
    texture->FreePrivateData(cgTag);
    D3DSURFACE_DESC desc{};
    if(SUCCEEDED(texture->GetLevelDesc(level,&desc))&&cgCandidate(desc)&&
       (!rect||(rect->left==0&&rect->top==0&&rect->right==LONG(desc.Width)&&rect->bottom==LONG(desc.Height)))){
        CgWrite write{desc,*out};
        texture->SetPrivateData(cgWriteTag,&write,sizeof(write),0);
    }
    return status;
}
HRESULT WINAPI onCgUnlock(IDirect3DTexture9* texture,UINT level){
    CgUnlockFn original{};
    {
        std::lock_guard<std::recursive_mutex> guard(stateMutex);
        auto found=cgUnlocks.find((*(void***)texture)[20]);
        if(found==cgUnlocks.end())return D3DERR_INVALIDCALL;
        original=found->second;
    }
    CgTag tag;
    CgWrite write{};
    DWORD size=sizeof(write);
    bool captured=!level&&SUCCEEDED(texture->GetPrivateData(cgWriteTag,&write,&size))&&size==sizeof(write);
    if(captured){
        tag={identifyCgPixels(write.desc,write.lock),write.desc.Width,write.desc.Height};
        texture->FreePrivateData(cgWriteTag);
    }
    HRESULT status=original(texture,level);
    if(captured&&SUCCEEDED(status))texture->SetPrivateData(cgTag,&tag,sizeof(tag),0);
    return status;
}
HRESULT WINAPI onCgCreate(IDirect3DDevice9* d,UINT w,UINT h,UINT levels,DWORD usage,D3DFORMAT format,
                          D3DPOOL pool,IDirect3DTexture9** out,HANDLE* shared){
    HRESULT status=originalCgCreate(d,w,h,levels,usage,format,pool,out,shared);
    if(FAILED(status)||!out||!*out||!ready||insideOverlay||(usage&D3DUSAGE_RENDERTARGET))return status;
    D3DSURFACE_DESC desc{};
    if(FAILED((*out)->GetLevelDesc(0,&desc))||!cgCandidate(desc))return status;
    std::lock_guard<std::recursive_mutex> guard(stateMutex);
    auto table=*(void***)*out;
    if(!cgUnlocks.count(table[20])){
        CgUnlockFn original{};
        if(MH_CreateHook(table[20],(void*)onCgUnlock,(void**)&original)==MH_OK){
            cgUnlocks.emplace(table[20],original);
            if(MH_EnableHook(table[20])!=MH_OK){cgUnlocks.erase(table[20]);MH_RemoveHook(table[20]);}
        }
    }
    if(cgUnlocks.count(table[20])&&!cgLocks.count(table[19])){
        CgLockFn original{};
        if(MH_CreateHook(table[19],(void*)onCgLock,(void**)&original)==MH_OK){
            cgLocks.emplace(table[19],original);
            if(MH_EnableHook(table[19])!=MH_OK){cgLocks.erase(table[19]);MH_RemoveHook(table[19]);}
        }
    }
    return status;
}
bool installCgTextureTracking(IDirect3DDevice9* d){
    auto code=(*(void***)d)[23];
    if(MH_CreateHook(code,(void*)onCgCreate,(void**)&originalCgCreate)!=MH_OK)return false;
    if(MH_EnableHook(code)==MH_OK)return true;
    MH_RemoveHook(code);originalCgCreate=nullptr;
    return false;
}
CgTag readCgTag(IDirect3DTexture9* texture,bool reread=false){
    CgTag tag;
    DWORD size=sizeof(tag);
    if(!reread&&SUCCEEDED(texture->GetPrivateData(cgTag,&tag,&size))&&size==sizeof(tag))return tag;
    tag={};
    D3DSURFACE_DESC desc{};
    if(SUCCEEDED(texture->GetLevelDesc(0,&desc))&&cgCandidate(desc)){
        D3DLOCKED_RECT lock{};
        if(SUCCEEDED(texture->LockRect(0,&lock,nullptr,D3DLOCK_READONLY))){
            tag={identifyCgPixels(desc,lock),desc.Width,desc.Height};
            texture->UnlockRect(0);
        }
    }
    texture->SetPrivateData(cgTag,&tag,sizeof(tag),0);
    if(tag.profile>=0&&logFile){
        const auto& p=cgProfiles[tag.profile];
        char msg[180];
        snprintf(msg,sizeof(msg),"CG draw source %s %ux%u at %d,%d",cgAssets[p.asset].name,tag.width,tag.height,p.image.l,p.image.t);
        log(msg);
    }
    return tag;
}
void copyCgTag(IDirect3DBaseTexture9* source,IDirect3DBaseTexture9* destination){
    if(!ready||insideOverlay||!source||source->GetType()!=D3DRTYPE_TEXTURE)return;
    auto tag=readCgTag(static_cast<IDirect3DTexture9*>(source),true);
    D3DSURFACE_DESC target{};
    if(FAILED(static_cast<IDirect3DTexture9*>(destination)->GetLevelDesc(0,&target))||
       tag.width!=target.Width||tag.height!=target.Height)tag={};
    destination->SetPrivateData(cgTag,&tag,sizeof(tag),0);
}
CgDraw captureCg(IDirect3DDevice9* d,const void* data,UINT stride,UINT count){
    if(!ready||insideOverlay||(count!=4&&count!=6))return {};
    StudyFpScope fp;
    std::lock_guard<std::recursive_mutex> guard(stateMutex);
    IDirect3DBaseTexture9* texture{};
    if(FAILED(d->GetTexture(0,&texture))||!texture)return {};
    CgTag hit=texture->GetType()==D3DRTYPE_TEXTURE?readCgTag(static_cast<IDirect3DTexture9*>(texture)):CgTag{};
    texture->Release();
    if(hit.profile<0||size_t(hit.profile)>=std::size(cgProfiles))return {};
    if(!(activeSamplers(d)&1u))return {};
    DWORD textureTransform=0;
    if(SUCCEEDED(d->GetTextureStageState(0,D3DTSS_TEXTURETRANSFORMFLAGS,&textureTransform))&&
       textureTransform!=D3DTTFF_DISABLE)return {};
    const auto& profile=cgProfiles[hit.profile];
    const auto& asset=cgAssets[profile.asset];
    if(asset.locale){
        japaneseArtwork=asset.locale>0;
        return {};
    }
    const auto jp=asset.japanese;
    const bool atlas=profile.image.b>jp.b+4;
    if((asset.requiresJapanese||!atlas)&&!japaneseArtwork.load())return {};
    DrawGeometry geo;
    if(!readDrawGeometry(d,data,stride,count,0,true,geo))return {};
    auto m=uvProjection(geo);
    if(!m.valid)return {};
    const auto area=profile.image;
    const float pixelsX=float(area.r-area.l)*hit.width/profile.width,pixelsY=float(area.b-area.t)*hit.height/profile.height;
    float minx=1e6f,miny=1e6f,maxx=-1e6f,maxy=-1e6f;
    for(UINT i=0;i<geo.count;i++){
        const auto p=geo.points[i];
        if(fabsf(m.a*p.u+m.b*p.v+m.c-p.x)>2.5f||fabsf(m.d*p.u+m.e*p.v+m.f-p.y)>2.5f)return {};
        const float x=area.l+p.u*pixelsX,y=area.t+p.v*pixelsY;
        if(!std::isfinite(x)||!std::isfinite(y)||x< -16||y< -16||x>16384||y>16384)return {};
        minx=std::min(minx,x);maxx=std::max(maxx,x);
        miny=std::min(miny,y);maxy=std::max(maxy,y);
    }
    // A four-language atlas qualifies only when the draw actually selects its Japanese band.
    if(atlas&&(miny<jp.t-4||maxy>jp.b+6))return {};
    auto visible=clipCg(clipCg({int(floorf(minx)),int(floorf(miny)),int(ceilf(maxx)),int(ceilf(maxy))},area),jp);
    if(visible.r<=visible.l||visible.b<=visible.t)return {};
    DWORD blend=0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE,&blend);
    int alpha=blend?fixedAlpha(d,geo.alphaMin,geo.alphaMax,0):255;
    if(alpha<0)alpha=int(geo.alphaMax);
    if(!alpha)return {};
    m.a/=pixelsX;m.b/=pixelsY;m.d/=pixelsX;m.e/=pixelsY;
    m.c-=m.a*area.l+m.b*area.t;m.f-=m.d*area.l+m.e*area.t;
    return {&profile,m,visible,UINT(alpha)};
}

void clearCgTextures(){
    for(auto& [_,item]:cgTextures)if(item.texture)item.texture->Release();
    cgTextures.clear();
}
void drawCgRegion(IDirect3DDevice9* d,const CgDraw& draw,const StudyTexture& ink,mh::Box image,mh::Box clip){
    const auto& t=draw.transform;
    DVertex quad[4];
    size_t i=0;
    const auto color=D3DCOLOR_ARGB(draw.alpha,255,255,255);
    for(int y:{clip.t,clip.b})for(int x:{clip.l,clip.r}){
        quad[i++]={t.a*x+t.b*y+t.c,t.d*x+t.e*y+t.f,0.f,1.f,color,
                   float(x-image.l)/ink.w,float(y-image.t)/ink.h};
    }
    d->SetTexture(0,ink.texture);
    originalDrawUP(d,D3DPT_TRIANGLESTRIP,2,quad,sizeof(DVertex));
}
HRESULT finishCgDraw(IDirect3DDevice9* d,HRESULT result,const CgDraw& draw){
    if(FAILED(result)||!draw.profile)return result;
    const auto& profile=*draw.profile;
    const auto& asset=cgAssets[profile.asset];
    const auto area=profile.image;
    // Only a stitched upload loses one outer pixel. Tile and draw boundaries can cut real text.
    const bool inset=area.l==1&&area.t==1&&area.r==asset.japanese.r-1&&area.b>=asset.japanese.b-1;
    const bool tile=profile.width==512&&profile.height==256&&area.r-area.l==512&&area.b-area.t==256;
    StudyFpScope fp;
    std::lock_guard<std::recursive_mutex> guard(stateMutex);
    struct DrawItem{StudyTexture ink;mh::Box image,clip;};
    std::vector<DrawItem> items;
    for(size_t i=0;i<asset.count;i++){
        const auto& caption=asset.captions[i];
        const auto anchor=inset?clipCg(caption.anchor,area):caption.anchor;
        // A fully visible Japanese anchor shows its whole adjacent caption.
        const bool fullAnchor=anchor.l<anchor.r&&anchor.t<anchor.b&&sameCgBox(clipCg(anchor,draw.visible),anchor);
        if(!fullAnchor&&!intersects(caption.slot,draw.visible))continue;
        if(tile){
            // A source tile containing the whole Japanese text owns its label across adjacent tiles.
            auto owner=std::find_if(std::begin(cgProfiles),std::end(cgProfiles),[&](const auto& other){
                const auto box=other.image;
                return other.asset==profile.asset&&other.width==profile.width&&other.height==profile.height&&
                       box.r-box.l==512&&box.b-box.t==256&&sameCgBox(clipCg(anchor,box),anchor);
            });
            if(owner!=std::end(cgProfiles)&&!sameCgBox(owner->image,area))continue;
        }
        auto found=cgTextures.find(&caption);
        if(found==cgTextures.end()){
            auto r=mh::makeCgCaption(caption.text,caption.px,caption.slot.r-caption.slot.l,caption.slot.b-caption.slot.t,asset.light);
            found=cgTextures.emplace(&caption,uploadStudyImage(d,r)).first;
        }
        const auto& ink=found->second;
        if(!ink.texture)continue;
        mh::Box image{caption.slot.l,caption.slot.t,caption.slot.l+ink.w,caption.slot.t+ink.h};
        auto clip=fullAnchor?image:clipCg(image,draw.visible);
        if(clip.r>clip.l&&clip.b>clip.t)items.push_back({ink,image,clip});
    }
    if(items.empty())return result;
    IDirect3DStateBlock9* state{};
    if(FAILED(d->CreateStateBlock(D3DSBT_ALL,&state))||!state)return result;
    if(SUCCEEDED(state->Capture())){
        insideOverlay=true;
        setReadingRenderState(d,true);
        d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE,TRUE);
        d->SetRenderState(D3DRS_SRCBLENDALPHA,D3DBLEND_ONE);
        d->SetRenderState(D3DRS_DESTBLENDALPHA,D3DBLEND_INVSRCALPHA);
        d->SetRenderState(D3DRS_BLENDOPALPHA,D3DBLENDOP_ADD);
        for(const auto& item:items)drawCgRegion(d,draw,item.ink,item.image,item.clip);
        state->Apply();
        insideOverlay=false;
    }
    state->Release();
    return result;
}
