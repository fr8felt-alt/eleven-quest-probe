// ============================================================================
// v0.7.0-cam: gravacao das visoes SUPERIOR e LATERAL durante o bloco.
// Compilado so com -DELEVEN_CAM=ON (qmod separado, para o teste de confiabilidade).
//
// Como funciona:
//  - no inicio do bloco (fim da contagem de 15 s) cria duas cameras ORTOGRAFICAS
//    fixas na mesa visivel, desenhando lado a lado numa RenderTexture:
//      [ superior 640x1088 (mesa inteira) | lateral 1024x640 ]  (x cam_escala)
//  - a cada quadro: ReadPixels -> copia -> fila; uma thread separada converte
//    para YUV e codifica DOIS .mp4 (H.264, MediaCodec do Android) sem tocar no jogo
//  - bloco completo: renomeia para videos/<id>_superior.mp4 e _lateral.mp4,
//    com <id>_quadros.csv (tempo de cada quadro) e <id>_calibracao.txt
//  - bloco interrompido: os videos sao apagados (igual a planilha)
//  - o log mostra o custo: ms por quadro de captura, FPS do jogo, quadros perdidos
// Camera ortografica = sem perspectiva: 1 pixel vale sempre a mesma distancia.
// ============================================================================
namespace cam {

// ---- geometria das vistas (m, referencial da MESA FISICA) -------------------
// v0.7.1: a mesa que aparece na tela e a mesa fisica (centro do tampo em
// (0; 0,76; 0), sem rotacao) - a mesma da bola. A v0.7.0 usava a SurfaceSpace
// e a camera saiu 42 cm para a esquerda e 5 cm para tras.
// +X = direita de quem joga, +Y = para cima, +Z = para o lado do robo; z=0 na rede.
static constexpr float kTopHalf=1.55f, kTopHeight=1.60f;      // superior: mesa INTEIRA (3,1 m)
static constexpr float kSideX=1.25f, kSideCenterY=0.35f, kSideHalf=1.00f;
static constexpr int kBaseTopW=640, kBaseTopH=1088, kBaseSideW=1024, kBaseSideH=640;

static int align16(float v){ int i=static_cast<int>(v+0.5f); i=(i+8)/16*16; return std::max(16,i); }

// ---- codificador H.264 (NDK MediaCodec + MediaMuxer) ----------------------
struct Encoder {
  AMediaCodec* codec=nullptr; AMediaMuxer* mux=nullptr; int fd=-1; ssize_t track=-1;
  bool muxStarted=false, failed=false; int w=0,h=0,stride=0,slice=0; long frames=0;
  std::string path; int64_t lastPts=-1;
  bool open(const std::string& p,int W,int H,int fps,int kbps){
    path=p; w=W; h=H; stride=W; slice=H;
    fd=::open(p.c_str(),O_CREAT|O_TRUNC|O_RDWR,0644);
    if(fd<0){ LOGE("cam: nao abriu %s",p.c_str()); return false; }
    mux=AMediaMuxer_new(fd,AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
    codec=AMediaCodec_createEncoderByType("video/avc");
    if(!mux||!codec){ LOGE("cam: MediaCodec/Muxer indisponivel"); return false; }
    AMediaFormat* f=AMediaFormat_new();
    AMediaFormat_setString(f,AMEDIAFORMAT_KEY_MIME,"video/avc");
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_WIDTH,W);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_HEIGHT,H);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_COLOR_FORMAT,21); // YUV420SemiPlanar (NV12)
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_BIT_RATE,kbps*1000);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_FRAME_RATE,fps);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_I_FRAME_INTERVAL,1);
    media_status_t st=AMediaCodec_configure(codec,f,nullptr,nullptr,AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    AMediaFormat_delete(f);
    if(st!=AMEDIA_OK){ LOGE("cam: configure %dx%d falhou (%d)",W,H,(int)st); return false; }
    if(AMediaCodec_start(codec)!=AMEDIA_OK){ LOGE("cam: start falhou"); return false; }
    if(AMediaFormat* in=AMediaCodec_getInputFormat(codec)){
      int32_t v=0;
      if(AMediaFormat_getInt32(in,"stride",&v) && v>=W) stride=v;
      if(AMediaFormat_getInt32(in,"slice-height",&v) && v>=H) slice=v;
      AMediaFormat_delete(in);
    }
    LOGI("cam: codificador %s %dx%d stride=%d slice=%d %d kbps",p.c_str(),W,H,stride,slice,kbps);
    return true;
  }
  void drain(bool eos){
    if(!codec) return;
    int idle=0;
    for(;;){
      AMediaCodecBufferInfo bi{};
      ssize_t idx=AMediaCodec_dequeueOutputBuffer(codec,&bi,eos?10000:0);
      if(idx==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED){
        AMediaFormat* of=AMediaCodec_getOutputFormat(codec);
        track=AMediaMuxer_addTrack(mux,of); AMediaFormat_delete(of);
        if(track>=0 && AMediaMuxer_start(mux)==AMEDIA_OK) muxStarted=true;
        else { LOGE("cam: muxer nao iniciou"); failed=true; }
        continue;
      }
      if(idx==AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
      if(idx==AMEDIACODEC_INFO_TRY_AGAIN_LATER){ if(!eos || ++idle>200) break; continue; }
      if(idx<0) break;
      size_t sz=0; uint8_t* buf=AMediaCodec_getOutputBuffer(codec,idx,&sz);
      if(bi.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) bi.size=0;
      if(buf && bi.size>0 && muxStarted) AMediaMuxer_writeSampleData(mux,track,buf,&bi);
      AMediaCodec_releaseOutputBuffer(codec,idx,false);
      if(bi.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
    }
  }
  // rgba: imagem inteira (largura total fullW, de BAIXO para CIMA, como o Unity le);
  // x0: primeira coluna desta vista.
  void feed(const uint8_t* rgba,int fullW,int x0,int64_t pts){
    if(!codec||failed) return;
    if(pts<=lastPts) pts=lastPts+1;
    ssize_t idx=AMediaCodec_dequeueInputBuffer(codec,20000);
    if(idx<0){ drain(false); idx=AMediaCodec_dequeueInputBuffer(codec,20000); }
    if(idx<0) return;
    size_t cap=0; uint8_t* buf=AMediaCodec_getInputBuffer(codec,idx,&cap);
    // v0.7.1: a ultima linha de cor so precisa de w bytes (nao do stride inteiro);
    // na v0.7.0 a lateral (stride 1024) falhou por 64 bytes.
    const size_t need=static_cast<size_t>(stride)*slice+static_cast<size_t>(stride)*(h/2-1)+w;
    const size_t full=std::min(cap,static_cast<size_t>(stride)*slice+static_cast<size_t>(stride)*(h/2));
    if(!buf||cap<need){ LOGE("cam: buffer pequeno (%zu < %zu)",cap,need); failed=true;
      AMediaCodec_queueInputBuffer(codec,idx,0,0,pts,0); return; }
    uint8_t* Y=buf; uint8_t* UV=buf+static_cast<size_t>(stride)*slice;
    for(int y=0;y<h;++y){
      const uint8_t* s=rgba+(static_cast<size_t>(h-1-y)*fullW+x0)*4; // vira de cabeca para cima
      uint8_t* yr=Y+static_cast<size_t>(y)*stride;
      uint8_t* uv=(y&1)?nullptr:UV+static_cast<size_t>(y/2)*stride;
      for(int x=0;x<w;++x,s+=4){
        const int R=s[0],G=s[1],B=s[2];
        yr[x]=static_cast<uint8_t>(((66*R+129*G+25*B+128)>>8)+16);
        if(uv && !(x&1)){
          uv[x]  =static_cast<uint8_t>(((-38*R-74*G+112*B+128)>>8)+128);
          uv[x+1]=static_cast<uint8_t>(((112*R-94*G-18*B+128)>>8)+128);
        }
      }
    }
    AMediaCodec_queueInputBuffer(codec,idx,0,full,pts,0);
    lastPts=pts; ++frames;
    drain(false);
  }
  void close(bool keep,const std::string& finalPath){
    if(codec){
      ssize_t idx=AMediaCodec_dequeueInputBuffer(codec,50000);
      if(idx>=0) AMediaCodec_queueInputBuffer(codec,idx,0,0,lastPts+1,AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
      drain(true);
      AMediaCodec_stop(codec); AMediaCodec_delete(codec); codec=nullptr;
    }
    if(mux){ if(muxStarted) AMediaMuxer_stop(mux); AMediaMuxer_delete(mux); mux=nullptr; }
    if(fd>=0){ ::close(fd); fd=-1; }
    if(keep && muxStarted && frames>0 && !finalPath.empty()){
      bool ok=std::rename(path.c_str(),finalPath.c_str())==0;
      LOGI("cam: video %s (%ld quadros) %s",finalPath.c_str(),frames,ok?"salvo":"FALHOU ao renomear");
    } else { ::unlink(path.c_str()); }
    muxStarted=false; failed=false; frames=0; lastPts=-1; track=-1;
  }
};

// ---- thread de codificacao --------------------------------------------------
struct Frame { std::vector<uint8_t>* px=nullptr; int64_t pts=0; };
struct Worker {
  std::thread th; std::mutex m; std::condition_variable cv;
  std::deque<Frame> q; std::vector<std::vector<uint8_t>*> pool;
  bool stop=false, keep=false; std::string finalBase;
  Encoder top, side; int fullW=0, topW=0, sideW=0;
  std::atomic<long> dropped{0};
  std::string tmpTop, tmpSide;
  void run(){
    for(;;){
      Frame f; bool finishing=false;
      { std::unique_lock<std::mutex> lk(m);
        cv.wait(lk,[&]{ return stop || !q.empty(); });
        if(!q.empty()){ f=q.front(); q.pop_front(); }
        else finishing=true; }
      if(finishing) break;
      top.feed(f.px->data(),fullW,0,f.pts);
      side.feed(f.px->data(),fullW,topW,f.pts);
      { std::lock_guard<std::mutex> lk(m); pool.push_back(f.px); }
    }
    std::string base; bool k;
    { std::lock_guard<std::mutex> lk(m); base=finalBase; k=keep; }
    top.close(k,base.empty()?"":base+"_superior.mp4");
    side.close(k,base.empty()?"":base+"_lateral.mp4");
    if(!k) LOGI("cam: bloco interrompido; videos apagados");
  }
};

// ---- parte Unity (thread principal) ----------------------------------------
using ObjectNew=void*(*)(void*);
using ResolveIcall=void*(*)(const char*);
using GetWritable=void*(*)(void*,int);
struct Rect { float x,y,w,h; };

struct State {
  bool resolved=false, usable=false, recording=false;
  Api a;
  ObjectNew objNew=nullptr; GetWritable writable=nullptr;
  void *goClass=nullptr,*camClass=nullptr,*rtClass=nullptr,*texClass=nullptr,*objClass=nullptr,*trClass=nullptr;
  void *goCtor=nullptr,*addComponent=nullptr,*goGetTransform=nullptr,*setPos=nullptr,*setRot=nullptr;
  void *destroy=nullptr,*dontDestroy=nullptr;
  void *camSetTarget=nullptr,*camSetOrtho=nullptr,*camSetOrthoSize=nullptr,*camSetNear=nullptr,
       *camSetFar=nullptr,*camSetRect=nullptr,*camSetDepth=nullptr,*camSetEye=nullptr;
  void *rtCtor=nullptr,*rtCreate=nullptr,*rtRelease=nullptr,*rtGetActive=nullptr,*rtSetActive=nullptr;
  void *texCtor=nullptr,*readPixels=nullptr,*getRaw=nullptr;
  Pinned goTop,goSide,rt,tex;
  int topW=kBaseTopW,topH=kBaseTopH,sideW=kBaseSideW,sideH=kBaseSideH,fullW=kBaseTopW+kBaseSideW,fullH=kBaseTopH;
  double t0=0,lastCapture=-1; int warmup=0; int failStreak=0;
  std::vector<double> frameTimes; std::vector<int> frameShot;
  Worker* w=nullptr;
  // estatisticas (FPS e custo)
  double statStart=-1,lastTick=-1,sumDt=0,maxDt=0,sumCap=0,maxCap=0; long nTick=0,nCap=0;
  long droppedLogged=0;
};
static State S;

// opcoes do config.txt
static bool g_enabled=true; static float g_scale=1.0f; static int g_fpsCap=0; static int g_kbps=10000;
static void parseOption(const std::string& k,const std::string& v){
  if(k=="cam") g_enabled=!(v=="0"||v=="desligado"||v=="nao"||v=="off");
  else if(k=="cam_escala"){ float s=std::strtof(v.c_str(),nullptr); if(s>=0.5f&&s<=2.0f) g_scale=s; }
  else if(k=="cam_fps"){ int f=std::atoi(v.c_str()); if(f>=0&&f<=120) g_fpsCap=f; }
  else if(k=="cam_kbps"){ int b=std::atoi(v.c_str()); if(b>=1000&&b<=40000) g_kbps=b; }
}

static void* typed(void* k,const char* n,std::initializer_list<const char*> p){ return findMethodTyped(k,n,p); }

static bool resolve(){
  if(S.resolved) return S.usable;
  S.resolved=true;
  auto& a=S.a;
  if(!a.init()||!X.init(a.handle)){ LOGE("cam: API IL2CPP indisponivel"); return false; }
  S.objNew=reinterpret_cast<ObjectNew>(dlsym(a.handle,"il2cpp_object_new"));
  auto icall=reinterpret_cast<ResolveIcall>(dlsym(a.handle,"il2cpp_resolve_icall"));
  const char* core="UnityEngine.CoreModule.dll";
  S.goClass=a.klass(core,"UnityEngine","GameObject");
  S.camClass=a.klass(core,"UnityEngine","Camera");
  S.rtClass=a.klass(core,"UnityEngine","RenderTexture");
  S.texClass=a.klass(core,"UnityEngine","Texture2D");
  S.objClass=a.klass(core,"UnityEngine","Object");
  S.trClass=a.klass(core,"UnityEngine","Transform");
  S.goCtor=typed(S.goClass,".ctor",{"System.String"});
  S.addComponent=typed(S.goClass,"AddComponent",{"System.Type"});
  S.goGetTransform=a.method(S.goClass,"get_transform",0);
  S.setPos=a.method(S.trClass,"set_position",1);
  S.setRot=a.method(S.trClass,"set_rotation",1);
  S.destroy=typed(S.objClass,"Destroy",{"UnityEngine.Object"});
  S.dontDestroy=a.method(S.objClass,"DontDestroyOnLoad",1);
  S.camSetTarget=a.method(S.camClass,"set_targetTexture",1);
  S.camSetOrtho=a.method(S.camClass,"set_orthographic",1);
  S.camSetOrthoSize=a.method(S.camClass,"set_orthographicSize",1);
  S.camSetNear=a.method(S.camClass,"set_nearClipPlane",1);
  S.camSetFar=a.method(S.camClass,"set_farClipPlane",1);
  S.camSetRect=a.method(S.camClass,"set_rect",1);
  S.camSetDepth=a.method(S.camClass,"set_depth",1);
  S.camSetEye=a.method(S.camClass,"set_stereoTargetEye",1);
  S.rtCtor=typed(S.rtClass,".ctor",{"System.Int32","System.Int32","System.Int32"});
  S.rtCreate=a.method(S.rtClass,"Create",0);
  S.rtRelease=a.method(S.rtClass,"Release",0);
  S.rtGetActive=a.method(S.rtClass,"get_active",0);
  S.rtSetActive=a.method(S.rtClass,"set_active",1);
  S.texCtor=typed(S.texClass,".ctor",{"System.Int32","System.Int32","UnityEngine.TextureFormat","System.Boolean"});
  S.readPixels=typed(S.texClass,"ReadPixels",{"UnityEngine.Rect","System.Int32","System.Int32"});
  S.getRaw=a.method(S.texClass,"GetRawTextureData",0);
  if(icall) S.writable=reinterpret_cast<GetWritable>(icall("UnityEngine.Texture2D::GetWritableImageData(System.Int32)"));
  void* agr=a.klass(core,"UnityEngine.Rendering","AsyncGPUReadback");
  LOGI("cam: metodos goCtor=%d addComp=%d camTarget=%d ortho=%d rect=%d eye=%d rtCtor=%d rtActive=%d "
       "texCtor=%d readPixels=%d getRaw=%d icallDados=%d asyncReadback=%d",
       !!S.goCtor,!!S.addComponent,!!S.camSetTarget,!!S.camSetOrtho,!!S.camSetRect,!!S.camSetEye,
       !!S.rtCtor,!!S.rtSetActive,!!S.texCtor,!!S.readPixels,!!S.getRaw,!!S.writable,!!agr);
  S.usable=S.objNew&&S.goCtor&&S.addComponent&&S.goGetTransform&&S.setPos&&S.setRot&&
           S.camSetTarget&&S.camSetOrtho&&S.camSetOrthoSize&&S.camSetRect&&S.rtCtor&&
           S.rtSetActive&&S.rtGetActive&&S.texCtor&&S.readPixels&&(S.writable||S.getRaw);
  if(!S.usable) LOGE("cam: faltam metodos do Unity; gravacao desligada (o resto do mod segue normal)");
  return S.usable;
}

static Quaternion qmul(const Quaternion& a,const Quaternion& b){
  return { a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
           a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
           a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,
           a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z };
}
// Rotacao com eixos (right, up, forward) dados - matriz de colunas -> quaternion.
static Quaternion fromBasis(const Vec3& r,const Vec3& u,const Vec3& f){
  const float m00=r.x,m01=u.x,m02=f.x, m10=r.y,m11=u.y,m12=f.y, m20=r.z,m21=u.z,m22=f.z;
  Quaternion q; const float tr=m00+m11+m22;
  if(tr>0){ float s=std::sqrt(tr+1.f)*2.f; q.w=0.25f*s; q.x=(m21-m12)/s; q.y=(m02-m20)/s; q.z=(m10-m01)/s; }
  else if(m00>m11&&m00>m22){ float s=std::sqrt(1.f+m00-m11-m22)*2.f; q.w=(m21-m12)/s; q.x=0.25f*s; q.y=(m01+m10)/s; q.z=(m02+m20)/s; }
  else if(m11>m22){ float s=std::sqrt(1.f+m11-m00-m22)*2.f; q.w=(m02-m20)/s; q.x=(m01+m10)/s; q.y=0.25f*s; q.z=(m12+m21)/s; }
  else { float s=std::sqrt(1.f+m22-m00-m11)*2.f; q.w=(m10-m01)/s; q.x=(m02+m20)/s; q.y=(m12+m21)/s; q.z=0.25f*s; }
  return q;
}

static bool inv(void* m,void* obj,std::initializer_list<void*> args,const char* what){
  if(!m) return false;
  void* arr[6]; int i=0; for(void* p:args) arr[i++]=p;
  void* ex=nullptr; S.a.invoke(m,obj,arr,&ex);
  if(ex){ LOGE("cam: excecao em %s",what); return false; }
  return true;
}

static void* makeCamera(const char* name,const Vec3& localPos,const Quaternion& localRot,
                        float orthoHalf,Rect viewport,float nearC,float farC){
  auto& a=S.a;
  void* go=S.objNew(S.goClass);
  if(!go||!inv(S.goCtor,go,{a.str_new(name)},"GameObject")) return nullptr;
  void* type=a.type_get_object(a.class_get_type(S.camClass));
  void* camera=call1(a,S.addComponent,go,type);
  if(!camera){ LOGE("cam: AddComponent(Camera) falhou"); return nullptr; }
  const Vec3 wp{localPos.x,localPos.y+kPhysTableY,localPos.z};   // mesa fisica
  Quaternion wr=localRot;
  void* tr=a.call(S.goGetTransform,go);
  write1(a,S.setPos,tr,(void*)&wp); write1(a,S.setRot,tr,&wr);
  int eyeNone=0; bool ortho=true; float depth=-50.f;
  if(S.camSetEye) write1(a,S.camSetEye,camera,&eyeNone);   // fora do visor do jogador
  write1(a,S.camSetOrtho,camera,&ortho);
  write1(a,S.camSetOrthoSize,camera,&orthoHalf);
  if(S.camSetNear) write1(a,S.camSetNear,camera,&nearC);
  if(S.camSetFar) write1(a,S.camSetFar,camera,&farC);
  if(S.camSetDepth) write1(a,S.camSetDepth,camera,&depth);
  write1(a,S.camSetRect,camera,&viewport);
  if(!write1(a,S.camSetTarget,camera,S.rt.get())) return nullptr;
  LOGI("cam: camera %s em (%.2f,%.2f,%.2f)",name,wp.x,wp.y,wp.z);
  return go;
}

static void destroyUnity(){
  auto& a=S.a;
  for(Pinned* p:{&S.goTop,&S.goSide}){ void* o=p->get(); if(o&&S.destroy) call1(a,S.destroy,nullptr,o); p->reset(); }
  if(void* r=S.rt.get()){ if(S.rtRelease) a.call(S.rtRelease,r); if(S.destroy) call1(a,S.destroy,nullptr,r); }
  S.rt.reset();
  if(void* t=S.tex.get()){ if(S.destroy) call1(a,S.destroy,nullptr,t); }
  S.tex.reset();
}

static void writeSidecar(const std::string& base){
  std::string csv="Quadro;Tempo_s;Tentativa\n";
  char line[64];
  for(size_t i=0;i<S.frameTimes.size();++i){
    std::snprintf(line,sizeof(line),"%zu;%.4f;%d\n",i+1,S.frameTimes[i],S.frameShot[i]);
    std::string l(line); for(auto& ch:l) if(ch=='.') ch=','; csv+=l;
  }
  writeText(base+"_quadros.csv",csv);
  const float pxTop=S.topH/(2*kTopHalf), pxSide=S.sideH/(2*kSideHalf); // px por metro
  auto tu=[&](float x){ return S.topW/2.f+x*pxTop; };  auto tv=[&](float z){ return S.topH/2.f-z*pxTop; };
  auto su=[&](float z){ return S.sideW/2.f+z*pxSide; };
  const float tableV=S.sideH/2.f+kSideCenterY*pxSide;
  char cal[1800];
  std::snprintf(cal,sizeof(cal),
    "Calibracao dos videos (cameras ortograficas: escala igual em todo o quadro)\n"
    "Pixels contados a partir do canto SUPERIOR esquerdo do video.\n\n"
    "SUPERIOR (%s_superior.mp4): %dx%d px, %.2f px/cm. Mesa INTEIRA: jogador embaixo, robo em cima.\n"
    "  Rede: de (%.1f; %.1f) a (%.1f; %.1f). Centro da mesa: (%.1f; %.1f).\n"
    "  Origem da planilha (canto esquerdo da rede, lado do robo; X=0 Y=0): (%.1f; %.1f).\n"
    "  Cantos do fundo do robo: (%.1f; %.1f) e (%.1f; %.1f). Cantos do lado do jogador: (%.1f; %.1f) e (%.1f; %.1f).\n\n"
    "LATERAL (%s_lateral.mp4): %dx%d px, %.2f px/cm. Vista do lado DIREITO do jogador: jogador a esquerda, robo a direita.\n"
    "  Topo da mesa na linha v=%.1f. Rede em u=%.1f. Fundo do jogador u=%.1f; fundo do robo u=%.1f.\n\n"
    "No Tracker: calibre com a fita entre dois cantos conhecidos (largura da mesa = 152,5 cm;\n"
    "comprimento = 274 cm) e ponha a origem onde quiser. Tempo de cada quadro (mesmo relogio do\n"
    "Tempo_s da planilha): %s_quadros.csv\n",
    pathBase(base).c_str(), S.topW,S.topH, pxTop/100.f,
    tu(-kTableHalfW),tv(0),tu(kTableHalfW),tv(0), tu(0),tv(0),
    tu(-kTableHalfW),tv(0),
    tu(-kTableHalfW),tv(kTableHalfL),tu(kTableHalfW),tv(kTableHalfL),
    tu(-kTableHalfW),tv(-kTableHalfL),tu(kTableHalfW),tv(-kTableHalfL),
    pathBase(base).c_str(), S.sideW,S.sideH, pxSide/100.f,
    tableV, su(0), su(-kTableHalfL), su(kTableHalfL),
    pathBase(base).c_str());
  writeText(base+"_calibracao.txt",cal);
}

static void start(){
  if(!g_enabled){ LOGI("cam: desligada no config (cam=desligado)"); return; }
  if(S.recording || !g_frame.valid || g_dataDir.empty()) return;
  if(!resolve()) return;
  if(S.w){ if(S.w->th.joinable()) S.w->th.join(); delete S.w; S.w=nullptr; }
  auto& a=S.a;
  S.topW=align16(kBaseTopW*g_scale); S.topH=align16(kBaseTopH*g_scale);
  S.sideW=align16(kBaseSideW*g_scale); S.sideH=align16(kBaseSideH*g_scale);
  S.fullW=S.topW+S.sideW; S.fullH=std::max(S.topH,S.sideH);
  // RenderTexture e textura de leitura
  void* rt=S.objNew(S.rtClass); int w=S.fullW,h=S.fullH,depth=24;
  if(!rt||!inv(S.rtCtor,rt,{&w,&h,&depth},"RenderTexture")){ LOGE("cam: RenderTexture falhou"); return; }
  S.rt.set(rt); if(S.rtCreate) a.call(S.rtCreate,rt);
  void* tex=S.objNew(S.texClass); int fmt=4/*RGBA32*/; bool mip=false;
  if(!tex||!inv(S.texCtor,tex,{&w,&h,&fmt,&mip},"Texture2D")){ LOGE("cam: Texture2D falhou"); destroyUnity(); return; }
  S.tex.set(tex);
  refreshTableFrame();
  const float fw=static_cast<float>(S.fullW), fh=static_cast<float>(S.fullH);
  // superior: olhando para baixo, "cima" da imagem = fundo do robo, direita = +X
  Quaternion qTop=fromBasis({1,0,0},{0,0,1},{0,-1,0});
  void* gTop=makeCamera("ElevenCamSuperior",{0,kTopHeight,0},qTop,kTopHalf,
                        {0,0,S.topW/fw,S.topH/fh},0.05f,kTopHeight+0.5f);
  // lateral: do lado direito do jogador olhando para -X; direita da imagem = robo
  Quaternion qSide=fromBasis({0,0,1},{0,1,0},{-1,0,0});
  void* gSide=makeCamera("ElevenCamLateral",{kSideX,kSideCenterY,0},qSide,kSideHalf,
                         {S.topW/fw,0,S.sideW/fw,S.sideH/fh},0.05f,kSideX+3.5f);
  if(!gTop||!gSide){ if(gTop) S.goTop.set(gTop); if(gSide) S.goSide.set(gSide); destroyUnity(); return; }
  S.goTop.set(gTop); S.goSide.set(gSide);
  // codificadores
  makeDirs(g_dataDir+"/videos");
  S.w=new Worker(); auto* W=S.w;
  W->fullW=S.fullW; W->topW=S.topW; W->sideW=S.sideW;
  W->tmpTop=g_dataDir+"/videos/gravando_superior.mp4"; W->tmpSide=g_dataDir+"/videos/gravando_lateral.mp4";
  if(!W->top.open(W->tmpTop,S.topW,S.topH,90,g_kbps/2) || !W->side.open(W->tmpSide,S.sideW,S.sideH,90,g_kbps/2)){
    W->top.close(false,""); W->side.close(false,""); delete W; S.w=nullptr; destroyUnity(); return;
  }
  for(int i=0;i<6;++i) W->pool.push_back(new std::vector<uint8_t>(static_cast<size_t>(S.fullW)*S.fullH*4));
  W->th=std::thread([W]{ W->run(); });
  S.recording=true; S.t0=nowSeconds(); S.lastCapture=-1; S.warmup=2; S.failStreak=0;
  S.frameTimes.clear(); S.frameShot.clear();
  S.statStart=S.t0; S.sumDt=S.maxDt=S.sumCap=S.maxCap=0; S.nTick=S.nCap=0; S.droppedLogged=0;
  LOGI("cam: gravando (superior %dx%d + lateral %dx%d, escala %.2f, fps max %s, %d kbps, leitura %s)",
       S.topW,S.topH,S.sideW,S.sideH,g_scale,g_fpsCap?std::to_string(g_fpsCap).c_str():"todo quadro",g_kbps,
       S.writable?"direta":"GetRawTextureData");
}

static void stop(bool keep,const std::string& id){
  if(!S.recording) return;
  S.recording=false;
  destroyUnity();
  std::string base;
  if(keep && !id.empty()){ base=g_dataDir+"/videos/"+id; writeSidecar(base); }
  if(S.w){
    { std::lock_guard<std::mutex> lk(S.w->m); S.w->keep=keep; S.w->finalBase=base; S.w->stop=true; }
    S.w->cv.notify_all();
  }
  const double dur=nowSeconds()-S.t0;
  LOGI("cam: parou (%s) apos %.1f s, %zu quadros (%.1f quadros/s), perdidos=%ld",
       keep?"bloco completo":"descartado",dur,S.frameTimes.size(),
       dur>0?S.frameTimes.size()/dur:0.0, S.w?S.w->dropped.load():0L);
}

// Chamado a cada quadro (Update do BallLauncher). Mede FPS sempre; captura se gravando.
static void tick(int shotIndex){
  const double now=nowSeconds();
  if(S.lastTick>=0){
    const double dt=now-S.lastTick;
    if(dt<0.5){ S.sumDt+=dt; S.maxDt=std::max(S.maxDt,dt); ++S.nTick; }
  }
  S.lastTick=now;
  if(S.statStart<0) S.statStart=now;
  if(now-S.statStart>=(S.recording?5.0:15.0) && S.nTick>0){
    const long dr=S.w?S.w->dropped.load():0;
    LOGI("cam: %s FPS=%.1f (pior quadro %.1f ms) captura=%.2f ms media / %.2f ms pior, perdidos=%ld",
         S.recording?"GRAVANDO":"sem gravar",S.nTick/S.sumDt,S.maxDt*1000,
         S.nCap?S.sumCap/S.nCap*1000:0.0,S.maxCap*1000,dr-S.droppedLogged);
    S.droppedLogged=dr; S.statStart=now; S.sumDt=S.maxDt=S.sumCap=S.maxCap=0; S.nTick=S.nCap=0;
  }
  if(!S.recording) return;
  if(S.warmup>0){ --S.warmup; return; }
  if(g_fpsCap>0 && S.lastCapture>=0 && now-S.lastCapture<1.0/g_fpsCap-0.002) return;
  auto& a=S.a; void* rt=S.rt.get(); void* tex=S.tex.get();
  if(!rt||!tex){ LOGE("cam: textura perdida (troca de cena?); gravacao encerrada"); stop(false,""); return; }
  const double c0=nowSeconds();
  void* prev=a.call(S.rtGetActive,nullptr);
  bool ok=inv(S.rtSetActive,nullptr,{rt},"RenderTexture.active");
  Rect r{0,0,static_cast<float>(S.fullW),static_cast<float>(S.fullH)}; int zero=0;
  ok=ok&&inv(S.readPixels,tex,{&r,&zero,&zero},"ReadPixels");
  inv(S.rtSetActive,nullptr,{prev},"RenderTexture.active");
  const uint8_t* data=nullptr;
  if(ok){
    if(S.writable) data=static_cast<const uint8_t*>(S.writable(tex,0));
    else if(auto* arr=static_cast<Array*>(a.call(S.getRaw,tex)))
      if(arr->max_length>=static_cast<uintptr_t>(S.fullW)*S.fullH*4) data=reinterpret_cast<const uint8_t*>(&arr->items[0]);
  }
  if(!data){
    if(++S.failStreak>=30){ LOGE("cam: leitura da imagem falhando; gravacao encerrada"); stop(false,""); }
    return;
  }
  S.failStreak=0;
  auto* W=S.w; std::vector<uint8_t>* buf=nullptr;
  { std::lock_guard<std::mutex> lk(W->m); if(!W->pool.empty()){ buf=W->pool.back(); W->pool.pop_back(); } }
  if(!buf){ ++W->dropped; }
  else {
    std::memcpy(buf->data(),data,buf->size());
    const int64_t pts=static_cast<int64_t>((now-S.t0)*1e6);
    { std::lock_guard<std::mutex> lk(W->m); W->q.push_back({buf,pts}); }
    W->cv.notify_one();
    S.frameTimes.push_back(now-trk.blockStart); S.frameShot.push_back(shotIndex);
  }
  S.lastCapture=now;
  const double cost=nowSeconds()-c0; S.sumCap+=cost; S.maxCap=std::max(S.maxCap,cost); ++S.nCap;
}

} // namespace cam
