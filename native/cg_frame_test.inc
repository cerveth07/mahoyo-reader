// Optional real-art fixtures stay local. The ordinary build checks every authored text box.
bool cgCaptionDataRegression(){
    if(!mh::loadReaderFont(L"package/mahoyo-learning/local/NotoSerifSC-Medium.ttf"))return false;
    unsigned written=0;
    for(const auto& asset:cgAssets)for(size_t i=0;i<asset.count;i++){
        const auto& c=asset.captions[i];
        auto image=mh::makeCgCaption(c.text,c.px,c.slot.r-c.slot.l,c.slot.b-c.slot.t,asset.light);
        if(image.w<=0||image.h<=0||image.w>c.slot.r-c.slot.l||image.h>c.slot.b-c.slot.t||
           std::none_of(image.pixels.begin(),image.pixels.end(),[](uint32_t p){return p>>24;})){
            fprintf(stderr,"CG caption %zu does not fit %s\n",i,asset.name);
            return false;
        }
        written++;
    }
    printf("All %u CG text regions fit with the bundled reading font.\n",written);
    return written>0;
}

struct CgFixture{
    unsigned w=0,h=0,band=0;
    std::vector<uint32_t> pixels;
};
CgFixture readCgFixture(const std::filesystem::path& file){
    std::ifstream input(file,std::ios::binary);
    CgFixture art;
    uint32_t header[3]{};
    if(!input.read(reinterpret_cast<char*>(header),sizeof(header)))return {};
    art.w=header[0];art.h=header[1];art.band=header[2];
    if(!art.w||!art.h||art.w>8192||art.h>8192||art.band>art.h)return {};
    art.pixels.resize(size_t(art.w)*art.h);
    if(!input.read(reinterpret_cast<char*>(art.pixels.data()),art.pixels.size()*4))return {};
    return art;
}
bool uploadCgFixture(IDirect3DDevice9* d,const CgFixture& art,D3DPOOL pool,IDirect3DTexture9** out,
                     UINT width=0,UINT height=0){
    width=std::max(width,art.w);
    height=std::max(height,art.h);
    if(art.pixels.empty()||FAILED(d->CreateTexture(width,height,1,0,D3DFMT_A8R8G8B8,pool,out,nullptr)))return false;
    D3DLOCKED_RECT lock{};
    if(FAILED((*out)->LockRect(0,&lock,nullptr,0)))return false;
    if(width!=art.w||height!=art.h)memset(lock.pBits,0,size_t(lock.Pitch)*height);
    for(unsigned y=0;y<art.h;y++)memcpy(static_cast<uint8_t*>(lock.pBits)+y*lock.Pitch,art.pixels.data()+y*art.w,art.w*4);
    return SUCCEEDED((*out)->UnlockRect(0));
}
void saveCgFrame(const std::filesystem::path& path,const std::vector<uint32_t>& pixels,int w,int h){
    BITMAPFILEHEADER file{};file.bfType=0x4d42;
    file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);file.bfSize=file.bfOffBits+w*h*4;
    BITMAPINFOHEADER header{};header.biSize=sizeof(header);header.biWidth=w;header.biHeight=-h;
    header.biPlanes=1;header.biBitCount=32;header.biCompression=BI_RGB;
    std::ofstream output(path,std::ios::binary);
    output.write(reinterpret_cast<const char*>(&file),sizeof(file));
    output.write(reinterpret_cast<const char*>(&header),sizeof(header));
    output.write(reinterpret_cast<const char*>(pixels.data()),pixels.size()*4);
}

bool cgFrameRegression(const std::filesystem::path& folder){
    if(!cgCaptionDataRegression())return false;
    constexpr int w=960,h=540;
    HWND window=CreateWindowExW(0,L"STATIC",L"CG annotation regression",WS_POPUP,0,0,w,h,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    using CreateD3D=IDirect3D9*(WINAPI*)(UINT);
    auto create=reinterpret_cast<CreateD3D>(systemD3D("Direct3DCreate9"));
    auto* api=create?create(D3D_SDK_VERSION):nullptr;
    if(!window||!api)return false;
    IDirect3DDevice9* d{};
    D3DPRESENT_PARAMETERS pp{};pp.Windowed=TRUE;pp.SwapEffect=D3DSWAPEFFECT_DISCARD;pp.hDeviceWindow=window;
    pp.BackBufferFormat=D3DFMT_X8R8G8B8;pp.BackBufferWidth=w;pp.BackBufferHeight=h;
    if(FAILED(api->CreateDevice(D3DADAPTER_DEFAULT,D3DDEVTYPE_HAL,window,D3DCREATE_SOFTWARE_VERTEXPROCESSING,&pp,&d)))return false;
    auto device=*(void***)d;
    originalDrawUP=reinterpret_cast<DrawUPFn>(device[83]);
    originalDrawIUP=reinterpret_cast<DrawIUPFn>(device[84]);
    originalDraw=reinterpret_cast<DrawFn>(device[81]);
    originalUpdateTexture=reinterpret_cast<UpdateTextureFn>(device[31]);
    IDirect3DSurface9 *target{},*copy{};
    d->GetRenderTarget(0,&target);
    if(!target||FAILED(d->CreateOffscreenPlainSurface(w,h,D3DFMT_X8R8G8B8,D3DPOOL_SYSTEMMEM,&copy,nullptr)))return false;
    ready=true;
    japaneseArtwork=true;
    if(MH_Initialize()!=MH_OK||!installCgTextureTracking(d))return false;
    auto readFrame=[&](){
        std::vector<uint32_t> out;
        if(FAILED(d->GetRenderTargetData(target,copy)))return out;
        D3DLOCKED_RECT lock{};
        if(FAILED(copy->LockRect(&lock,nullptr,D3DLOCK_READONLY)))return out;
        out.resize(w*h);
        for(int y=0;y<h;y++)memcpy(out.data()+y*w,static_cast<const uint8_t*>(lock.pBits)+y*lock.Pitch,w*4);
        copy->UnlockRect();
        return out;
    };
    auto countDifference=[](const auto& a,const auto& b){
        if(a.empty()||a.size()!=b.size())return -1;
        int difference=0;
        for(size_t i=0;i<a.size();i++)difference+=((a[i]^b[i])&0xffffffu)!=0;
        return difference;
    };
    auto contrast=[](const auto& a,const auto& b){
        uint64_t total=0;
        if(a.size()!=b.size())return total;
        for(size_t i=0;i<a.size();i++)for(int shift:{0,8,16})
            total+=std::abs(int((a[i]>>shift)&255)-int((b[i]>>shift)&255));
        return total;
    };
    struct FrameDraw{unsigned left=0;float scale=0;bool indexed=false,clear=true;};
    auto render=[&](IDirect3DTexture9* texture,const CgFixture& art,float from,float through,DWORD bg,
                    int x,int alpha,bool decorate,bool staged=false,FrameDraw draw={}){
        D3DSURFACE_DESC desc{};
        if(FAILED(texture->GetLevelDesc(0,&desc)))return std::vector<uint32_t>{};
        if(draw.clear)d->Clear(0,nullptr,D3DCLEAR_TARGET,bg,1.f,0);
        if(FAILED(d->BeginScene()))return std::vector<uint32_t>{};
        setReadingRenderState(d,false);
        d->SetSamplerState(0,D3DSAMP_ADDRESSU,D3DTADDRESS_WRAP);
        d->SetSamplerState(0,D3DSAMP_ADDRESSV,D3DTADDRESS_MIRROR);
        d->SetTexture(0,texture);
        d->SetRenderState(D3DRS_TEXTUREFACTOR,D3DCOLOR_ARGB(alpha,255,255,255));
        d->SetTextureStageState(0,D3DTSS_ALPHAARG2,D3DTA_TFACTOR);
        const float scale=draw.scale?draw.scale:std::min(870.f/art.w,450.f/std::max(1.f,through-from));
        const float y=36.f,right=x+art.w*scale,bottom=y+(through-from)*scale;
        const float u0=float(draw.left)/desc.Width,u1=float(draw.left+art.w)/desc.Width,v0=from/desc.Height,v1=through/desc.Height;
        DVertex points[]={{float(x),y,0,1,0xffffffff,u0,v0},{right,y,0,1,0xffffffff,u1,v0},
                          {float(x),bottom,0,1,0xffffffff,u0,v1},{right,bottom,0,1,0xffffffff,u1,v1}};
        HRESULT status;
        if(staged){
            IDirect3DVertexBuffer9* vb{};
            status=d->CreateVertexBuffer(sizeof(points),0,D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1,D3DPOOL_MANAGED,&vb,nullptr);
            if(SUCCEEDED(status)){
                void* vertices{};
                status=vb->Lock(0,sizeof(points),&vertices,0);
                if(SUCCEEDED(status)){
                    memcpy(vertices,points,sizeof(points));vb->Unlock();
                    trackVertexBuffer(vb,sizeof(points));
                    memcpy(vertexBuffers.at(vb).bytes.data(),points,sizeof(points));
                    d->SetStreamSource(0,vb,0,sizeof(DVertex));
                    status=decorate?onDraw(d,D3DPT_TRIANGLESTRIP,0,2):originalDraw(d,D3DPT_TRIANGLESTRIP,0,2);
                    d->SetStreamSource(0,nullptr,0,0);
                    vertexBuffers.at(vb).used=frameNo;
                }
                vb->Release();
            }
        }else if(draw.indexed){
            DVertex vertices[6]{};
            std::copy(std::begin(points),std::end(points),vertices+2);
            const uint16_t indices[]={2,3,4,4,3,5};
            auto indexed=decorate?onDrawIUP:originalDrawIUP;
            status=indexed(d,D3DPT_TRIANGLELIST,2,4,2,indices,D3DFMT_INDEX16,vertices,sizeof(DVertex));
        }else status=decorate?onDrawUP(d,D3DPT_TRIANGLESTRIP,2,points,sizeof(DVertex)):
                              originalDrawUP(d,D3DPT_TRIANGLESTRIP,2,points,sizeof(DVertex));
        DWORD restoredAlpha=0;
        d->GetTextureStageState(0,D3DTSS_ALPHAARG2,&restoredAlpha);
        IDirect3DBaseTexture9* restored{};
        d->GetTexture(0,&restored);
        DWORD u=0,v=0;
        d->GetSamplerState(0,D3DSAMP_ADDRESSU,&u);
        d->GetSamplerState(0,D3DSAMP_ADDRESSV,&v);
        if(u!=D3DTADDRESS_WRAP||v!=D3DTADDRESS_MIRROR)status=E_FAIL;
        if(restored!=texture||restoredAlpha!=D3DTA_TFACTOR)status=E_FAIL;
        if(restored)restored->Release();
        d->EndScene();
        return SUCCEEDED(status)?readFrame():std::vector<uint32_t>{};
    };
    setReadingRenderState(d,true);
    DWORD samplerU=0,samplerV=0;
    d->GetSamplerState(0,D3DSAMP_ADDRESSU,&samplerU);
    d->GetSamplerState(0,D3DSAMP_ADDRESSV,&samplerV);
    bool ok=samplerU==D3DTADDRESS_CLAMP&&samplerV==D3DTADDRESS_CLAMP;
    printf("Overlay sampler clamp: %s\n",ok?"yes":"no");
    for(const auto& spec:std::vector<std::pair<const char*,DWORD>>{
        {"img2258",0xfff4ecd8},{"img2264",0xffded7c4},{"img1955",0xffb1a586},
        {"img1962",0xff191f2d},{"img0401",0xffb2a89c},{"img0402",0xffb2a89c},{"img2258-tile",0xffe8dfcb},{"img2266-tile",0xfff1e7ce}}){
        auto name=std::string(spec.first);
        auto file=folder/(name+".bgra");
        auto art=readCgFixture(file);
        IDirect3DTexture9* texture{};
        if(!uploadCgFixture(d,art,D3DPOOL_MANAGED,&texture)){fprintf(stderr,"CG fixture unreadable: %s\n",spec.first);return false;}
        auto tag=readCgTag(texture);
        if(tag.profile<0){fprintf(stderr,"CG fixture did not match: %s\n",spec.first);return false;}
        const auto& expected=cgAssets[cgProfiles[tag.profile].asset];
        if(std::string(expected.name).substr(0,7)!=name.substr(0,7)){fprintf(stderr,"CG fixture matched %s instead of %s\n",expected.name,spec.first);return false;}
        const auto before=render(texture,art,0,art.band,spec.second,35,255,false);
        const auto after=render(texture,art,0,art.band,spec.second,35,255,true);
        const int ink=countDifference(before,after);
        printf("%s uses %s and adds %d pixels\n",spec.first,expected.name,ink);
        ok&=ink>45;
        if(!after.empty())saveCgFrame(folder/(name+".bmp"),after,w,h);
        if(art.h>art.band+5){
            ok&=countDifference(render(texture,art,art.band,2*art.band,spec.second,35,255,false),
                                render(texture,art,art.band,2*art.band,spec.second,35,255,true))==0;
        }
        if(name=="img2258"){
            // Reconstruct the middle-left tile from the stitched fixture (original outer column is absent).
            CgFixture middle{512,256,256,std::vector<uint32_t>(512*256)};
            for(unsigned y=0;y<middle.h;y++)
                std::copy_n(art.pixels.begin()+(253+y)*art.w,511,middle.pixels.begin()+y*512+1);
            IDirect3DTexture9* tile{};
            if(!uploadCgFixture(d,middle,D3DPOOL_MANAGED,&tile))return false;
            auto middleTag=readCgTag(tile);
            if(middleTag.profile<0||cgProfiles[middleTag.profile].asset!=cgProfiles[tag.profile].asset||
               !sameCgBox(cgProfiles[middleTag.profile].image,{0,254,512,510}))return false;
            const CgFixture strip{499,49,49,{}};
            // Caption 7 starts outside the owning tile, beyond x=512.
            FrameDraw crop{2,.8f,false,true};
            int external=countDifference(render(tile,strip,196,245,spec.second,10,128,false,false,crop),
                                         render(tile,strip,196,245,spec.second,10,128,true,false,crop));
            printf("Single img2258 tile adds %d pixels outside its sampled text strip\n",external);
            ok&=external>45;
            tile->Release();
        }
        if(name=="img2264"){
            // Source (47,1)..(644,50) keeps every uploaded anchor pixel; trimming another row removes real text.
            const CgFixture strip{597,49,49,{}};
            auto cropInk=[&](int top,bool indexed){
                FrameDraw draw{46,.75f,indexed,true};
                return countDifference(render(texture,strip,top,49,spec.second,12,255,false,false,draw),
                                       render(texture,strip,top,49,spec.second,12,255,true,false,draw));
            };
            int complete=cropInk(0,false),partial=cropInk(1,false),indexed=cropInk(0,true);
            printf("Outer-border anchor, genuine crop, indexed anchor: %d %d %d pixels\n",complete,partial,indexed);
            ok&=complete>45&&partial==0&&indexed==complete;
        }
        if(name=="img1955"){
            // The Steam scene uploads a padded atlas and draws its 2100x1260 band before any dialogue.
            constexpr UINT uploadWidth=4096, uploadHeight=8192;
            const CgFixture paper{2100,1260,1260,{}};
            IDirect3DTexture9 *staging{},*gpu{};
            if(!uploadCgFixture(d,art,D3DPOOL_SYSTEMMEM,&staging,uploadWidth,uploadHeight)||
               FAILED(d->CreateTexture(uploadWidth,uploadHeight,1,0,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&gpu,nullptr))||
               FAILED(onUpdateTexture(d,staging,gpu)))return false;
            japaneseArtwork=false;
            auto without=render(gpu,paper,0,paper.band,spec.second,35,255,false,true);
            auto with=render(gpu,paper,0,paper.band,spec.second,35,255,true,true);
            const auto paperInk=countDifference(without,with);
            printf("Padded img1955 upload before Japanese dialogue adds %d pixels\n",paperInk);
            ok&=paperInk>45;
            ok&=countDifference(render(gpu,paper,1270,2530,spec.second,35,255,false,true),
                                render(gpu,paper,1270,2530,spec.second,35,255,true,true))==0;
            japaneseArtwork=true;
            staging->Release();gpu->Release();
        }
        if(name=="img1962"){
            const CgFixture clue{1357,121,121,{}};
            const auto indexedBase=render(texture,art,0,art.band,spec.second,35,255,false,false,{0,0,true,true});
            const auto indexedDraw=render(texture,art,0,art.band,spec.second,35,255,true,false,{0,0,true,true});
            int forwarded=countDifference(before,indexedBase),observed=countDifference(after,indexedDraw);
            printf("Indexed clue base/decorated vs nonindexed: %d/%d differing pixels\n",forwarded,observed);
            ok&=forwarded==0&&observed==0;

            const auto fullClueInk=countDifference(render(texture,clue,0,art.band,spec.second,35,255,false),
                                                    render(texture,clue,0,art.band,spec.second,35,255,true));
            const auto croppedClueInk=countDifference(render(texture,clue,0,clue.band,spec.second,35,255,false),
                                                       render(texture,clue,0,clue.band,spec.second,35,255,true));
            printf("Cropped img1962 draw adds %d of %d full caption pixels\n",croppedClueInk,fullClueInk);
            ok&=fullClueInk>45&&croppedClueInk==fullClueInk;
            ok&=countDifference(render(texture,art,0,100,spec.second,35,255,false),
                                render(texture,art,0,100,spec.second,35,255,true))==0;
            ok&=countDifference(render(texture,art,0,art.band,spec.second,35,0,false),
                                render(texture,art,0,art.band,spec.second,35,0,true))==0;
            auto faded=render(texture,art,0,art.band,spec.second,67,128,true);
            auto fadedBase=render(texture,art,0,art.band,spec.second,67,128,false);
            ok&=countDifference(fadedBase,faded)>45;
            const auto fullContrast=contrast(before,after), fadedContrast=contrast(fadedBase,faded);
            ok&=fadedContrast*10>fullContrast*3&&fadedContrast*10<fullContrast*7;
            if(!faded.empty())saveCgFrame(folder/"img1962-moved-fade.bmp",faded,w,h);
            IDirect3DTexture9 *staging{},*gpu{};
            if(!uploadCgFixture(d,art,D3DPOOL_SYSTEMMEM,&staging)||
               FAILED(d->CreateTexture(art.w,art.h,1,0,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&gpu,nullptr))||
               FAILED(onUpdateTexture(d,staging,gpu)))return false;
            ok&=readCgTag(gpu).profile>=0&&countDifference(before,render(gpu,art,0,art.band,spec.second,35,255,true,true))==ink;
            staging->Release();gpu->Release();
            D3DLOCKED_RECT rewrite{};
            if(FAILED(texture->LockRect(0,&rewrite,nullptr,0)))return false;
            for(unsigned y=0;y<art.h;y++)memset(static_cast<uint8_t*>(rewrite.pBits)+y*rewrite.Pitch,0,art.w*4);
            if(FAILED(texture->UnlockRect(0)))return false;
            ok&=readCgTag(texture).profile<0&&
                countDifference(render(texture,art,0,art.band,spec.second,35,255,false),
                                render(texture,art,0,art.band,spec.second,35,255,true))==0;
        }
        if(name=="img0402"){
            constexpr UINT uploadWidth=4096, uploadHeight=2048;
            IDirect3DTexture9 *staging{},*gpu{};
            if(!uploadCgFixture(d,art,D3DPOOL_SYSTEMMEM,&staging,uploadWidth,uploadHeight)||
               FAILED(d->CreateTexture(uploadWidth,uploadHeight,1,0,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&gpu,nullptr))||
               FAILED(onUpdateTexture(d,staging,gpu)))return false;
            auto paddedTag=readCgTag(gpu);
            const bool recognized=paddedTag.profile==tag.profile;
            const auto paddedBase=render(gpu,art,0,art.band,spec.second,35,255,false,true);
            const auto paddedDraw=render(gpu,art,0,art.band,spec.second,35,255,true,true);
            const auto paddedInk=countDifference(paddedBase,paddedDraw);
            printf("Padded img0402 uses the matching coordinates: %s (%d caption pixels)\n",recognized?"yes":"no",paddedInk);
            ok&=recognized&&paddedInk>45;
            staging->Release();gpu->Release();
        }
        if(name=="img0401"){
            auto selectLocale=[&](const char* name){
                auto menu=readCgFixture(folder/(std::string(name)+".bgra"));
                IDirect3DTexture9* title{};
                if(!uploadCgFixture(d,menu,D3DPOOL_MANAGED,&title))return false;
                auto plain=render(title,menu,0,menu.band,spec.second,35,255,false);
                auto observed=render(title,menu,0,menu.band,spec.second,35,255,true);
                title->Release();
                return countDifference(plain,observed)==0;
            };
            ok&=selectLocale("title_menu_zc")&&!japaneseArtwork.load();
            ok&=countDifference(before,render(texture,art,0,art.band,spec.second,35,255,true))==0;
            ok&=selectLocale("title_menu_ja")&&japaneseArtwork.load();
            ok&=countDifference(after,render(texture,art,0,art.band,spec.second,35,255,true))==0;
        }
        texture->Release();
    }
    auto left=readCgFixture(folder/"img2261-left.bgra"),right=readCgFixture(folder/"img2261-right.bgra");
    IDirect3DTexture9 *leftTex{},*rightTex{};
    if(!uploadCgFixture(d,left,D3DPOOL_MANAGED,&leftTex)||!uploadCgFixture(d,right,D3DPOOL_MANAGED,&rightTex))return false;
    auto tileMatches=[&](IDirect3DTexture9* tex,int x){
        auto tag=readCgTag(tex);
        if(tag.profile<0)return false;
        const auto& p=cgProfiles[tag.profile];
        return std::string(cgAssets[p.asset].name)=="img2261.mzp"&&p.image.l==x&&p.image.t==0;
    };
    if(!tileMatches(leftTex,0)||!tileMatches(rightTex,510))return false;
    auto tiles=[&](bool reverse,bool showLeft,bool showRight){
        std::vector<uint32_t> pixels;
        for(int pass=0;pass<2;pass++){
            bool useRight=(pass!=0)!=reverse;
            pixels=render(useRight?rightTex:leftTex,useRight?right:left,0,256,0xff354052,
                          useRight?418:10,128,useRight?showRight:showLeft,false,{0,.8f,false,pass==0});
            if(pixels.empty())break;
        }
        // Only compare the authored img2261[2] label. Each tile can also own other captions.
        std::vector<uint32_t> label;
        if(!pixels.empty())for(int y=174;y<237;y++)
            label.insert(label.end(),pixels.begin()+y*w+397,pixels.begin()+y*w+822);
        return label;
    };
    const auto single=tiles(false,true,false),plain=tiles(false,false,false);
    const int singleInk=countDifference(plain,single),forward=countDifference(single,tiles(false,true,true)),
              reverse=countDifference(single,tiles(true,true,true));
    printf("Half-opacity tile caption: %d pixels; forward/reverse differences %d/%d\n",singleInk,forward,reverse);
    ok&=singleInk>45&&forward==0&&reverse==0;
    leftTex->Release();rightTex->Release();
    ready=false;
    japaneseArtwork=false;
    d->SetTexture(0,nullptr);
    clearCgTextures();
    for(auto& [vb,_]:vertexBuffers)vb->Release();
    vertexBuffers.clear();
    MH_Uninitialize();
    cgLocks.clear();cgUnlocks.clear();originalCgCreate=nullptr;
    copy->Release();target->Release();d->Release();api->Release();DestroyWindow(window);
    puts(ok?"CG caption draw, clipping, locale, staging, movement, fade and re-entry passed.":"CG frame regression failed.");
    return ok;
}
