// Eleven Table Tennis / Quest 3 - v0.6.6: rastreio da bola, planilha por bloco (CSV + Google Drive); alvos A/B da v0.5.0
// Native Scotland2 mod: runs at late_load, when Unity IL2CPP has initialized.
// Only limits launches when the BH30C0 preset is the sole active saved shot.
// IL2CPP runtime_invoke: value-type params point to value storage (e.g. &Vec3),
 // reference-type params point directly to Il2CppObject (not &objPtr).
#include <android/log.h>
#include <dlfcn.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <chrono>
#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <cstdarg>
#include <initializer_list>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sys/stat.h>
#include <dirent.h>
#include <mutex>
#ifdef ELEVEN_CAM
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaMuxer.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <unistd.h>
#include <thread>
#include <condition_variable>
#include <deque>
#include <atomic>
#define MOD_VER "0.7.1-cam"
#else
#define MOD_VER "0.7.2"
#endif
#include "dobby.h"
#include "scotland2/shared/modloader.h"

static constexpr const char* TAG = "ElevenTargets";
static CModInfo info{"eleven-quest-targets", MOD_VER, 0};
#define MOD_EXTERN_FUNC extern "C" __attribute__((visibility("default")))
// v0.6.2: cada mensagem vai para o Logcat E para um arquivo no proprio Quest
// (ElevenTraining/log_mod.txt), porque o buffer do Logcat e sobrescrito rapido.
static char g_logPath[256]="";
static std::FILE* g_logFile=nullptr;
static long g_logBytes=0;
static std::mutex g_logMutex; // v0.7.0-cam: a thread do video tambem escreve no log
__attribute__((format(printf,2,3)))
static void modLog(int prio,const char* fmt,...){
  char msg[1024];
  va_list ap; va_start(ap,fmt); std::vsnprintf(msg,sizeof(msg),fmt,ap); va_end(ap);
  __android_log_print(prio,TAG,"%s",msg);
  std::lock_guard<std::mutex> lock(g_logMutex);
  if(!g_logPath[0]) return;
  if(!g_logFile){
    g_logFile=std::fopen(g_logPath,"a");
    if(!g_logFile){ g_logPath[0]=0; return; }
    std::fseek(g_logFile,0,SEEK_END); g_logBytes=std::ftell(g_logFile);
  }
  if(g_logBytes>4*1024*1024){ // gira em 4 MB: guarda o anterior como log_mod_antigo.txt
    std::fclose(g_logFile);
    std::string old=std::string(g_logPath); std::string prev=old.substr(0,old.size()-4)+"_antigo.txt";
    std::rename(old.c_str(),prev.c_str());
    g_logFile=std::fopen(g_logPath,"w"); g_logBytes=0;
    if(!g_logFile){ g_logPath[0]=0; return; }
  }
  std::time_t t=std::time(nullptr); std::tm tmv{}; localtime_r(&t,&tmv);
  char ts[32]; std::strftime(ts,sizeof(ts),"%Y-%m-%d %H:%M:%S",&tmv);
  int n=std::fprintf(g_logFile,"%s %s %s\n",ts,prio==ANDROID_LOG_ERROR?"E":"I",msg);
  if(n>0) g_logBytes+=n;
  std::fflush(g_logFile);
}
#define LOGI(...) modLog(ANDROID_LOG_INFO, __VA_ARGS__)
#define LOGE(...) modLog(ANDROID_LOG_ERROR, __VA_ARGS__)

namespace {
struct Vec3 { float x, y, z; };
struct Color { float r, g, b, a; };
struct Quaternion { float x, y, z, w; };
// Rotate a physical displacement, without applying Transform.localScale.
// This matches the PC mod's unscaled holder: position=table.position,
// rotation=table.rotation, localScale=Vector3.one.
static Vec3 rotateByQuaternion(const Quaternion& q, const Vec3& v) {
  const Vec3 t{
    2.0f * (q.y * v.z - q.z * v.y),
    2.0f * (q.z * v.x - q.x * v.z),
    2.0f * (q.x * v.y - q.y * v.x)
  };
  return Vec3{
    v.x + q.w * t.x + (q.y * t.z - q.z * t.y),
    v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
    v.z + q.w * t.z + (q.x * t.y - q.y * t.x)
  };
}
struct Obj { void* klass; void* monitor; };
struct Array { Obj object; void* bounds; uintptr_t max_length; void* items[1]; };
using DomainGet=void*(*)();
using GetAssemblies=void**(*)(void*, size_t*);
using AssemblyGetImage=void*(*)(void*);
using ImageGetName=const char*(*)(void*);
using ClassFromName=void*(*)(void*, const char*,const char*);
using ClassGetMethod=void*(*)(void*,const char*,int);
using ClassGetType=const void*(*)(void*);
using TypeGetObject=void*(*)(const void*);
using RuntimeInvoke=void*(*)(const void*,void*,void**,void**);
using ObjUnbox=void*(*)(void*);
using StringNew=void*(*)(const char*);

struct Api {
  void* handle{};
  DomainGet domain_get{};
  GetAssemblies get_assemblies{};
  AssemblyGetImage assembly_get_image{};
  ImageGetName image_get_name{};
  ClassFromName class_from_name{};
  ClassGetMethod class_get_method{};
  ClassGetType class_get_type{};
  TypeGetObject type_get_object{};
  RuntimeInvoke invoke{};
  ObjUnbox unbox{};
  StringNew str_new{};
  template<class T> bool symbol(T& p, const char* name) {
    p=reinterpret_cast<T>(dlsym(handle,name));
    if (!p) LOGE("Faltando IL2CPP: %s",name);
    return p!=nullptr;
  }
  bool init() {
    handle=dlopen("libil2cpp.so",RTLD_NOW|RTLD_NOLOAD);
    if (!handle) { LOGE("libil2cpp.so indisponivel: %s", dlerror()); return false; }
    return symbol(domain_get,"il2cpp_domain_get") &&
      symbol(get_assemblies,"il2cpp_domain_get_assemblies") &&
      symbol(assembly_get_image,"il2cpp_assembly_get_image") &&
      symbol(image_get_name,"il2cpp_image_get_name") &&
      symbol(class_from_name,"il2cpp_class_from_name") &&
      symbol(class_get_method,"il2cpp_class_get_method_from_name") &&
      symbol(class_get_type,"il2cpp_class_get_type") &&
      symbol(type_get_object,"il2cpp_type_get_object") &&
      symbol(invoke,"il2cpp_runtime_invoke") &&
      symbol(unbox,"il2cpp_object_unbox") &&
      symbol(str_new,"il2cpp_string_new");
  }
  void* klass(const char* imageName,const char* ns,const char* name) const {
    size_t count=0; void* dom=domain_get();
    if (!dom) return nullptr;
    auto assemblies=get_assemblies(dom,&count);
    for (size_t i=0;assemblies && i<count;++i) {
      auto image=assembly_get_image(assemblies[i]);
      if (!image) continue;
      auto actual=image_get_name(image);
      // Image name normally includes .dll
      if (actual && (std::strcmp(actual,imageName)==0))
        return class_from_name(image,ns,name);
    }
    return nullptr;
  }
  void* method(void* cl,const char* name,int argc) const {
    return cl?class_get_method(cl,name,argc):nullptr;
  }
  void* call(void* m,void* instance,void** args=nullptr) const {
    if (!m) return nullptr;
    void* ex=nullptr;
    void* result=invoke(m,instance,args,&ex);
    if (ex) { LOGE("Excecao gerenciada ao invocar metodo Unity/IL2CPP"); return nullptr; }
    return result;
  }
};

static void* call1(Api& api, void* method, void* owner,void* a) {
  void* args[]={a}; return api.call(method,owner,args);
}
static bool write1(Api& api,void* method,void* owner,void* arg) {
  if (!method || !owner) return false;
  void* ex=nullptr; void* args[]={arg}; api.invoke(method,owner,args,&ex);
  if (ex) { LOGE("Excecao Unity ajustando componente");return false; }
  return true;
}
// Read Unity Il2CppString safely when comparing known ASCII scene names.
static bool unityStringEquals(void* str, const char* ascii) {
  if (!str || !ascii) return false;
  const auto* length=reinterpret_cast<const int32_t*>(
      reinterpret_cast<const uint8_t*>(str)+sizeof(Obj));
  size_t expected=std::strlen(ascii);
  if (*length < 0 || static_cast<size_t>(*length) != expected) return false;
  const auto* chars=reinterpret_cast<const uint16_t*>(
      reinterpret_cast<const uint8_t*>(str)+sizeof(Obj)+4);
  for(size_t i=0;i<expected;++i)
    if(chars[i] != static_cast<uint16_t>(static_cast<unsigned char>(ascii[i]))) return false;
  return true;
}

struct TableSurface {
  void* gameObject{};
  void* transform{};
  void* tableTransform{};
  void* tableGameObject{};
};

// Name a Unity object in the log, keeping the candidate-chain inspectable.
static std::string unityNameAscii(void* str) {
  if (!str) return "<null>";
  const auto* length=reinterpret_cast<const int32_t*>(
       reinterpret_cast<const uint8_t*>(str)+sizeof(Obj));
  if (*length<0 || *length>160) return "<invalid-name>";
  const auto* chars=reinterpret_cast<const uint16_t*>(
       reinterpret_cast<const uint8_t*>(str)+sizeof(Obj)+4);
  std::string result; result.reserve(*length);
  for (int i=0;i<*length;++i)
    result.push_back(chars[i]>=32 && chars[i]<127 ? static_cast<char>(chars[i]) : '?');
  return result;
}
static bool isGameTableName(const std::string& name) {
  // Tolerate runtime clones, without confusing unrelated named objects.
  return name=="GameTable" || name=="GameTable(Clone)" ||
         name=="GameTable (Clone)";
}
static bool getWorldPosition(Api& api,void* tr,void* getPosition,Vec3& out) {
  if (!tr || !getPosition) return false;
  auto boxed=api.call(getPosition,tr);
  if (!boxed) return false;
  std::memcpy(&out,api.unbox(boxed),sizeof(out));
  return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

static TableSurface getTableSurface(Api& api, void* goClass,void* objectClass,
                                     void* transformClass,void* componentClass) {
  TableSurface result{};
  auto resources=api.klass("UnityEngine.CoreModule.dll","UnityEngine","Resources");
  auto getAll=api.method(resources,"FindObjectsOfTypeAll",1);
  auto getName=api.method(objectClass,"get_name",0);
  auto getTransform=api.method(goClass,"get_transform",0);
  auto getParent=api.method(transformClass,"get_parent",0);
  auto getGameObject=api.method(componentClass,"get_gameObject",0);
  auto getPosition=api.method(transformClass,"get_position",0);
  auto getActive=api.method(goClass,"get_activeInHierarchy",0);
  if (!getAll || !getName || !getTransform || !getParent || !getGameObject) {
    LOGE("Nao foi possivel enumerar SurfaceSpace e hierarquia da mesa");
    return result;
  }
  void* goType=api.type_get_object(api.class_get_type(goClass));
  auto arr=reinterpret_cast<Array*>(call1(api,getAll,nullptr,goType));
  if (!arr || arr->max_length>100000) {
    LOGE("Lista de GameObjects indisponivel/invalida");
    return result;
  }
  LOGI("Enumerando SurfaceSpaces e ancestrais; nao exige GameTable como pai direto");
  int matches=0;
  // Use the original known-working reference when there is only one candidate.
  for(uintptr_t i=0;i<arr->max_length;++i) {
    void* candidate=arr->items[i];
    if (!candidate || !unityStringEquals(api.call(getName,candidate),
                                          "TableSurfaceSpace_forTargets")) continue;
    ++matches;
    void* surfaceTransform=api.call(getTransform,candidate);
    if (!surfaceTransform) continue;
    TableSurface current{candidate,surfaceTransform,nullptr,nullptr};
    void* tr=api.call(getParent,surfaceTransform);
    if (tr) current.tableTransform=tr; // Fallback: nearest parent follows VR table movement.
    std::string path;
    for(int depth=1;tr && depth<=16;++depth) {
      std::string n=unityNameAscii(api.call(getName,tr));
      if (!path.empty()) path += " < ";
      path += n;
      if (isGameTableName(n)) {
        void* parentGo=api.call(getGameObject,tr);
        bool active=true;
        if (getActive && parentGo) {
          void* box=api.call(getActive,parentGo);
          if (box) active=(*reinterpret_cast<uint8_t*>(api.unbox(box)) != 0);
        }
        LOGI("Candidato %d: GameTable ancestral no nivel %d; ativo=%s",
             matches,depth,active?"sim":"nao");
        if (active && parentGo) {
          current.tableTransform=tr;
          current.tableGameObject=parentGo;
          LOGI("Candidato %d: cadeia=%s",matches,path.c_str());
          return current;
        }
      }
      tr=api.call(getParent,tr);
    }
    LOGI("Candidato %d: cadeia de pais=%s",matches,path.c_str());
    if (!result.transform) result=current;
  }
  if (!result.transform) {
    LOGE("TableSurfaceSpace_forTargets nao encontrada");
    return result;
  }
  LOGI("SurfaceSpace encontrada (%d candidatos), sem GameTable ancestral confirmado",matches);

  // In the Quest scene the table can have its own transform hierarchy.
  // Try to find a nearby *active* GameTable by name; never make it mandatory.
  Vec3 surfacePos{};
  bool haveSurfacePos=getWorldPosition(api,result.transform,getPosition,surfacePos);
  float bestDist2=1.0e20f;
  int tables=0;
  for(uintptr_t i=0;i<arr->max_length;++i) {
    void* candidate=arr->items[i]; if (!candidate) continue;
    auto name=unityNameAscii(api.call(getName,candidate));
    if (!isGameTableName(name)) continue;
    ++tables;
    void* tr=api.call(getTransform,candidate);
    Vec3 p{};
    if (!getWorldPosition(api,tr,getPosition,p) || !haveSurfacePos) continue;
    bool active=true;
    if (getActive) {
      auto box=api.call(getActive,candidate);
      if (box) active=(*reinterpret_cast<uint8_t*>(api.unbox(box)) != 0);
    }
    float dx=p.x-surfacePos.x,dy=p.y-surfacePos.y,dz=p.z-surfacePos.z;
    float dist2=dx*dx+dy*dy+dz*dz;
    LOGI("GameTable avulsa: dist=%.3f m, ativo=%s",
          std::sqrt(dist2),active?"sim":"nao");
    if (active && dist2<bestDist2 && dist2<16.0f) {
      bestDist2=dist2;
      result.tableGameObject=candidate;
      result.tableTransform=tr;
    }
  }
  if (result.tableGameObject)
    LOGI("Usando GameTable ativa proxima da SurfaceSpace (dist=%.3f m)",
         std::sqrt(bestDist2));
  else
    LOGI("Sem GameTable proxima (%d candidatas); manter SurfaceSpace original sem bloquear criacao",tables);
  return result;
}

// Renderer.bounds supplies an axis-aligned world-space bounding box. Use the
// actual tabletop mesh(es) to find its physical top Y and horizontal center.
// We deliberately exclude tall net/leg meshes and narrow lines. If the game
// uses a custom renderer without suitable bounds, the original PC reference
// coordinates are used instead; no arbitrary fixed height is added.
struct Bounds { Vec3 center; Vec3 extents; };
struct TableGeometry {
  bool found=false;
  bool fullCenter=false;
  Vec3 center{};
  float topY=0.f;
  int parts=0;
};

static TableGeometry findTableGeometry(Api& api,void* tableGO,void* goClass,
                                        void* rendererClass) {
  TableGeometry geom{};
  if(!tableGO) return geom;
  auto children=api.method(goClass,"GetComponentsInChildren",2);
  auto getBounds=api.method(rendererClass,"get_bounds",0);
  if(!children||!getBounds){
    LOGI("Sem acesso a Renderer.bounds; usando a referencia do mod PC");
    return geom;
  }
  void* rendererType=api.type_get_object(api.class_get_type(rendererClass));
  bool includeInactive=false;
  void* args[]={rendererType,&includeInactive};
  auto list=reinterpret_cast<Array*>(api.call(children,tableGO,args));
  if(!list||list->max_length>5000){
    LOGI("Sem lista de Renderers de GameTable; usando referencia do mod PC");
    return geom;
  }
  struct Part { Vec3 center; float top; float area; };
  std::vector<Part> flat;
  for(uintptr_t i=0;i<list->max_length;++i){
    void* rend=list->items[i]; if(!rend)continue;
    void* boxed=api.call(getBounds,rend);
    if(!boxed)continue;
    Bounds b{};
    std::memcpy(&b,api.unbox(boxed),sizeof(b));
    const float sx=2.f*b.extents.x, sy=2.f*b.extents.y, sz=2.f*b.extents.z;
    const float area=sx*sz;
    if(!std::isfinite(area)||!std::isfinite(b.center.y)||
       !std::isfinite(sy)||sx<0.65f||sz<0.65f||
       sy>0.14f||area<0.85f||area>16.0f) continue;
    const float top=b.center.y+b.extents.y;
    flat.push_back({b.center,top,area});
    LOGI("Tampo candidato: centro=(%.3f,%.3f,%.3f), dim=(%.3f,%.3f,%.3f)",
         b.center.x,b.center.y,b.center.z,sx,sy,sz);
  }
  if(flat.empty()){
    LOGI("Nenhum Renderer plano compativel: usando origem SurfaceSpace do PC");
    return geom;
  }
  float top=-10000.f;
  for(const auto& p:flat)if(p.top>top)top=p.top;
  float sum=0.f;
  Vec3 center{0,0,0};
  int parts=0;
  float biggest=0;
  for(const auto& p:flat){
    if(std::fabs(p.top-top)>0.045f)continue;
    sum+=p.area;
    center.x+=p.center.x*p.area;
    center.z+=p.center.z*p.area;
    ++parts;
    if(p.area>biggest)biggest=p.area;
  }
  if(parts==0||sum<=0) return geom;
  center.x/=sum;
  center.z/=sum;
  center.y=top;
  geom.found=true;
  geom.fullCenter=(parts>=2 || biggest>2.8f);
  geom.center=center;
  geom.topY=top;
  geom.parts=parts;
  LOGI("Top real por Renderer.bounds: Y=%.3f; centro XZ=(%.3f,%.3f); partes=%d; centro valido=%s",
       top,center.x,center.z,parts,geom.fullCenter?"sim":"nao");
  return geom;
}

// ============================================================================
// v0.6.0: suporte comum (APIs IL2CPP opcionais, config.txt, quadro da mesa).
// ============================================================================
using GcNew=uint32_t(*)(void*,bool);
using GcGet=void*(*)(uint32_t);
using GcFree=void(*)(uint32_t);
using ClassGetMethods=void*(*)(void*,void**);
using MethodGetName=const char*(*)(void*);
using MethodGetParamCount=uint32_t(*)(void*);
using MethodGetParam=const void*(*)(void*,uint32_t);
using TypeGetName=char*(*)(const void*);
using ImageGetClassCount=size_t(*)(void*);
using ImageGetClass=void*(*)(void*,size_t);
using ClassGetName=const char*(*)(void*);
using ClassGetNamespace=const char*(*)(void*);
using Il2CppFree=void(*)(void*);

struct ApiExtra {
  bool ready=false;
  GcNew gc_new{}; GcGet gc_get{}; GcFree gc_free{};
  ClassGetMethods class_get_methods{}; MethodGetName method_get_name{};
  MethodGetParamCount method_param_count{}; MethodGetParam method_get_param{};
  TypeGetName type_get_name{};
  ImageGetClassCount image_class_count{}; ImageGetClass image_get_class{};
  ClassGetName class_get_name{}; ClassGetNamespace class_get_namespace{};
  Il2CppFree il2cpp_free{};
  bool init(void* h) {
    if(ready) return true;
    if(!h) return false;
    auto sym=[h](const char* n){ return dlsym(h,n); };
    gc_new=reinterpret_cast<GcNew>(sym("il2cpp_gchandle_new"));
    gc_get=reinterpret_cast<GcGet>(sym("il2cpp_gchandle_get_target"));
    gc_free=reinterpret_cast<GcFree>(sym("il2cpp_gchandle_free"));
    class_get_methods=reinterpret_cast<ClassGetMethods>(sym("il2cpp_class_get_methods"));
    method_get_name=reinterpret_cast<MethodGetName>(sym("il2cpp_method_get_name"));
    method_param_count=reinterpret_cast<MethodGetParamCount>(sym("il2cpp_method_get_param_count"));
    method_get_param=reinterpret_cast<MethodGetParam>(sym("il2cpp_method_get_param"));
    type_get_name=reinterpret_cast<TypeGetName>(sym("il2cpp_type_get_name"));
    image_class_count=reinterpret_cast<ImageGetClassCount>(sym("il2cpp_image_get_class_count"));
    image_get_class=reinterpret_cast<ImageGetClass>(sym("il2cpp_image_get_class"));
    class_get_name=reinterpret_cast<ClassGetName>(sym("il2cpp_class_get_name"));
    class_get_namespace=reinterpret_cast<ClassGetNamespace>(sym("il2cpp_class_get_namespace"));
    il2cpp_free=reinterpret_cast<Il2CppFree>(sym("il2cpp_free"));
    ready=(gc_new&&gc_get&&gc_free);
    if(!ready) LOGE("v0.6.0: gchandle IL2CPP indisponivel; rastreio da bola desligado");
    return ready;
  }
};
static ApiExtra X;

// Objeto Unity "segurado" para o coletor de lixo nao liberar o ponteiro.
struct Pinned {
  uint32_t h=0;
  void set(void* obj){ reset(); if(obj && X.ready) h=X.gc_new(obj,false); }
  void* get() const { return (h && X.ready) ? X.gc_get(h) : nullptr; }
  void reset(){ if(h && X.ready) X.gc_free(h); h=0; }
};

// Escolhe o overload exato pelo tipo dos parametros (ex.: Put(string,string)).
static void* findMethodTyped(void* klass,const char* name,
                             std::initializer_list<const char*> params) {
  if(!klass || !X.class_get_methods || !X.method_get_name ||
     !X.method_param_count || !X.method_get_param || !X.type_get_name) return nullptr;
  void* iter=nullptr;
  while(void* m=X.class_get_methods(klass,&iter)) {
    const char* n=X.method_get_name(m);
    if(!n || std::strcmp(n,name)!=0) continue;
    if(X.method_param_count(m)!=params.size()) continue;
    bool ok=true; uint32_t i=0;
    for(const char* want:params){
      char* got=X.type_get_name(X.method_get_param(m,i++));
      if(!got || std::strcmp(got,want)!=0) ok=false;
      // v0.6.1: memoria do IL2CPP vem do alocador do Unity; liberar com
      // std::free derrubava o jogo ao abrir. Usa il2cpp_free (ou nao libera).
      if(got && X.il2cpp_free) X.il2cpp_free(got);
      if(!ok) break;
    }
    if(ok) return m;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// config.txt no Quest:
//   /sdcard/Android/data/quest.eleven.forfunlabs/files/ElevenTraining/config.txt
// ---------------------------------------------------------------------------
struct Config {
  std::string url;
  std::string token;
  std::string participante="P00";
  bool canhoto=false;
  bool qualquerExercicio=true; // v0.6.4: o Eleven nao grava a selecao no JSON na hora
  int bolas=30;          // v0.6.8: bolas por bloco (config.txt: bolas=30)
  double intervaloS=0;   // v0.6.8: segundos entre lancamentos; 0 = intervalo da propria maquina
};
static Config g_cfg;
static std::string g_dataDir;

static std::string trimStr(const std::string& s){
  size_t a=0,b=s.size();
  while(a<b && (s[a]==' '||s[a]=='\t'||s[a]=='\r'||s[a]=='\n')) ++a;
  while(b>a && (s[b-1]==' '||s[b-1]=='\t'||s[b-1]=='\r'||s[b-1]=='\n')) --b;
  return s.substr(a,b-a);
}
static bool makeDirs(const std::string& path){
  std::string cur;
  for(size_t i=0;i<=path.size();++i){
    if(i==path.size() || path[i]=='/'){
      if(!cur.empty()) ::mkdir(cur.c_str(),0775);
    }
    if(i<path.size()) cur.push_back(path[i]);
  }
  struct stat st{};
  return ::stat(path.c_str(),&st)==0 && S_ISDIR(st.st_mode);
}

static bool writeText(const std::string& path,const std::string& text){
  std::ofstream f(path,std::ios::binary|std::ios::trunc);
  if(!f) return false;
  f<<text;
  return static_cast<bool>(f);
}
static std::string readText(const std::string& path){
  std::ifstream f(path,std::ios::binary);
  if(!f) return {};
  return std::string((std::istreambuf_iterator<char>(f)),std::istreambuf_iterator<char>());
}
#ifdef ELEVEN_CAM
namespace cam {
static void parseOption(const std::string& k,const std::string& v);
static void start();
static void stop(bool keep,const std::string& id);
static void tick(int shotIndex);
}
#endif
static void parseConfig(const std::string& text){
  size_t pos=0;
  while(pos<text.size()){
    size_t end=text.find('\n',pos); if(end==std::string::npos) end=text.size();
    std::string line=trimStr(text.substr(pos,end-pos)); pos=end+1;
    if(line.empty()||line[0]=='#') continue;
    size_t eq=line.find('='); if(eq==std::string::npos) continue;
    std::string k=trimStr(line.substr(0,eq)), v=trimStr(line.substr(eq+1));
    for(auto& ch:k) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if(k=="url") g_cfg.url=v;
    else if(k=="token") g_cfg.token=v;
    else if(k=="participante" && !v.empty()) g_cfg.participante=v;
    else if(k=="mao") g_cfg.canhoto=(v=="canhoto"||v=="Canhoto"||v=="CANHOTO");
    else if(k=="exercicio") g_cfg.qualquerExercicio=!(v=="bh30"||v=="BH30"||v=="BH30C0");
    else if(k=="bolas"){ int b=std::atoi(v.c_str()); if(b>=1&&b<=200) g_cfg.bolas=b; }
    else if(k=="intervalo"||k=="intervalo_s"){
      std::string s=v; for(auto& ch:s) if(ch==',') ch='.';
      double d=std::strtod(s.c_str(),nullptr);
      if(d==0) g_cfg.intervaloS=0; else if(d>=1.0&&d<=30.0) g_cfg.intervaloS=d;
    }
#ifdef ELEVEN_CAM
    else cam::parseOption(k,v);
#endif
  }
}
static const char* kConfigTemplate =
  "# Eleven Quest Training - configuracao (v0.6.0)\n"
  "# Cole aqui o endereco do App da Web do Google Apps Script (termina em /exec)\n"
  "url=\n"
  "# Mesmo codigo escrito em TOKEN no script do Google\n"
  "token=\n"
  "# Identificacao do participante (vai no nome da planilha)\n"
  "participante=P01\n"
  "# destro ou canhoto (canhoto espelha os alvos A e B)\n"
  "mao=destro\n"
  "# Bolas por bloco\n"
  "bolas=30\n"
  "# Segundos entre um lancamento e o proximo (ex.: 2,5). 0 = usa o intervalo da maquina\n"
  "intervalo=0\n"
  "# qualquer = 15 s + 30 bolas + planilha em qualquer exercicio da Ball Machine\n"
  "# bh30 = so quando o JSON marcar o Backhand 30 Bolas como ativo\n"
  "exercicio=qualquer\n";

// v0.6.3: a pasta de dados e criada pelo PROPRIO jogo (ElevenDados). Pastas
// criadas pelo ADB (ex.: ElevenTraining) ficam com outro dono e o jogo nao
// consegue gravar nelas. O config.txt pode ficar em qualquer uma das duas.
static bool canWriteIn(const std::string& dir){
  const std::string probe=dir+"/.teste_escrita";
  if(!writeText(probe,"ok")) return false;
  std::remove(probe.c_str());
  return true;
}
static void loadConfig(){
  static const char* bases[]={
    "/sdcard/Android/data/quest.eleven.forfunlabs/files",
    "/storage/emulated/0/Android/data/quest.eleven.forfunlabs/files"
  };
  std::string cfgPath, report;
  for(const char* b:bases){
    for(const char* sub:{"/ElevenDados","/ElevenTraining"}){
      const std::string d=std::string(b)+sub;
      makeDirs(d);
      const bool ok=canWriteIn(d);
      report+=d+(ok?" (grava) | ":" (sem escrita) | ");
      if(ok && g_dataDir.empty()) g_dataDir=d;
    }
  }
  for(const char* b:bases){
    for(const char* sub:{"/ElevenDados/config.txt","/ElevenTraining/config.txt"}){
      const std::string c=std::string(b)+sub;
      if(cfgPath.empty() && !readText(c).empty()) cfgPath=c;
    }
  }
  if(!g_dataDir.empty()){
    std::snprintf(g_logPath,sizeof(g_logPath),"%s/log_mod.txt",g_dataDir.c_str());
    LOGI("===== Eleven Quest Training v0.6.6 iniciado =====");
    makeDirs(g_dataDir+"/pendentes");
    makeDirs(g_dataDir+"/enviados");
    makeDirs(g_dataDir+"/csv");
  }
  LOGI("v0.6.3: pastas: %s",report.c_str());
  if(g_dataDir.empty())
    LOGE("v0.6.3: NENHUMA pasta gravavel; planilhas desligadas (so Logcat)");
  if(cfgPath.empty()){
    if(!g_dataDir.empty()){
      writeText(g_dataDir+"/config.txt",kConfigTemplate);
      LOGE("v0.6.3: config.txt nao encontrado; modelo criado em %s/config.txt",g_dataDir.c_str());
    }
  } else {
    parseConfig(readText(cfgPath));
  }
  LOGI("v0.6.4: config=%s participante=%s mao=%s exercicio=%s url=%s token=%s dados=%s",
       cfgPath.empty()?"NAO ENCONTRADO":cfgPath.c_str(),
       g_cfg.participante.c_str(),g_cfg.canhoto?"canhoto":"destro",
       g_cfg.qualquerExercicio?"qualquer":"bh30",
       g_cfg.url.empty()?"VAZIA (so CSV local)":"ok",
       g_cfg.token.empty()?"vazio":"ok",
       g_dataDir.empty()?"NENHUMA":g_dataDir.c_str());
  LOGI("v0.6.8: bolas por bloco=%d; intervalo=%s",g_cfg.bolas,
       g_cfg.intervaloS>0?(std::to_string(g_cfg.intervaloS)+" s (lancado pelo mod)").c_str():"da maquina");
}

// Referencia da mesa para o rastreio: uma placa de alvo, filha da mesa, cuja
// posicao local e conhecida. Se a mesa for recentralizada, a ancora acompanha.
struct TableFrame {
  bool valid=false;
  Pinned plate;        // Transform da placa externa do primeiro alvo
  Vec3 plateLocal{};   // posicao dela no referencial da mesa (m)
  Vec3 anchor{};       // centro do tampo (m, mundo)
  Quaternion q{0,0,0,1};
};
static TableFrame g_frame;

static void createTargets() {
  Api a;
  if (!a.init()) return;
  LOGI("API IL2CPP inicializada; procurando classes Unity...");
  auto gameObject=a.klass("UnityEngine.CoreModule.dll","UnityEngine","GameObject");
  auto transform=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Transform");
  auto object=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Object");
  auto component=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Component");
  auto renderer=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Renderer");
  auto material=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Material");
  auto collider=a.klass("UnityEngine.PhysicsModule.dll","UnityEngine","Collider");
  if (!gameObject||!transform||!object||!component||!renderer||!material) {
    LOGE("Classes basicas Unity nao disponiveis: alvos nao criados");return;
  }
  LOGI("Classes Unity resolvidas. Buscando metodos...");
  auto createPrimitive=a.method(gameObject,"CreatePrimitive",1);
  auto getTransform=a.method(gameObject,"get_transform",0);
  auto setName=a.method(object,"set_name",1);
  auto setPosition=a.method(transform,"set_position",1);
  auto setScale=a.method(transform,"set_localScale",1);
  auto getRotation=a.method(transform,"get_rotation",0);
  auto setRotation=a.method(transform,"set_rotation",1);
  auto getPosition=a.method(transform,"get_position",0);
  auto setParent=a.method(transform,"SetParent",2);
  auto getComponent=a.method(gameObject,"GetComponent",1);
  auto getMaterial=a.method(renderer,"get_material",0);
  auto setColor=a.method(material,"set_color",1);
  auto setColliderEnabled=a.method(collider,"set_enabled",1);
  auto destroy=a.method(object,"Destroy",1);
  auto dontDestroy=a.method(object,"DontDestroyOnLoad",1);
  if(!createPrimitive||!getTransform||!getPosition||!getRotation||!setPosition||!setScale||
     !getComponent||!collider||!setColliderEnabled||!renderer||!getMaterial||!setColor) {
    LOGE("Componentes de desenho ou seguranca do collider nao disponiveis");return;
  }
  LOGI("Metodos Unity resolvidos. Procurando superficie...");
  TableSurface surface=getTableSurface(a,gameObject,object,transform,component);
  if(!surface.transform){
    LOGE("Cancelando: SurfaceSpace nao encontrada");
    return;
  }
  void* surfaceTransform=surface.transform;
  void* tableParent=surface.tableTransform;
  Quaternion q{0,0,0,1};
  Vec3 framePos{0,0,0};
  auto boxedRotation=a.call(getRotation,surfaceTransform);
  if(boxedRotation)std::memcpy(&q,a.unbox(boxedRotation),sizeof(q));
  auto boxedPosition=a.call(getPosition,surfaceTransform);
  if(boxedPosition)std::memcpy(&framePos,a.unbox(boxedPosition),sizeof(framePos));
  LOGI("PC SurfaceSpace world pos=(%.3f,%.3f,%.3f), rot=(%.3f,%.3f,%.3f,%.3f)",
       framePos.x,framePos.y,framePos.z,q.x,q.y,q.z,q.w);
  TableGeometry geometry=findTableGeometry(a,surface.tableGameObject,
                                            gameObject,renderer);
  Vec3 anchor=framePos;
  if(geometry.found){
    // Renderer.bounds is world space. This is the actual observed tabletop Y.
    anchor.y=geometry.topY;
    if(geometry.fullCenter){
      anchor.x=geometry.center.x;
      anchor.z=geometry.center.z;
    }
  }
  LOGI("Ancora final dos alvos=(%.3f,%.3f,%.3f), geometria=%s",
       anchor.x,anchor.y,anchor.z,geometry.found?"tampo real":"SurfaceSpace");
  // ------------------------------------------------------------------------
  // v0.5.0: dois alvos quadrados com centro interno (estilo "mosca" do alvo).
  // Ancora = centro do tampo encontrado pela rotina da v0.2.6 (inalterada).
  // Eixo local +Z aponta para o lado do robo; +X e a direita de quem olha
  // para o robo (mesma convencao dos alvos antigos: xs=-0.46..+0.46, z=+0.86).
  // Mesa oficial: 2,74 m x 1,525 m -> meia-comprimento 1,37; meia-largura 0,7625.
  //   A = diagonal funda (alvo principal)   B = paralela funda
  //   centros a 0,37 m da linha de fundo e 0,40 m da lateral
  //   quadrado externo 25 x 25 cm; quadrado interno 8 x 8 cm
  // ------------------------------------------------------------------------
  constexpr float kHalfLength=1.37f, kHalfWidth=0.7625f;
  constexpr float kFromEndLine=0.37f, kFromSideLine=0.40f;
  constexpr float kOuterSize=0.25f, kInnerSize=0.08f;
  constexpr float kOuterY=0.008f, kInnerY=0.0105f, kThickness=0.002f; // sem z-fighting
  const bool      kRightHanded=!g_cfg.canhoto; // config.txt: mao=canhoto espelha A/B
  constexpr bool  kShowTargetB=true;  // false: mostra so o alvo A
  constexpr float zc=kHalfLength-kFromEndLine;   // 1,00 m a frente do centro
  constexpr float xc=kHalfWidth-kFromSideLine;   // 0,3625 m do eixo central
  // Destro, backhand saindo do lado esquerdo: paralela cai na esquerda (-X),
  // diagonal cruza para a direita (+X).
  const float sideA=kRightHanded? 1.f:-1.f;
  struct TargetSpec { const char* name; float x; Color outer; Color inner; };
  const TargetSpec specs[]={
    {"A_Diagonal", sideA*xc,  Color{1.00f,0.42f,0.10f,1.f}, Color{1.f,1.f,1.f,1.f}},
    {"B_Paralela",-sideA*xc,  Color{0.42f,0.36f,0.95f,1.f}, Color{1.f,1.f,1.f,1.f}},
  };
  const int targetCount=kShowTargetB?2:1;
  void* colliderType=a.type_get_object(a.class_get_type(collider));
  void* rendererType=a.type_get_object(a.class_get_type(renderer));

  // Cria uma placa quadrada fina (Cube), sem collider, alinhada a mesa.
  auto makePlate=[&](const std::string& name,Vec3 local,float size,float height,
                     const Color& color)->void*{
    int primitiveCube=3; // UnityEngine.PrimitiveType.Cube
    void* plate=call1(a,createPrimitive,nullptr,&primitiveCube);
    if(!plate){LOGE("CreatePrimitive falhou: %s",name.c_str());return nullptr;}
    if(setName){
      void* n=a.str_new(name.c_str());
      write1(a,setName,plate,n);
    }
    // CreatePrimitive inclui collider: desligar antes de colocar na mesa,
    // para nao interferir na bola.
    auto hitbox=call1(a,getComponent,plate,colliderType);
    bool disabled=false;
    if(!hitbox || !write1(a,setColliderEnabled,hitbox,&disabled)){
      LOGE("Nao consegui desativar collider de %s; descartando",name.c_str());
      if(destroy){void* arg=plate;call1(a,destroy,nullptr,arg);}
      return nullptr;
    }
    void* plateTransform=a.call(getTransform,plate);
    if(!plateTransform)return nullptr;
    const Vec3 rotated=rotateByQuaternion(q,local);
    Vec3 world{anchor.x+rotated.x,anchor.y+rotated.y,anchor.z+rotated.z};
    if(!write1(a,setPosition,plateTransform,&world)){
      LOGE("Falha ao posicionar %s",name.c_str());return nullptr;
    }
    Vec3 scale{size,height,size}; // Cube tem 1 m de lado: escala = medida em metros
    write1(a,setScale,plateTransform,&scale);
    if(surfaceTransform&&setRotation) write1(a,setRotation,plateTransform,&q);
    void* render=call1(a,getComponent,plate,rendererType);
    void* mat=render?a.call(getMaterial,render):nullptr;
    Color c=color;
    if(!mat || !write1(a,setColor,mat,&c))
      LOGE("Nao consegui definir cor de %s",name.c_str());
    // Segue a mesa quando ela e recentralizada em VR.
    bool parented=false;
    if(tableParent && setParent){
      bool keepWorld=true;
      void* parentArgs[]={tableParent,&keepWorld};
      void* ex=nullptr;
      a.invoke(setParent,plateTransform,parentArgs,&ex);
      parented=(ex==nullptr);
    }
    if(!parented && dontDestroy){call1(a,dontDestroy,nullptr,plate);}
    LOGI("%s: local=(%.3f,%.3f,%.3f) mundo=(%.3f,%.3f,%.3f) lado=%.2f m pai_mesa=%s",
         name.c_str(),local.x,local.y,local.z,world.x,world.y,world.z,size,
         parented?"sim":"nao");
    return plateTransform;
  };

  int created=0;
  for(int i=0;i<targetCount;++i){
    const TargetSpec& t=specs[i];
    LOGI("Criando alvo %s (%d/%d)",t.name,i+1,targetCount);
    const std::string base=std::string("Eleven_Alvo_")+t.name;
    void* outer=makePlate(base+"_Externo",Vec3{t.x,kOuterY,zc},kOuterSize,kThickness,t.outer);
    void* inner=makePlate(base+"_Centro", Vec3{t.x,kInnerY,zc},kInnerSize,kThickness,t.inner);
    if(outer&&inner)++created;
    // v0.6.0: a primeira placa vira a referencia da mesa para o rastreio da bola.
    if(outer && !g_frame.valid && X.init(a.handle)){
      g_frame.plate.set(outer);
      g_frame.plateLocal=Vec3{t.x,kOuterY,zc};
      g_frame.anchor=anchor;
      g_frame.q=q;
      g_frame.valid=true;
    }
  }
  LOGI("Alvos quadrados criados: %d/%d; verificacao visual ainda necessaria",
       created,targetCount);
}

// ============================================================================
// v0.3.2: opt-in countdown and 30-shot limit for the Backhand 30 Bolas preset.
// The *existing* ball launcher is responsible for ball speed, trajectory and
// timing. We never manufacture ball physics or alter the established targets.
// Hook functions must run on the Unity thread: no background Unity API calls.
// ============================================================================
static constexpr int kCountdownSeconds = 15;
static int seriesN(){ return g_cfg.bolas; } // v0.6.8: config.txt bolas=
enum class DrillState : uint8_t { Idle, Countdown, Running, Finished };
enum class PresetSelection : uint8_t { Unavailable, Other, Backhand30 };
using LauncherFn = void (*)(void* self, const void* methodInfo);
using SteadyClock = std::chrono::steady_clock;

struct Segment {
  void* gameObject{};
  void* renderer{}; // Keep the object active; toggle MeshRenderer.enabled instead.
};
struct Drill {
  Api api{};
  DrillState state{DrillState::Idle};
  void* activeLauncher{};
  SteadyClock::time_point startTime{};
  int launches{0};
  int shown{-2};
  int printedSecond{-2};
  Segment segments[2][7]{};
  void* setActive{}; // Fallback only for unusual Unity builds.
  void* setRendererEnabled{};
  bool displayReady{false};
  PresetSelection selection{PresetSelection::Unavailable};
  SteadyClock::time_point lastSelectionPoll{};
  bool selectionLogged{false};
  uint64_t updatesSeen{0};
  uint64_t launchesSeen{0};
  // Camera-relative HUD: avoid depending on the table's world-space view.
  void* cameraMainMethod{};
  void* cameraListMethod{};
  void* cameraStereoMethod{};
  void* cameraGetTransform{};
  void* hudObjectGetTransform{};
  void* hudSetParent{};
  void* hudSetLocalPosition{};
  void* hudSetLocalRotation{};
  void* hudSetLocalScale{};
  SteadyClock::time_point lastHudAttempt{};
  uint32_t hudAttempts{0};
  bool hudBound{false};
  bool displayNeedsRebuild{false}; // v0.6.6: visor destruido ao sair da Ball Machine
  SteadyClock::time_point lastRebuild{};
} ;
static Drill drill;
static LauncherFn originalUpdate = nullptr;
static LauncherFn originalLaunchBall = nullptr;
static LauncherFn originalOnDisable = nullptr;
static LauncherFn originalOnEnable = nullptr;


// Optional test-only path override. Production uses the game's own Android files.
// Never alter this JSON: it is owned and saved by the game's Ball Machine UI.
static const char* settingsTestPath = nullptr;

// Determine whether a JSON key's value is True (the game stores booleans as
// strings). This operates on a bounded snippet, not on arbitrary Unity memory.
static bool boolTrueAt(const std::string& json,size_t keyAt,size_t end) {
  const auto colon=json.find(':',keyAt);
  if(colon==std::string::npos||colon>=end) return false;
  size_t j=colon+1;
  while(j<end && (json[j]==' '||json[j]=='\t'||json[j]=='\n'||json[j]=='\r')) ++j;
  if(j>=end) return false;
  if(json[j]=='"') {
    ++j;
    return j+4<=end && json.compare(j,4,"True")==0 && j+4<end && json[j+4]=='"';
  }
  return j+4<=end && json.compare(j,4,"true")==0 &&
         (j+4==end || json[j+4]==',' || json[j+4]=='}' || json[j+4]==' ');
}

static size_t objectEndAt(const std::string& json,size_t open) {
  if(open>=json.size()||json[open]!='{') return std::string::npos;
  int depth=0;bool quoted=false,escaped=false;
  for(size_t i=open;i<json.size();++i){
    char c=json[i];
    if(quoted) {
      if(escaped) escaped=false;
      else if(c=='\\') escaped=true;
      else if(c=='"') quoted=false;
      continue;
    }
    if(c=='"'){quoted=true;continue;}
    if(c=='{') ++depth;
    if(c=='}' && --depth==0) return i+1;
  }
  return std::string::npos;
}

// Pure parser, covered by host tests. Safety rule: only control the machine
// when exactly ONE preset is active and its stable ID is BH30C0.
static PresetSelection selectionFromJson(const std::string& json) {
  const auto id=json.find("\"BH30C0\"");
  if(id==std::string::npos) return PresetSelection::Other;
  const auto open=json.find('{',id+8);
  if(open==std::string::npos) return PresetSelection::Other;
  const auto end=objectEndAt(json,open);
  if(end==std::string::npos) return PresetSelection::Other;
  const auto activeKey=json.find("\"isActive\"",open);
  if(activeKey==std::string::npos||activeKey>=end||!boolTrueAt(json,activeKey,end))
    return PresetSelection::Other;
  size_t nActive=0,pos=0;
  while((pos=json.find("\"isActive\"",pos))!=std::string::npos) {
    if(boolTrueAt(json,pos,json.size())) ++nActive;
    pos+=10;
  }
  return nActive==1 ? PresetSelection::Backhand30 : PresetSelection::Other;
}

// v0.6.4: diagnostico - quais presets estao marcados como ativos no JSON.
static std::string g_presetInfo;
static std::string presetSummary(const std::string& json){
  std::string list; int n=0; size_t pos=0;
  while((pos=json.find("\"isActive\"",pos))!=std::string::npos){
    if(boolTrueAt(json,pos,json.size())){
      // sobe ate a chave do objeto que contem este isActive
      int depth=0; size_t i=pos; std::string key="?";
      while(i>0){
        --i;
        if(json[i]=='}') ++depth;
        else if(json[i]=='{'){
          if(depth==0){
            size_t q2=json.rfind('"',i); size_t q1=q2==std::string::npos||q2==0?std::string::npos:json.rfind('"',q2-1);
            if(q1!=std::string::npos) key=json.substr(q1+1,q2-q1-1);
            break;
          }
          --depth;
        }
      }
      if(n<8) list+=(n?",":"")+key;
      ++n;
    }
    pos+=10;
  }
  const bool hasBH=json.find("\"BH30C0\"")!=std::string::npos;
  return "ativos="+std::to_string(n)+" ["+list+"] BH30C0="+(hasBH?"existe":"NAO EXISTE")+
         " tamanho="+std::to_string(json.size());
}
static PresetSelection readPresetFromFile(const char** usedPath) {
  static const char* paths[]={
    "/sdcard/Android/data/quest.eleven.forfunlabs/settings/BallLauncherSettings.json",
    "/sdcard/Android/data/quest.eleven.forfunlabs/files/settings/BallLauncherSettings.json",
    "/storage/emulated/0/Android/data/quest.eleven.forfunlabs/settings/BallLauncherSettings.json",
    "/storage/emulated/0/Android/data/quest.eleven.forfunlabs/files/settings/BallLauncherSettings.json"
  };
  if(usedPath) *usedPath=nullptr;
  for(size_t i=0;i<(settingsTestPath?1:4);++i){
    const char* path=settingsTestPath?settingsTestPath:paths[i];
    std::ifstream file(path,std::ios::binary);
    if(!file) continue;
    std::string json((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
    if(usedPath) *usedPath=path;
    if(json.empty() || json.size()>1024*1024){ g_presetInfo="arquivo vazio/grande"; return PresetSelection::Unavailable; }
    g_presetInfo=presetSummary(json);
    return selectionFromJson(json);
  }
  return PresetSelection::Unavailable;
}

static bool drillEnabled();
static const char* selectionName(PresetSelection s) {
  switch(s){
    case PresetSelection::Backhand30: return "Backhand 30 Bolas";
    case PresetSelection::Other: return "outro exercicio";
    default: return "JSON indisponivel";
  }
}
// v0.7.0: B cancela o bloco e o mod fica em espera (bolas normais) ate a maquina
// ser desligada/religada ou B ser apertado de novo (inicia a serie na marra).
static bool g_suppressAuto=false, g_armedByB=false;
static bool drillEnabled(){
  return true; // v0.7.0: a predefinicao e lida na tela (detectPreset30); o JSON nao reflete a escolha
}

// Segments: top, top-left, top-right, middle, bottom-left, bottom-right, bottom.
// These are ordinary non-colliding Unity cubes: the geometry reliably worked
// on Quest for the targets, avoiding extra TMPro/Canvas dependencies.
static constexpr bool sevenSegment[10][7] = {
 {1,1,1,0,1,1,1}, // 0
 {0,0,1,0,0,1,0}, // 1
 {1,0,1,1,1,0,1}, // 2
 {1,0,1,1,0,1,1}, // 3
 {0,1,1,1,0,1,0}, // 4
 {1,1,0,1,0,1,1}, // 5
 {1,1,0,1,1,1,1}, // 6
 {1,0,1,0,0,1,0}, // 7
 {1,1,1,1,1,1,1}, // 8
 {1,1,1,1,0,1,1}  // 9
};

// Keep GameObjects alive and visible to the scene hierarchy. On Quest 3 the
// original display was created successfully but no numbers were seen. Toggling
// Renderer.enabled avoids repeated activation/deactivation of each object.
static void displayValue(int value) {
  if (!drill.displayReady || (!drill.setRendererEnabled && !drill.setActive) ||
      drill.shown == value) return;
  int enabledCount=0;
  int errors=0;
  for(int digit=0;digit<2;++digit){
    int d = (digit==0 ? value/10 : value%10);
    if(value<0) d=-1;
    // Single digit for 0..9; two digits for 10..30.
    if(digit==0 && value>=0 && value<10) d=-1;
    for(int seg=0;seg<7;++seg){
      const Segment& part=drill.segments[digit][seg];
      bool enabled = d>=0 && d<=9 && sevenSegment[d][seg];
      if(enabled) ++enabledCount;
      const bool ok = (drill.setRendererEnabled && part.renderer)
        ? write1(drill.api,drill.setRendererEnabled,part.renderer,&enabled)
        : (drill.setActive && part.gameObject &&
           write1(drill.api,drill.setActive,part.gameObject,&enabled));
      if(!ok) ++errors;
    }
  }
  if(errors==0) drill.shown=value;
  if(errors>=14){
    // v0.6.6: os segmentos foram destruidos junto com a camera (saida da Ball
    // Machine). Recria o visor na proxima vez que o robo estiver ativo.
    drill.displayReady=false; drill.hudBound=false; drill.displayNeedsRebuild=true;
    LOGI("v0.6.6: visor perdido (cena trocada); sera recriado ao voltar");
    return;
  }
  LOGI("Treino v0.4.0: visor valor=%d segmentos_ligados=%d erros=%d modo=%s hud=%s",
       value,enabledCount,errors,drill.setRendererEnabled?"Renderer":"SetActive-fallback",
       drill.hudBound?"camera":"mesa");
}

static void createCountdownDisplay() {
  auto& a = drill.api;
  if(!a.init()){ LOGE("Treino v0.3: IL2CPP indisponivel para visor"); return; }
  auto goClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","GameObject");
  auto trClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Transform");
  auto objClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Object");
  auto componentClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Component");
  auto rendererClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Renderer");
  auto materialClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Material");
  auto colliderClass=a.klass("UnityEngine.PhysicsModule.dll","UnityEngine","Collider");
  auto cameraClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Camera");
  // Camera can be initialized after late_load; binding retries from Update.
  drill.cameraMainMethod=a.method(cameraClass,"get_main",0);
  drill.cameraListMethod=a.method(cameraClass,"get_allCameras",0);
  drill.cameraStereoMethod=a.method(cameraClass,"get_stereoEnabled",0);
  drill.cameraGetTransform=a.method(componentClass,"get_transform",0);
  if(!goClass||!trClass||!objClass||!componentClass||!rendererClass||!materialClass||!colliderClass){
    LOGE("Treino v0.3: classes de visor nao encontradas");return;
  }
  auto primitive=a.method(goClass,"CreatePrimitive",1);
  auto getTransform=a.method(goClass,"get_transform",0);
  auto setPosition=a.method(trClass,"set_position",1);
  auto setRotation=a.method(trClass,"set_rotation",1);
  auto setScale=a.method(trClass,"set_localScale",1);
  auto setParent=a.method(trClass,"SetParent",2);
  auto getPosition=a.method(trClass,"get_position",0);
  drill.hudObjectGetTransform=getTransform;
  drill.hudSetParent=setParent;
  drill.hudSetLocalPosition=a.method(trClass,"set_localPosition",1);
  drill.hudSetLocalRotation=a.method(trClass,"set_localRotation",1);
  drill.hudSetLocalScale=setScale;
  auto getRotation=a.method(trClass,"get_rotation",0);
  auto getComponent=a.method(goClass,"GetComponent",1);
  auto setEnabled=a.method(colliderClass,"set_enabled",1);
  auto getMaterial=a.method(rendererClass,"get_material",0);
  auto setColor=a.method(materialClass,"set_color",1);
  auto destroy=a.method(objClass,"Destroy",1);
  drill.setActive=a.method(goClass,"SetActive",1);
  drill.setRendererEnabled=a.method(rendererClass,"set_enabled",1);
  if(!primitive||!getTransform||!setPosition||!setRotation||!setScale||!getComponent||!setEnabled||!getMaterial||!setColor||(!drill.setRendererEnabled&&!drill.setActive)){
    LOGE("Treino v0.3: metodos do visor faltando; treino sem numeros visuais");return;
  }
  auto surface=getTableSurface(a,goClass,objClass,trClass,componentClass);
  if(!surface.transform){ LOGE("Treino v0.3: mesa nao encontrada para visor"); return; }
  Quaternion q{0,0,0,1}; Vec3 anchor{};
  auto bq=a.call(getRotation,surface.transform);
  auto bp=a.call(getPosition,surface.transform);
  if(bq) std::memcpy(&q,a.unbox(bq),sizeof(q));
  if(bp) std::memcpy(&anchor,a.unbox(bp),sizeof(anchor));
  auto geom=findTableGeometry(a,surface.tableGameObject,goClass,rendererClass);
  if(geom.found){
    anchor.y=geom.topY;
    if(geom.fullCenter){anchor.x=geom.center.x; anchor.z=geom.center.z;}
  }
  // Two 7-segment digits face the player from above the net, floating 40cm.
  // Positions are physical meters relative to the same working table anchor.
  struct SegmentGeom { float x,y; bool horizontal; };
  static constexpr SegmentGeom shapes[7] = {
     {0.00f, 0.12f, true}, {-0.065f, 0.063f, false},
     {0.065f, 0.063f, false}, {0.00f, 0.0f, true},
     {-0.065f, -0.063f, false}, {0.065f, -0.063f, false},
     {0.00f, -0.12f, true}
  };
  void* colliderType=a.type_get_object(a.class_get_type(colliderClass));
  void* rendererType=a.type_get_object(a.class_get_type(rendererClass));
  LOGI("Treino v0.3.3: visor usando %s",drill.setRendererEnabled?"Renderer.enabled":"SetActive-fallback");
  int count=0;
  for(int digit=0;digit<2;++digit){
    for(int seg=0;seg<7;++seg){
      int cube=3; // UnityEngine.PrimitiveType.Cube
      void* obj=call1(a,primitive,nullptr,&cube);
      if(!obj){LOGE("Treino v0.3: falha ao criar segmento %d/%d",digit,seg); continue;}
      // Keep the GameObject active so Unity can keep tracking its Renderer.
      // Disable its Renderer immediately; avoid SetActive(false) on Quest.
      bool enabled=false;
      void* render=rendererType ? call1(a,getComponent,obj,rendererType) : nullptr;
      if(!render || !(drill.setRendererEnabled
             ? write1(a,drill.setRendererEnabled,render,&enabled)
             : write1(a,drill.setActive,obj,&enabled))){
        LOGE("Treino v0.3.3: nao consegui ocultar segmento inicial");
        if(destroy) call1(a,destroy,nullptr,obj);
        continue;
      }
      // In particular, never leave a newly-created cube with a live collider.
      void* collider=call1(a,getComponent,obj,colliderType);
      if(!collider || !write1(a,setEnabled,collider,&enabled)){
        LOGE("Treino v0.3: collider do visor nao desativado; descartando segmento");
        if(destroy) call1(a,destroy,nullptr,obj);
        continue;
      }
      void* tr=a.call(getTransform,obj);
      if(!tr){if(destroy)call1(a,destroy,nullptr,obj);continue;}
      const auto& shape=shapes[seg];
      // Larger/clearer display, 60 cm over the net area (same calibrated
      // SurfaceSpace anchor used by the targets; target coordinates unchanged).
      Vec3 offset{(digit?0.10f:-0.10f)+shape.x,0.60f+shape.y,0.20f};
      Vec3 rot=rotateByQuaternion(q,offset);
      Vec3 pos{anchor.x+rot.x,anchor.y+rot.y,anchor.z+rot.z};
      Vec3 scale=shape.horizontal ? Vec3{0.12f,0.022f,0.012f}
                                  : Vec3{0.022f,0.108f,0.012f};
      bool positioned=write1(a,setPosition,tr,&pos) &&
                      write1(a,setScale,tr,&scale) &&
                      (!setRotation || write1(a,setRotation,tr,&q));
      auto mat=a.call(getMaterial,render);
      Color yellow{1.f,0.91f,0.09f,1.f};
      if(!positioned || !mat || !write1(a,setColor,mat,&yellow)){
        LOGE("Treino v0.3: segmento sem posicao/cor valida; descartando");
        if(destroy) call1(a,destroy,nullptr,obj);
        continue;
      }
      if(surface.tableTransform&&setParent){
        bool keepWorld=true;void* args[]={surface.tableTransform,&keepWorld};
        a.call(setParent,tr,args);
      }
      // Renderer starts hidden; GameObject remains active in the scene.
      drill.segments[digit][seg]={obj,render};
      ++count;
    }
  }
  drill.displayReady=(count==14);
  LOGI("Treino v0.3.3: visor 7 segmentos criado: %d/14; %s",
       count,drill.displayReady?"pronto":"parcial");
}

// Try a headset-relative HUD. This deliberately uses the same 14 cubes and
// seven-segment logic; only their parent/position differs from the table HUD.
// Camera.main is not guaranteed in every VR scene. Prefer a stereo camera from
// Camera.allCameras if available; fall back to Camera.main/first enabled camera.
// All Unity API calls are made from the BallLauncher Update hook (Unity thread).
static bool stereoCamera(Api& a,void* camera) {
  if(!camera || !drill.cameraStereoMethod) return false;
  void* boxed=a.call(drill.cameraStereoMethod,camera);
  return boxed && *static_cast<const uint8_t*>(a.unbox(boxed))!=0;
}
static void* chooseDisplayCamera(Api& a) {
  void* mainCam=drill.cameraMainMethod ? a.call(drill.cameraMainMethod,nullptr) : nullptr;
  void* firstCam=nullptr;
  if(drill.cameraListMethod) {
    auto* all=static_cast<Array*>(a.call(drill.cameraListMethod,nullptr));
    if(all && all->max_length>0 && all->max_length<32) {
      for(uintptr_t i=0;i<all->max_length;++i) {
        void* camera=all->items[i];
        if(!camera) continue;
        if(!firstCam) firstCam=camera;
        if(stereoCamera(a,camera)) return camera;
      }
    }
  }
  return mainCam ? mainCam : firstCam;
}
static void attachDisplayToCamera() {
  if(!drill.displayReady || drill.hudBound) return;
  auto now=SteadyClock::now();
  if(drill.lastHudAttempt!=SteadyClock::time_point{} &&
      now-drill.lastHudAttempt<std::chrono::seconds(1)) return;
  drill.lastHudAttempt=now;
  ++drill.hudAttempts;
  auto& a=drill.api;
  if(!drill.cameraGetTransform || !drill.hudObjectGetTransform ||
     !drill.hudSetParent || !drill.hudSetLocalPosition ||
     !drill.hudSetLocalRotation || !drill.hudSetLocalScale) {
    if(drill.hudAttempts==1) LOGE("Treino v0.3.4: camera/HUD sem metodos IL2CPP; visor antigo mantido");
    return;
  }
  void* camera=chooseDisplayCamera(a);
  void* cameraTr=camera ? a.call(drill.cameraGetTransform,camera) : nullptr;
  if(!cameraTr) {
    if(drill.hudAttempts==1 || drill.hudAttempts%10==0)
      LOGI("Treino v0.3.4: aguardando camera VR (tentativas=%u)",drill.hudAttempts);
    return;
  }
  struct Shape{float x,y;bool horizontal;};
  static constexpr Shape shapes[7]={
      {0.00f,0.12f,true}, {-0.065f,0.063f,false},
      {0.065f,0.063f,false}, {0.00f,0.00f,true},
      {-0.065f,-0.063f,false}, {0.065f,-0.063f,false},
      {0.00f,-0.12f,true}
  };
  // At ~1.4 m ahead and slightly above/right of the player's view.
  // Camera-local coordinates follow headset motion, so the visor remains legible.
  const Quaternion identity{0.f,0.f,0.f,1.f};
  int positioned=0;
  for(int digit=0;digit<2;++digit) {
    for(int seg=0;seg<7;++seg) {
      void* obj=drill.segments[digit][seg].gameObject;
      void* tr=obj ? a.call(drill.hudObjectGetTransform,obj) : nullptr;
      if(!tr) continue;
      // worldPositionStays=false so all following transforms are camera-relative.
      bool keepWorld=false;
      void* args[]={cameraTr,&keepWorld};
      void* ex=nullptr;
      a.invoke(drill.hudSetParent,tr,args,&ex);
      if(ex) {LOGE("Treino v0.3.4: falha ao vincular segmento na camera");continue;}
      const auto& shape=shapes[seg];
      Vec3 local{(digit?0.42f:0.22f)+shape.x,0.18f+shape.y,1.40f};
      Vec3 scale=shape.horizontal ? Vec3{0.12f,0.022f,0.012f}
                                  : Vec3{0.022f,0.108f,0.012f};
      if(write1(a,drill.hudSetLocalPosition,tr,&local) &&
         write1(a,drill.hudSetLocalRotation,tr,(void*)&identity) &&
         write1(a,drill.hudSetLocalScale,tr,&scale)) ++positioned;
    }
  }
  drill.hudBound=(positioned==14);
  LOGI("Treino v0.3.4: HUD camera=%s estereo=%s segmentos=%d/14",
       camera== (drill.cameraMainMethod ? a.call(drill.cameraMainMethod,nullptr) : nullptr)
          ?"principal":"alternativa",
       stereoCamera(a,camera)?"sim":"nao",positioned);
  if(!drill.hudBound) LOGE("Treino v0.3.4: HUD parcial, precisa verificar geometria");
  // Reapply number since rendering parent/positions have changed.
  drill.shown=-2;
  // The HUD is ONLY a startup timer. Never show the remaining ball count.
  if(drill.state==DrillState::Countdown) displayValue(kCountdownSeconds);
  else displayValue(-1);
}

// ============================================================================
// v0.6.0: rastreio da bola, classificacao de cada tentativa e planilha do bloco.
//
// Referencial da planilha (cm), visto de quem joga:
//   origem = canto inferior ESQUERDO da metade do robo, na linha da rede;
//   X = lateral (0 na lateral esquerda, 152,5 na direita);
//   Y = profundidade (0 na rede, 137 na linha de fundo).
//   Bolas validas ficam sempre no primeiro quadrante.
// Alvos: tentativas impares = alvo da direita; pares = alvo da esquerda.
// ============================================================================
static constexpr float kTableHalfW=0.7625f, kTableHalfL=1.37f;
static constexpr float kBallR=0.02f, kNetH=0.1525f, kGravity=9.81f;
static constexpr float kTargetSideCm=40.f, kTargetEndCm=37.f;

enum class ShotResult : uint8_t { Pendente, Acerto, Rede, Longa, Lateral, SemRebatida, Indeterminado };
static const char* resultName(ShotResult r){
  switch(r){
    case ShotResult::Acerto: return "Acerto";
    case ShotResult::Rede: return "Rede";
    case ShotResult::Longa: return "Longa";
    case ShotResult::Lateral: return "Lateral";
    case ShotResult::SemRebatida: return "Sem rebatida";
    case ShotResult::Indeterminado: return "Indeterminado";
    default: return "Pendente";
  }
}
static bool isTotalError(ShotResult r){
  return r==ShotResult::Rede||r==ShotResult::Longa||r==ShotResult::Lateral||r==ShotResult::SemRebatida;
}

struct ShotRecord {
  int index=0;                       // 1..30
  ShotResult result=ShotResult::Pendente;
  float x=NAN,y=NAN;                 // cm: quique valido na mesa do robo
  float xo=NAN,yo=NAN;               // cm: onde cruzou a altura da mesa (bola fora)
  float netH=NAN;                    // cm: altura da bola sobre a mesa ao chegar na rede
  float t=0.f;                       // s desde o inicio do bloco
  // v0.6.6: so tres medidas da trajetoria
  float velMedKmh=NAN;               // velocidade media da raquete ao quique/queda
  float hMax=NAN;                    // cm: altura maxima sobre a mesa
  float xContato=NAN, yContato=NAN, hContato=NAN; // cm: ponto de contato com a raquete
};

struct Candidate {
  Pinned tr;
  void* raw=nullptr;                 // so para comparar identidade nas varreduras
  std::string name;
  bool havePrev=false,haveV=false;
  Vec3 p1{}; Vec3 v{}; double t1=0;
  enum Phase : uint8_t { Idle, Incoming, Outgoing } phase=Idle;
  int shot=-1; double phaseStart=0;
  float maxZ=-10.f; float netY=NAN; float yAtMaxZ=NAN;
  bool descValid=false; Vec3 descP{}; Vec3 descV{}; double descT=0; // ultima amostra descendo
  bool desc0Valid=false; Vec3 desc0P{}; Vec3 desc0V{}; double desc0T=0; // a anterior
  int debugSamples=0;
  // v0.6.5
  Vec3 w1{};                         // ultima posicao em coordenadas do mundo
  int frame=0;                       // 0 = mesa fisica (padrao), 1 = mesa visivel
  bool frameDecided=false;
  float incomingMinY=1e9f;           // menor altura (mundo) da bola do robo do lado do jogador
  int shotsStarted=0;
  double hitTime=0;
  Vec3 contact{};                    // ponto de contato com a raquete (mesa, m)
  std::vector<std::pair<float,Vec3>> path; // (t desde a rebatida, posicao na mesa)
};

struct Tracker {
  bool ready=false;
  // Unity
  void* getPosition{}; void* getRotation{}; void* objGetName{};
  void* goGetTransform{}; void* compGetTransform{}; void* compGetGameObject{};
  void* findObjects{}; void* goType{}; void* rbType{};
  // bloco
  std::vector<Candidate> cands;
  bool blockActive=false; std::vector<ShotRecord> shots;
  double blockStart=0, lastRelease=-100, lastShotStart=-100;
  bool releasePending=false; int released=0;
  double scanAt1=-1, scanAt2=-1; int scans=0; bool rbLogged=false;
  int namesLogged=0;
  double lastTick=-1;
  bool locked=false; std::string lockedName; int blocksStarted=0;
  // envio
  void* uwrPut{}; void* uwrSetMethod{}; void* uwrSetHeader{}; void* uwrSend{};
  void* uwrIsDone{}; void* uwrCode{}; void* uwrError{}; void* uwrDispose{};
  void* uwrSetTimeout{}; void* uwrGetDownload{}; void* dlGetText{};
  Pinned request; bool uploading=false; double uploadStart=0;
  std::string uploadFile; int uploadStage=0; double nextPendingCheck=20.0;
  std::vector<std::string> chunks; size_t chunkIndex=0;
  void* uwrGet{};
};
static Tracker trk;

static double nowSeconds(){
  using namespace std::chrono;
  static const auto t0=SteadyClock::now();
  return duration<double>(SteadyClock::now()-t0).count();
}

// --- referencial da mesa ----------------------------------------------------
static Quaternion conjugate(const Quaternion& q){ return {-q.x,-q.y,-q.z,q.w}; }
static Vec3 worldToTable(const Vec3& p){
  Vec3 d{p.x-g_frame.anchor.x,p.y-g_frame.anchor.y,p.z-g_frame.anchor.z};
  return rotateByQuaternion(conjugate(g_frame.q),d);
}
static void refreshTableFrame(){
  auto& a=drill.api;
  void* tr=g_frame.plate.get();
  if(!tr||!trk.getPosition||!trk.getRotation) return;
  void* bp=a.call(trk.getPosition,tr); void* bq=a.call(trk.getRotation,tr);
  if(!bp||!bq) return;
  Vec3 p{}; Quaternion q{};
  std::memcpy(&p,a.unbox(bp),sizeof(p)); std::memcpy(&q,a.unbox(bq),sizeof(q));
  if(!std::isfinite(p.x)||!std::isfinite(q.w)) return;
  const Vec3 off=rotateByQuaternion(q,g_frame.plateLocal);
  g_frame.q=q;
  g_frame.anchor=Vec3{p.x-off.x,p.y-off.y,p.z-off.z};
}

// v0.6.5: a bola (ReplayBall) vive no referencial da MESA FISICA do jogo, fixo:
// centro do tampo em (0; 0,76; 0), sem rotacao. A mesa que aparece no visor e
// uma copia deslocada (SurfaceSpace). Os 3 primeiros blocos da v0.6.4 usaram a
// mesa visivel e por isso nao viam nenhum quique na mesa.
// O mod confirma o referencial pelo quique da bola do robo do lado do jogador.
static constexpr float kPhysTableY=0.76f;
static Vec3 toTableFrame(int frame,const Vec3& w){
  if(frame==1) return worldToTable(w);                 // mesa visivel
  return Vec3{w.x,w.y-kPhysTableY,w.z};                // mesa fisica
}
static const char* frameName(int f){ return f==1?"mesa visivel":"mesa fisica"; }

// Mesa (m, referencial local) -> planilha (cm). +X local = direita de quem joga.
static float sheetX(float lx){ return (lx+kTableHalfW)*100.f; }
static float sheetY(float lz){ return lz*100.f; }
static bool shotTargetIsRight(int index){ return (index%2)==1; }
static float targetXcm(int index){
  return shotTargetIsRight(index) ? 2*kTableHalfW*100.f-kTargetSideCm : kTargetSideCm;
}
static float targetYcm(){ return kTableHalfL*100.f-kTargetEndCm; }
static const char* targetLabel(int index){
  // Destro: alvo da direita = A (diagonal). Canhoto: espelhado.
  const bool right=shotTargetIsRight(index);
  return (right!=g_cfg.canhoto) ? "A" : "B";
}

// --- fim de cada tentativa ---------------------------------------------------
static void maybeFinishBlock(double now,const char* why);
static void resolveShot(Candidate& c,ShotResult r,double now,
                        float lx=NAN,float lz=NAN,float netY=NAN){
  if(c.shot<0||c.shot>=static_cast<int>(trk.shots.size())){ c.phase=Candidate::Idle; c.shot=-1; return; }
  ShotRecord& s=trk.shots[c.shot];
  s.result=r;
  s.t=static_cast<float>(now-trk.blockStart);
  if(r==ShotResult::Acerto){ s.x=sheetX(lx); s.y=sheetY(lz); }
  else if(r==ShotResult::Longa||r==ShotResult::Lateral){ s.xo=sheetX(lx); s.yo=sheetY(lz); }
  if(std::isfinite(netY)) s.netH=netY*100.f;
  // v0.6.6: altura maxima, velocidade media e ponto de contato
  if(c.phase==Candidate::Outgoing && c.path.size()>=3){
    // a ultima amostra pode ser depois do quique/queda: fica de fora
    const size_t n=c.path.size()-1;
    float dist=0.f, hm=-1e9f;
    for(size_t i=1;i<n;++i){
      const Vec3& p=c.path[i-1].second; const Vec3& q=c.path[i].second;
      dist+=std::sqrt((q.x-p.x)*(q.x-p.x)+(q.y-p.y)*(q.y-p.y)+(q.z-p.z)*(q.z-p.z));
    }
    for(size_t i=0;i<n;++i) hm=std::max(hm,c.path[i].second.y);
    const float dt=c.path[n-1].first-c.path[0].first;
    if(dt>0.02f) s.velMedKmh=dist/dt*3.6f;
    s.hMax=hm*100.f;
    s.xContato=sheetX(c.contact.x); s.yContato=sheetY(c.contact.z); s.hContato=c.contact.y*100.f;
  }
  LOGI("v0.6.6: tentativa %d alvo %s -> %s X=%.1f Y=%.1f Xfora=%.1f Yfora=%.1f rede=%.1f "
       "vel_media=%.1f km/h hmax=%.1f contato=(%.1f, %.1f, %.1f) (%s, %s)",
       s.index,targetLabel(s.index),resultName(r),s.x,s.y,s.xo,s.yo,s.netH,
       s.velMedKmh,s.hMax,s.xContato,s.yContato,s.hContato,c.name.c_str(),frameName(c.frame));
  c.path.clear();
  c.phase=Candidate::Idle; c.shot=-1;
  maybeFinishBlock(now,"tentativa resolvida");
}

// Ponto de contato com a mesa, extrapolando a parabola a partir da ultima
// amostra antes do quique (p0, v0). Centro da bola toca em y = raio.
static float contactTime(const Vec3& p0,const Vec3& v0){
  const float h=p0.y-kBallR;
  if(h<=0.f) return 0.f;
  const float disc=v0.y*v0.y+2.f*kGravity*h;
  return (v0.y+std::sqrt(std::max(0.f,disc)))/kGravity;
}
static Vec3 ballisticContact(const Vec3& p0,const Vec3& v0){
  const float t=std::clamp(contactTime(p0,v0),0.f,0.1f);
  return Vec3{p0.x+v0.x*t,kBallR,p0.z+v0.z*t};
}

// Nucleo puro (testado no PC): recebe a posicao da bola no MUNDO neste quadro.
static void processSample(Candidate& c,const Vec3& W,double now){
  const Vec3 L=toTableFrame(c.frame,W);
  if(!c.havePrev){ c.p1=L; c.w1=W; c.t1=now; c.havePrev=true; return; }
  const double dt=now-c.t1;
  if(dt<1e-4) return;
  const Vec3 v{static_cast<float>((L.x-c.p1.x)/dt),static_cast<float>((L.y-c.p1.y)/dt),
               static_cast<float>((L.z-c.p1.z)/dt)};
  const float speed=std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);
  const Vec3 p0=c.p1;
  if(speed>45.f){ // teletransporte (bola reaproveitada): recomeca sem tentativa
    if(c.phase!=Candidate::Idle) resolveShot(c,ShotResult::Indeterminado,now);
    c.p1=L; c.w1=W; c.t1=now; c.haveV=false; return;
  }
  switch(c.phase){
    case Candidate::Idle: {
      const bool fromRobot=L.z>0.5f && v.z<-1.5f && L.y>0.03f && L.y<1.6f && std::fabs(L.x)<1.5f;
      if(trk.blockActive && trk.releasePending && fromRobot &&
         now-trk.lastRelease<1.5 && now-trk.lastShotStart>0.6 &&
         static_cast<int>(trk.shots.size())<seriesN()){
        // v0.7.1: a tentativa segue o numero do lancamento; bola liberada que o
        // rastreio nao viu vira "Indeterminado" (mantem A/B alternando certo).
        while(static_cast<int>(trk.shots.size())+1<trk.released && static_cast<int>(trk.shots.size())<seriesN()-1){
          ShotRecord miss; miss.index=static_cast<int>(trk.shots.size())+1;
          miss.result=ShotResult::Indeterminado; miss.t=static_cast<float>(now-trk.blockStart);
          trk.shots.push_back(miss);
          LOGE("v0.7.1: tentativa %d nao foi vista pelo rastreio: Indeterminado",miss.index);
        }
        ShotRecord rec; rec.index=static_cast<int>(trk.shots.size())+1;
        trk.shots.push_back(rec);
        c.shot=rec.index-1; c.phase=Candidate::Incoming; c.phaseStart=now;
        c.maxZ=-10.f; c.netY=NAN; c.yAtMaxZ=NAN; c.debugSamples=0;
        c.incomingMinY=1e9f; c.path.clear(); ++c.shotsStarted;
        const double sincePrev=trk.lastShotStart>0?now-trk.lastShotStart:0.0;
        trk.lastShotStart=now; trk.releasePending=false;
        LOGI("v0.6.5: tentativa %d iniciada (%s) z=%.2f vz=%.2f; %.2f s desde a anterior",
             rec.index,c.name.c_str(),L.z,v.z,sincePrev);
      }
      break;
    }
    case Candidate::Incoming: {
      // menor altura da bola do robo do lado do jogador (= quique na mesa)
      if(L.z<0.f && W.y<c.incomingMinY) c.incomingMinY=W.y;
      // A bola ja vinha na direcao do jogador (foi assim que entrou nesta fase).
      if(v.z>0.8f && L.z<-0.25f){
        // v0.6.5: confirma o referencial pelo quique visto (centro da bola ~2 cm acima do tampo)
        if(!c.frameDecided && c.incomingMinY<1e8f){
          const float tableW=c.incomingMinY-kBallR;
          const float visW=g_frame.anchor.y;
          int f=-1;
          if(std::fabs(tableW-kPhysTableY)<0.08f) f=0;
          else if(g_frame.valid && std::fabs(tableW-visW)<0.08f) f=1;
          LOGI("v0.6.5: quique da bola do robo em y_mundo=%.3f (tampo ~%.3f): fisica=%.3f visivel=%.3f -> %s",
               c.incomingMinY,tableW,kPhysTableY,visW,f<0?"indefinido (mantem mesa fisica)":frameName(f));
          if(f>=0){ c.frame=f; c.frameDecided=true; }
        }
        Vec3 L2=toTableFrame(c.frame,W);
        // contato com a raquete: entre a ultima amostra chegando e a primeira
        // saindo; e o ponto mais proximo do jogador (menor Y) dos dois.
        { const Vec3 prev=toTableFrame(c.frame,c.w1); c.contact=(prev.z<L2.z)?prev:L2; }
        c.phase=Candidate::Outgoing; c.phaseStart=now; c.maxZ=L2.z; c.yAtMaxZ=L2.y;
        c.descValid=false; c.desc0Valid=false;
        c.hitTime=now; c.path.clear(); c.path.push_back({0.f,L2});
        LOGI("v0.6.5: tentativa %d rebatida em z=%.2f altura=%.2f m",c.shot+1,L2.z,L2.y);
        c.p1=L2; c.w1=W; c.t1=now; c.haveV=false;
        return;
      } else if(v.z>0.8f){
        // a bola do robo voltou antes de chegar ao jogador (ex.: bateu na rede)
        resolveShot(c,ShotResult::Indeterminado,now);
      } else if(L.z<-(kTableHalfL+1.2f) || L.y<-0.6f || now-c.phaseStart>3.5){
        resolveShot(c,ShotResult::SemRebatida,now);
      }
      break;
    }
    case Candidate::Outgoing: {
      if(c.path.size()<400) c.path.push_back({static_cast<float>(now-c.hitTime),L});
      // altura ao passar pelo plano da rede
      if(p0.z<0.f && L.z>=0.f && L.z>p0.z)
        c.netY=p0.y+(L.y-p0.y)*(-p0.z)/(L.z-p0.z);
      if(L.z>c.maxZ){ c.maxZ=L.z; c.yAtMaxZ=L.y; }
      // Quique: subia de novo logo depois de uma amostra descendo perto do tampo.
      // O ponto e extrapolado da ultima amostra descendo (independe de o quique
      // ter caido no meio de um quadro).
      const bool bounce=v.y>0.2f && c.descValid && c.descP.y<0.15f && L.y<0.25f &&
                        now-c.descT<0.12;
      if(v.y<-0.2f){
        if(c.descValid){ c.desc0Valid=true; c.desc0P=c.descP; c.desc0V=c.descV; c.desc0T=c.descT; }
        c.descValid=true; c.descP=L; c.descV=v; c.descT=now;
      }
      if(bounce){
        c.descValid=false;
        // Se o quique caiu no meio do quadro, a ultima amostra "descendo" ja e
        // pos-quique (velocidade media ainda negativa). Nesse caso, a anterior
        // chega ao tampo antes dela: usar a anterior.
        Vec3 fromP=c.descP, fromV=c.descV;
        if(c.desc0Valid && contactTime(c.desc0P,c.desc0V)<=static_cast<float>(c.descT-c.desc0T)+1e-4f){
          fromP=c.desc0P; fromV=c.desc0V;
        }
        c.desc0Valid=false;
        const Vec3 hit=ballisticContact(fromP,fromV);
        const bool insideW=std::fabs(hit.x)<=kTableHalfW+0.02f;
        if(hit.z<=0.f) resolveShot(c,ShotResult::Rede,now,NAN,NAN,c.netY);
        else if(insideW && hit.z<=kTableHalfL+0.02f)
          resolveShot(c,ShotResult::Acerto,now,hit.x,hit.z,c.netY);
        else if(hit.z>kTableHalfL) resolveShot(c,ShotResult::Longa,now,hit.x,hit.z,c.netY);
        else resolveShot(c,ShotResult::Lateral,now,hit.x,hit.z,c.netY);
        break;
      }
      // caiu abaixo do tampo fora da mesa: ponto onde cruzou a altura de contato
      if(p0.y>=kBallR && L.y<kBallR){
        const float f=(p0.y-kBallR)/std::max(1e-5f,p0.y-L.y);
        const float cx=p0.x+(L.x-p0.x)*f, cz=p0.z+(L.z-p0.z)*f;
        const bool outW=std::fabs(cx)>kTableHalfW, outL=cz>kTableHalfL;
        if(cz<=0.f && !outW){ /* sobre a propria mesa: espera o quique */ }
        else if(cz<=0.f) resolveShot(c,ShotResult::Rede,now,NAN,NAN,c.netY);
        else if(outL && (!outW || cz-kTableHalfL>=std::fabs(cx)-kTableHalfW))
          resolveShot(c,ShotResult::Longa,now,cx,cz,c.netY);
        else if(outW) resolveShot(c,ShotResult::Lateral,now,cx,cz,c.netY);
        if(c.phase==Candidate::Idle) break;
      }
      // bateu na rede e voltou
      if(v.z<-0.5f && c.maxZ<0.35f && L.z<0.35f){
        resolveShot(c,ShotResult::Rede,now,NAN,NAN,std::isfinite(c.netY)?c.netY:c.yAtMaxZ);
        break;
      }
      if(L.y<-0.8f) { resolveShot(c,ShotResult::Indeterminado,now); break; }
      if(now-c.phaseStart>3.5) resolveShot(c,ShotResult::Indeterminado,now);
      break;
    }
  }
  if(c.phase!=Candidate::Idle && c.debugSamples<160 && c.shot<2 && trk.blocksStarted<=1){
    ++c.debugSamples;
    if(c.debugSamples%2==1)
      LOGI("v0.6.0: amostra t%d fase=%d pos=(%.3f,%.3f,%.3f) v=(%.2f,%.2f,%.2f)",
           c.shot+1,static_cast<int>(c.phase),L.x,L.y,L.z,v.x,v.y,v.z);
  }
  c.p1=L; c.w1=W; c.t1=now; c.v=v; c.haveV=true;
}

// --- planilha (CSV local + JSON para o Google) ------------------------------
static std::string fmtNum(float v,int decimals,bool comma){
  if(!std::isfinite(v)) return "";
  char buf[32]; std::snprintf(buf,sizeof(buf),"%.*f",decimals,static_cast<double>(v));
  std::string s(buf);
  if(comma) for(auto& ch:s) if(ch=='.') ch=',';
  return s;
}
static std::string jsonNum(float v){ return std::isfinite(v)?fmtNum(v,1,false):"null"; }
static std::string jsonStr(const std::string& s){
  std::string o="\"";
  for(char ch:s){
    if(ch=='"'||ch=='\\'){ o.push_back('\\'); o.push_back(ch); }
    else if(static_cast<unsigned char>(ch)<32) o.push_back(' ');
    else o.push_back(ch);
  }
  return o+"\"";
}
static std::string safeName(const std::string& s){
  std::string o;
  for(char ch:s) o.push_back(std::isalnum(static_cast<unsigned char>(ch))||ch=='-'||ch=='_'?ch:'_');
  return o.empty()?"P00":o;
}
struct RowCalc { float dx=NAN,dy=NAN,er=NAN,dxo=NAN,dyo=NAN,ero=NAN,netVsTop=NAN; };
static RowCalc rowCalc(const ShotRecord& s){
  RowCalc r; const float tx=targetXcm(s.index), ty=targetYcm();
  if(std::isfinite(s.x)){ r.dx=s.x-tx; r.dy=s.y-ty; r.er=std::sqrt(r.dx*r.dx+r.dy*r.dy); }
  if(std::isfinite(s.xo)){ r.dxo=s.xo-tx; r.dyo=s.yo-ty; r.ero=std::sqrt(r.dxo*r.dxo+r.dyo*r.dyo); }
  if(std::isfinite(s.netH)) r.netVsTop=s.netH-kNetH*100.f;
  return r;
}
// v0.6.7: planilha enxuta - so o quique (vista de cima) e a passagem pela rede.
// Bola de erro (rede, longa, lateral, sem rebatida, indeterminada): X, Y, dX, dY e
// erro radial = 0 (codigo de "erro total" para o SPSS). Altura na rede = altura do
// CENTRO da bola sobre o tampo quando cruza a rede; folga = altura - 15,25.
static const char* kCsvHeader=
  "Tentativa;Alvo;Resultado;X_cm;Y_cm;dX_cm;dY_cm;Erro_radial_cm;Altura_rede_cm;Folga_rede_cm\n";

struct SheetRow { float x,y,dx,dy,er,netH,folga; };
static SheetRow sheetRow(const ShotRecord& s){
  const RowCalc r=rowCalc(s);
  SheetRow o{0,0,0,0,0,NAN,NAN};
  if(s.result==ShotResult::Acerto && std::isfinite(s.x)){ o.x=s.x; o.y=s.y; o.dx=r.dx; o.dy=r.dy; o.er=r.er; }
  if(std::isfinite(s.netH)){ o.netH=s.netH; o.folga=r.netVsTop; }
  return o;
}

static std::string buildCsv(){
  std::string csv=kCsvHeader;
  for(const auto& s:trk.shots){
    const SheetRow o=sheetRow(s);
    csv+=std::to_string(s.index)+";"+targetLabel(s.index)+";"+resultName(s.result)+";"+
         fmtNum(o.x,1,true)+";"+fmtNum(o.y,1,true)+";"+fmtNum(o.dx,1,true)+";"+fmtNum(o.dy,1,true)+";"+
         fmtNum(o.er,1,true)+";"+fmtNum(o.netH,1,true)+";"+fmtNum(o.folga,1,true)+"\n";
  }
  return csv;
}
static std::string buildJson(const std::string& id,int block,const std::string& stamp,bool complete){
  std::string j="{\"token\":"+jsonStr(g_cfg.token)+",\"id\":"+jsonStr(id)+
    ",\"participante\":"+jsonStr(g_cfg.participante)+",\"bloco\":"+std::to_string(block)+
    ",\"data\":"+jsonStr(stamp)+",\"versao\":\"" MOD_VER "\",\"formato\":2,\"mao\":"+
    jsonStr(g_cfg.canhoto?"canhoto":"destro")+",\"completo\":"+(complete?"true":"false")+
    ",\"lancamentos\":"+std::to_string(trk.released)+",\"linhas\":[";
  bool first=true;
  for(const auto& s:trk.shots){
    const SheetRow o=sheetRow(s);
    if(!first) j+=","; first=false;
    j+="["+std::to_string(s.index)+","+jsonStr(targetLabel(s.index))+","+jsonStr(resultName(s.result))+","+
       jsonNum(o.x)+","+jsonNum(o.y)+","+jsonNum(o.dx)+","+jsonNum(o.dy)+","+jsonNum(o.er)+","+
       jsonNum(o.netH)+","+jsonNum(o.folga)+"]";
  }
  return j+"]}";
}
static int nextBlockNumber(){
  if(g_dataDir.empty()) return 1;
  const std::string path=g_dataDir+"/contador_"+safeName(g_cfg.participante)+".txt";
  int n=std::atoi(readText(path).c_str())+1;
  if(n<1) n=1;
  writeText(path,std::to_string(n));
  return n;
}
static void startUpload(const std::string& jsonPath);

static void finishBlock(bool complete,const char* why){
  if(!trk.blockActive) return;
  trk.blockActive=false;
  for(auto& c:trk.cands){ c.phase=Candidate::Idle; c.shot=-1; }
  for(auto& s:trk.shots) if(s.result==ShotResult::Pendente) s.result=ShotResult::Indeterminado;
  if(trk.shots.empty()){
    LOGE("v0.6.0: bloco encerrado (%s) sem tentativas detectadas; nada salvo. "
         "Envie este Logcat: ele lista os objetos candidatos a bola.",why);
#ifdef ELEVEN_CAM
    cam::stop(false,"");
#endif
    return;
  }
  int hits=0,errs=0; for(const auto& s:trk.shots){ hits+=s.result==ShotResult::Acerto; errs+=isTotalError(s.result); }
  LOGI("v0.6.0: bloco encerrado (%s): tentativas=%zu acertos=%d erros_totais=%d lancamentos=%d",
       why,trk.shots.size(),hits,errs,trk.released);
#ifdef ELEVEN_CAM
  if(g_dataDir.empty()){ cam::stop(false,""); return; }
#else
  if(g_dataDir.empty()) return;
#endif
  const int block=nextBlockNumber();
  char stamp[32]="", fileStamp[32]="";
  std::time_t t=std::time(nullptr); std::tm tmv{};
  localtime_r(&t,&tmv);
  std::strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",&tmv);
  std::strftime(fileStamp,sizeof(fileStamp),"%Y%m%d_%H%M%S",&tmv);
  char blockTxt[16]; std::snprintf(blockTxt,sizeof(blockTxt),"%02d",block);
  const std::string id=safeName(g_cfg.participante)+"_Bloco"+blockTxt+"_"+fileStamp;
  const std::string csvPath=g_dataDir+"/csv/"+id+".csv";
  const std::string jsonPath=g_dataDir+"/pendentes/"+id+".json";
#ifdef ELEVEN_CAM
  cam::stop(true,id); // videos/<id>_superior.mp4 e _lateral.mp4
#endif
  const bool okCsv=writeText(csvPath,buildCsv());
  const bool okJson=writeText(jsonPath,buildJson(id,block,stamp,complete));
  LOGI("v0.6.0: CSV %s (%s); JSON %s",csvPath.c_str(),okCsv?"ok":"FALHOU",okJson?"ok":"FALHOU");
  if(okJson) startUpload(jsonPath);
}
static void blockAbort(const char* why);
static void maybeFinishBlock(double now,const char* why){
  if(!trk.blockActive) return;
  bool anyOpen=false;
  for(const auto& s:trk.shots) if(s.result==ShotResult::Pendente) anyOpen=true;
  if(static_cast<int>(trk.shots.size())>=seriesN() && !anyOpen){ finishBlock(true,why); return; }
  // Robo parou (30 liberados) e nao ha bola em jogo ha 5 s.
  if(drill.state==DrillState::Finished && !anyOpen && now-trk.lastRelease>5.0){
    // v0.7.1: todas as bolas ja foram lancadas; as que o rastreio nao viu viram
    // "Indeterminado" e o bloco fecha com as 30 linhas.
    while(static_cast<int>(trk.shots.size())<seriesN()){
      ShotRecord miss; miss.index=static_cast<int>(trk.shots.size())+1;
      miss.result=ShotResult::Indeterminado; miss.t=static_cast<float>(now-trk.blockStart);
      trk.shots.push_back(miss);
      LOGE("v0.7.1: tentativa %d nao foi vista pelo rastreio: Indeterminado",miss.index);
    }
    finishBlock(true,"robo parado");
  }
}

static void logBallClasses();
static void logRacketClasses(); // v0.6.8
static void blockBegin(){
  if(!trk.ready||!g_frame.valid){
    LOGE("v0.6.2: bloco NAO iniciado: rastreio=%s mesa=%s (sem planilha neste bloco)",
         trk.ready?"ok":"desligado",g_frame.valid?"ok":"sem referencia");
    return;
  }
  if(trk.blockActive) return;
  refreshTableFrame();
  trk.blockActive=true; trk.shots.clear(); trk.released=0;
  trk.blockStart=nowSeconds(); trk.lastRelease=-100; trk.lastShotStart=-100;
  trk.releasePending=false;
  for(auto& c:trk.cands){ c.phase=Candidate::Idle; c.shot=-1; c.havePrev=false; c.haveV=false; c.path.clear(); }
  ++trk.blocksStarted;
  LOGI("v0.6.5: bloco %d da sessao iniciado; participante=%s",trk.blocksStarted,g_cfg.participante.c_str());
  static bool classesLogged=false;
  if(!classesLogged){ classesLogged=true; logBallClasses(); } // v0.7.1: sem o diag da raquete (travava 0,8 s na bola 1)
#ifdef ELEVEN_CAM
  cam::start();
#endif
}
// v0.6.6: bloco interrompido (botao B, robo desligado, troca de exercicio)
// e descartado: so blocos completos de 30 viram planilha.
static void blockAbort(const char* why){
  if(!trk.blockActive) return;
  bool complete=static_cast<int>(trk.shots.size())>=seriesN();
  for(const auto& s:trk.shots) if(s.result==ShotResult::Pendente) complete=false;
  if(complete){ finishBlock(true,why); return; }
  LOGI("v0.6.6: bloco interrompido (%s) com %zu tentativas: descartado, sem planilha",
       why,trk.shots.size());
  trk.blockActive=false; trk.shots.clear();
  for(auto& c:trk.cands){ c.phase=Candidate::Idle; c.shot=-1; c.path.clear(); }
#ifdef ELEVEN_CAM
  cam::stop(false,"");
#endif
}

// --- procura de objetos que podem ser a bola --------------------------------
static std::string lowerStr(std::string s){ for(auto& ch:s) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); return s; }
static void addCandidate(std::vector<Candidate>& out,std::vector<Candidate>& old,void* tr,const std::string& name){
  if(!tr || out.size()>=40) return;
  for(const auto& c:out) if(c.raw==tr) return;
  for(auto& c:old) if(c.raw==tr && c.tr.h){ out.push_back(std::move(c)); c.tr.h=0; c.raw=nullptr; return; }
  Candidate c; c.raw=tr; c.name=name; c.tr.set(tr);
  out.push_back(std::move(c));
}
static void scanCandidates(){
  auto& a=drill.api;
  ++trk.scans;
  std::vector<Candidate> old=std::move(trk.cands);
  std::vector<Candidate> fresh;
  std::string names;
  if(trk.findObjects && trk.goType){
    auto* arr=static_cast<Array*>(call1(a,trk.findObjects,nullptr,trk.goType));
    if(arr && arr->max_length<60000){
      for(uintptr_t i=0;i<arr->max_length;++i){
        void* go=arr->items[i]; if(!go) continue;
        const std::string n=unityNameAscii(a.call(trk.objGetName,go));
        if(lowerStr(n).find("ball")==std::string::npos) continue;
        void* tr=a.call(trk.goGetTransform,go);
        const size_t before=fresh.size();
        addCandidate(fresh,old,tr,n);
        if(fresh.size()>before && names.size()<700) names+=n+" | ";
      }
    }
  }
  // Fisica: objetos com Rigidbody (a bola costuma ter um).
  if(trk.findObjects && trk.rbType){
    auto* arr=static_cast<Array*>(call1(a,trk.findObjects,nullptr,trk.rbType));
    if(arr && arr->max_length<5000){
      std::string rbNames;
      for(uintptr_t i=0;i<arr->max_length;++i){
        void* rb=arr->items[i]; if(!rb) continue;
        void* go=a.call(trk.compGetGameObject,rb);
        const std::string n=go?unityNameAscii(a.call(trk.objGetName,go)):"<sem nome>";
        void* tr=a.call(trk.compGetTransform,rb);
        const size_t before=fresh.size();
        addCandidate(fresh,old,tr,"[RB] "+n);
        if(fresh.size()>before && rbNames.size()<700) rbNames+=n+" | ";
      }
      if(!trk.rbLogged){ trk.rbLogged=true; LOGI("v0.6.0: Rigidbodies na cena: %s",rbNames.c_str()); }
    }
  }
  for(auto& c:old) c.tr.reset();
  trk.cands=std::move(fresh);
  if(trk.namesLogged<4){
    ++trk.namesLogged;
    LOGI("v0.6.0: varredura %d: %zu candidatos com 'ball': %s",trk.scans,trk.cands.size(),names.c_str());
  }
}

// --- envio ao Google (UnityWebRequest) --------------------------------------
// Etapa 1: POST do JSON (o script cria a planilha).
// Etapa 2: GET de confirmacao (?id=...): so marca como enviado se o Drive
// confirmar que a planilha existe. Reenvios sao seguros: o script ignora ids
// repetidos.
static std::string urlEncode(const std::string& s){
  static const char* hex="0123456789ABCDEF";
  std::string o;
  for(unsigned char ch:s){
    if(std::isalnum(ch)||ch=='-'||ch=='_'||ch=='.'||ch=='~') o.push_back(static_cast<char>(ch));
    else { o.push_back('%'); o.push_back(hex[ch>>4]); o.push_back(hex[ch&15]); }
  }
  return o;
}
static std::string pathBase(const std::string& p){ size_t s=p.find_last_of('/'); return s==std::string::npos?p:p.substr(s+1); }
static std::string idFromPath(const std::string& p){
  std::string b=pathBase(p);
  return (b.size()>5 && b.compare(b.size()-5,5,".json")==0) ? b.substr(0,b.size()-5) : b;
}
static bool sendRequest(void* req,const char* what){
  auto& a=drill.api;
  if(!req){ LOGE("v0.6.0: falha ao criar requisicao (%s)",what); return false; }
  if(trk.uwrSetTimeout){ int s=40; write1(a,trk.uwrSetTimeout,req,&s); }
  trk.request.set(req);
  a.call(trk.uwrSend,req);
  trk.uploading=true; trk.uploadStart=nowSeconds();
  return true;
}
// v0.6.4: o Unity do Eleven removeu UnityWebRequest.Put/Post (codigo nao usado
// pelo jogo e apagado no build). O envio usa so Get: o JSON vai em pedacos
// (?id=&part=&total=&data=), e o script remonta e cria a planilha no ultimo.
static constexpr size_t kChunkBytes=3000;
static void sendCurrentChunk(){
  auto& a=drill.api;
  const std::string sep=g_cfg.url.find('?')==std::string::npos?"?":"&";
  const std::string url=g_cfg.url+sep+"id="+urlEncode(idFromPath(trk.uploadFile))+
    "&part="+std::to_string(trk.chunkIndex)+"&total="+std::to_string(trk.chunks.size())+
    "&token="+urlEncode(g_cfg.token)+"&data="+urlEncode(trk.chunks[trk.chunkIndex]);
  void* req=call1(a,trk.uwrGet,nullptr,a.str_new(url.c_str()));
  trk.uploadStage=1;
  if(!sendRequest(req,"GET parte")) trk.uploadStage=0;
}
static void startUpload(const std::string& jsonPath){
  if(trk.uploading) return; // o proximo pendente sai quando este terminar
  if(g_cfg.url.empty()||g_cfg.token.empty()){
    LOGI("v0.6.4: url/token vazios no config.txt; planilha so no CSV local");
    return;
  }
  if(!trk.uwrGet||!trk.uwrSend||!trk.uwrIsDone){
    LOGE("v0.6.4: UnityWebRequest.Get indisponivel; planilha so no CSV local"); return;
  }
  const std::string body=readText(jsonPath);
  if(body.empty()) return;
  trk.chunks.clear();
  for(size_t i=0;i<body.size();i+=kChunkBytes) trk.chunks.push_back(body.substr(i,kChunkBytes));
  trk.chunkIndex=0;
  trk.uploadFile=jsonPath;
  LOGI("v0.6.4: enviando %s em %zu partes",pathBase(jsonPath).c_str(),trk.chunks.size());
  sendCurrentChunk();
}
static void startVerify(){
  auto& a=drill.api;
  if(!trk.uwrGet){ trk.uploadStage=0; return; }
  const std::string sep=g_cfg.url.find('?')==std::string::npos?"?":"&";
  const std::string url=g_cfg.url+sep+"id="+urlEncode(idFromPath(trk.uploadFile))+
                        "&token="+urlEncode(g_cfg.token);
  void* req=call1(a,trk.uwrGet,nullptr,a.str_new(url.c_str()));
  trk.uploadStage=2;
  if(!sendRequest(req,"GET")) trk.uploadStage=0;
}
static std::string oldestPending(){
  if(g_dataDir.empty()) return {};
  DIR* d=opendir((g_dataDir+"/pendentes").c_str());
  if(!d) return {};
  std::string best;
  while(dirent* e=readdir(d)){
    std::string n=e->d_name;
    if(n.size()<=5 || n.compare(n.size()-5,5,".json")!=0) continue;
    // v0.6.6: bloco incompleto de versoes antigas nunca e enviado
    const std::string full=g_dataDir+"/pendentes/"+n;
    if(readText(full).find("\"completo\":false")!=std::string::npos){
      makeDirs(g_dataDir+"/descartados");
      std::rename(full.c_str(),(g_dataDir+"/descartados/"+n).c_str());
      LOGI("v0.6.6: %s era de bloco interrompido; movido para descartados",n.c_str());
      continue;
    }
    if(best.empty()||n<best) best=n;
  }
  closedir(d);
  return best.empty()?std::string():g_dataDir+"/pendentes/"+best;
}
static void pollUpload(double now){
  auto& a=drill.api;
  if(!trk.uploading){
    if(now>=trk.nextPendingCheck){
      trk.nextPendingCheck=now+60.0;
      const std::string p=oldestPending();
      if(!p.empty()) startUpload(p);
    }
    return;
  }
  void* req=trk.request.get();
  bool done=false;
  if(req){ void* b=a.call(trk.uwrIsDone,req); done=b && *static_cast<uint8_t*>(a.unbox(b))!=0; }
  if(req && !done && now-trk.uploadStart<60.0) return;
  long long code=0; std::string err,text;
  if(req && trk.uwrCode){ void* b=a.call(trk.uwrCode,req); if(b) std::memcpy(&code,a.unbox(b),sizeof(code)); }
  if(req && trk.uwrError) err=unityNameAscii(a.call(trk.uwrError,req));
  if(req && trk.uwrGetDownload && trk.dlGetText){
    void* dh=a.call(trk.uwrGetDownload,req);
    if(dh) text=unityNameAscii(a.call(trk.dlGetText,dh));
  }
  if(req && trk.uwrDispose) a.call(trk.uwrDispose,req);
  trk.request.reset();
  trk.uploading=false;
  const int stage=trk.uploadStage;
  LOGI("v0.6.4: %s %s parte %zu/%zu -> HTTP %lld resposta='%s' erro='%s'",
       stage==1?"envio":"confirmacao",pathBase(trk.uploadFile).c_str(),
       trk.chunkIndex+1,trk.chunks.size(),code,text.c_str(),err.c_str());
  if(stage==1){
    const bool partOk=code>=200 && code<300 &&
                      (text.rfind("parte",0)==0 || text.rfind("ok",0)==0);
    if(partOk && trk.chunkIndex+1<trk.chunks.size()){
      ++trk.chunkIndex; sendCurrentChunk(); if(trk.uploading) return;
    } else if(partOk){
      startVerify(); if(trk.uploading) return;
    }
  }
  const bool ok=(stage==2 && code>=200 && code<300 && text.rfind("ok",0)==0);
  trk.uploadStage=0;
  if(ok){
    std::rename(trk.uploadFile.c_str(),(g_dataDir+"/enviados/"+pathBase(trk.uploadFile)).c_str());
    LOGI("v0.6.0: planilha confirmada no Drive: %s",idFromPath(trk.uploadFile).c_str());
    trk.nextPendingCheck=now+1.0; // ha outro pendente? manda em seguida
  } else {
    LOGI("v0.6.0: %s continua pendente; nova tentativa em 60 s",pathBase(trk.uploadFile).c_str());
    trk.nextPendingCheck=now+60.0;
  }
}

// --- inicializacao e quadro a quadro ----------------------------------------
static void logBallClasses(){
  auto& a=drill.api;
  if(!X.image_class_count||!X.image_get_class||!X.class_get_name) return;
  size_t count=0; void* dom=a.domain_get(); if(!dom) return;
  auto assemblies=a.get_assemblies(dom,&count);
  std::string list; int n=0;
  for(size_t i=0;assemblies && i<count;++i){
    void* img=a.assembly_get_image(assemblies[i]); if(!img) continue;
    const char* in=a.image_get_name(img);
    if(!in || (std::strcmp(in,"Eleven.dll")!=0 && std::strcmp(in,"Assembly-CSharp.dll")!=0)) continue;
    const size_t total=X.image_class_count(img);
    for(size_t k=0;k<total && n<80;++k){
      void* kl=X.image_get_class(img,k); if(!kl) continue;
      const char* cn=X.class_get_name(kl); if(!cn) continue;
      if(lowerStr(cn).find("ball")==std::string::npos) continue;
      const char* ns=X.class_get_namespace?X.class_get_namespace(kl):"";
      list+=std::string(ns?ns:"")+"."+cn+" | "; ++n;
    }
  }
  LOGI("v0.6.0: classes com 'Ball' no jogo (%d): %s",n,list.c_str());
}

// v0.6.8 (diagnostico): classes e campos da raquete (para forcar velocidade 86,
// efeito 88 e controle 90 na proxima versao). Lista classes com nome de raquete,
// seus campos e os valores numericos das instancias carregadas.
using ClassGetFields=void*(*)(void*,void**);
using FieldGetName=const char*(*)(void*);
using FieldGetType=void*(*)(void*);
using FieldGetOffset=size_t(*)(void*);
using FieldGetFlags=int(*)(void*);
static void logRacketClasses(){
  auto& a=drill.api;
  auto getFields=reinterpret_cast<ClassGetFields>(dlsym(a.handle,"il2cpp_class_get_fields"));
  auto fName=reinterpret_cast<FieldGetName>(dlsym(a.handle,"il2cpp_field_get_name"));
  auto fType=reinterpret_cast<FieldGetType>(dlsym(a.handle,"il2cpp_field_get_type"));
  auto fOff=reinterpret_cast<FieldGetOffset>(dlsym(a.handle,"il2cpp_field_get_offset"));
  auto fFlags=reinterpret_cast<FieldGetFlags>(dlsym(a.handle,"il2cpp_field_get_flags"));
  if(!getFields||!fName||!fType||!fOff||!X.type_get_name||!X.image_class_count) { LOGE("v0.6.8 diag: API de campos indisponivel"); return; }
  void* resources=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Resources");
  void* findAll=resources?a.method(resources,"FindObjectsOfTypeAll",1):nullptr;
  size_t count=0; void* dom=a.domain_get(); if(!dom) return;
  auto assemblies=a.get_assemblies(dom,&count);
  static const char* keys[]={"paddle","racket","racquet","rubber","blade","bat"};
  int nClasses=0;
  for(size_t i=0;assemblies && i<count && nClasses<40;++i){
    void* img=a.assembly_get_image(assemblies[i]); if(!img) continue;
    const char* in=a.image_get_name(img);
    if(!in || (std::strcmp(in,"Eleven.dll")!=0 && std::strcmp(in,"Assembly-CSharp.dll")!=0)) continue;
    const size_t total=X.image_class_count(img);
    for(size_t k=0;k<total && nClasses<40;++k){
      void* kl=X.image_get_class(img,k); if(!kl) continue;
      const char* cn=X.class_get_name(kl); if(!cn) continue;
      const std::string low=lowerStr(cn);
      bool hit=false; for(const char* key:keys){
        const size_t p=low.find(key);
        if(p==std::string::npos) continue;
        if(std::strcmp(key,"bat")==0 && low.find("batt")!=std::string::npos) continue; // battle
        hit=true; break; }
      if(!hit) continue;
      ++nClasses;
      const char* ns=X.class_get_namespace?X.class_get_namespace(kl):"";
      struct F{ std::string name,type; size_t off; bool st; };
      std::vector<F> fields; std::string desc;
      void* iter=nullptr;
      while(void* f=getFields(kl,&iter)){
        char* tn=X.type_get_name(fType(f));
        F fi{fName(f)?fName(f):"?",tn?tn:"?",fOff(f),fFlags?((fFlags(f)&0x10)!=0):false};
        if(tn && X.il2cpp_free) X.il2cpp_free(tn);
        desc+=fi.name+":"+fi.type+(fi.st?"(static)":"")+"; ";
        fields.push_back(fi);
        if(fields.size()>60) break;
      }
      LOGI("v0.6.8 diag: classe %s.%s campos: %s",ns?ns:"",cn,desc.substr(0,900).c_str());
      // instancias carregadas (so funciona se a classe for um objeto Unity)
      if(!findAll) continue;
      void* type=a.type_get_object(a.class_get_type(kl));
      void* ex=nullptr; void* args[]={type};
      auto arr=reinterpret_cast<Array*>(a.invoke(findAll,nullptr,args,&ex));
      if(ex||!arr||arr->max_length>5000) continue;
      for(uintptr_t j=0;j<arr->max_length && j<4;++j){
        auto* o=static_cast<uint8_t*>(arr->items[j]); if(!o) continue;
        std::string vals;
        for(const auto& fi:fields){
          if(fi.st||fi.off==0||fi.off>4096) continue;
          char buf[64];
          if(fi.type=="System.Single"){ float v; std::memcpy(&v,o+fi.off,4); std::snprintf(buf,sizeof(buf),"%s=%.4g; ",fi.name.c_str(),v); vals+=buf; }
          else if(fi.type=="System.Int32"){ int v; std::memcpy(&v,o+fi.off,4); std::snprintf(buf,sizeof(buf),"%s=%d; ",fi.name.c_str(),v); vals+=buf; }
          else if(fi.type=="System.Boolean"){ std::snprintf(buf,sizeof(buf),"%s=%d; ",fi.name.c_str(),o[fi.off]); vals+=buf; }
          else if(fi.type=="System.String"){ void* s; std::memcpy(&s,o+fi.off,sizeof(s)); vals+=fi.name+"=\""+unityNameAscii(s)+"\"; "; }
        }
        LOGI("v0.6.8 diag:   instancia %zu de %s: %s",static_cast<size_t>(j+1),cn,vals.substr(0,900).c_str());
      }
    }
  }
  LOGI("v0.6.8 diag: %d classes com nome de raquete",nClasses);
  // v0.6.9: borrachas do jogo (PaddleManager._rubberDictionary) e campos do material
  using ObjGetClass=void*(*)(void*);
  using FieldFromName=void*(*)(void*,const char*);
  auto objClass=reinterpret_cast<ObjGetClass>(dlsym(a.handle,"il2cpp_object_get_class"));
  auto fieldByName=reinterpret_cast<FieldFromName>(dlsym(a.handle,"il2cpp_class_get_field_from_name"));
  if(!objClass||!fieldByName||!findAll) return;
  auto offOf=[&](void* kl,const char* n)->long{ void* f=kl?fieldByName(kl,n):nullptr; return f?static_cast<long>(fOff(f)):-1; };
  // classe ElevenMaterialStruct (namespace Fun.Physics), em qualquer imagem
  for(size_t i=0;assemblies && i<count;++i){
    void* img=a.assembly_get_image(assemblies[i]); if(!img) continue;
    void* kl=a.class_from_name(img,"Fun.Physics","ElevenMaterialStruct"); if(!kl) continue;
    std::string desc; void* iter=nullptr;
    while(void* f=getFields(kl,&iter)){
      char* tn=X.type_get_name(fType(f));
      desc+=std::string(fName(f)?fName(f):"?")+":"+(tn?tn:"?")+"@"+std::to_string(fOff(f))+"; ";
      if(tn && X.il2cpp_free) X.il2cpp_free(tn);
    }
    LOGI("v0.6.9 diag: Fun.Physics.ElevenMaterialStruct campos: %s",desc.substr(0,900).c_str());
    break;
  }
  void* pmClass=nullptr; void* rubberClass=nullptr;
  for(size_t i=0;assemblies && i<count;++i){
    void* img=a.assembly_get_image(assemblies[i]); if(!img) continue;
    if(!pmClass) pmClass=a.class_from_name(img,"","PaddleManager");
    if(!rubberClass) rubberClass=a.class_from_name(img,"ELEVEN","Rubber");
  }
  if(!pmClass||!rubberClass){ LOGE("v0.6.9 diag: PaddleManager/Rubber nao encontrados"); return; }
  void* ex=nullptr; void* args[]={a.type_get_object(a.class_get_type(pmClass))};
  auto pms=reinterpret_cast<Array*>(a.invoke(findAll,nullptr,args,&ex));
  if(ex||!pms||pms->max_length==0) { LOGE("v0.6.9 diag: sem instancia de PaddleManager"); return; }
  auto* pm=static_cast<uint8_t*>(pms->items[0]);
  const long oDict=offOf(pmClass,"_rubberDictionary"); if(oDict<=0) return;
  void* dict; std::memcpy(&dict,pm+oDict,sizeof(dict)); if(!dict) { LOGE("v0.6.9 diag: _rubberDictionary vazio"); return; }
  void* dk=objClass(dict);
  long oEntries=offOf(dk,"_entries"); if(oEntries<0) oEntries=offOf(dk,"entries");
  long oCount=offOf(dk,"_count"); if(oCount<0) oCount=offOf(dk,"count");
  if(oEntries<0||oCount<0){ LOGE("v0.6.9 diag: layout do Dictionary desconhecido"); return; }
  auto* d=static_cast<uint8_t*>(dict); int n; std::memcpy(&n,d+oCount,4);
  void* entries; std::memcpy(&entries,d+oEntries,sizeof(entries));
  const long oName=offOf(rubberClass,"Name"), oB=offOf(rubberClass,"Bounciness"),
             oF=offOf(rubberClass,"Friction"), oT=offOf(rubberClass,"ThrowCoefficient"), oId=offOf(rubberClass,"Id"),
             oLab=offOf(rubberClass,"LabBounceData");
  LOGI("v0.6.9 diag: %d borrachas no jogo (a equipada aparece em PaddleSettings frontRubber/backRubber)",n);
  if(!entries||n<=0||n>2000) return;
  auto* e=static_cast<uint8_t*>(entries)+sizeof(Obj)+2*sizeof(void*); // cabecalho do array
  for(int k=0;k<n && k<120;++k){
    uint8_t* ent=e+static_cast<size_t>(k)*24; // {hash,next,key,(pad),value}
    void* r; std::memcpy(&r,ent+16,sizeof(r)); if(!r) continue;
    auto* rb=static_cast<uint8_t*>(r);
    int id=0; float b=NAN,f=NAN,th=NAN; void* nm=nullptr;
    if(oId>0) std::memcpy(&id,rb+oId,4);
    if(oB>0) std::memcpy(&b,rb+oB,4);
    if(oF>0) std::memcpy(&f,rb+oF,4);
    if(oT>0) std::memcpy(&th,rb+oT,4);
    if(oName>0) std::memcpy(&nm,rb+oName,sizeof(nm));
    const int lab=oLab>0?rb[oLab]:-1;
    LOGI("v0.6.9 diag: borracha id=%d \"%s\" Bounciness=%.4g Friction=%.4g ThrowCoefficient=%.4g LabBounceData=%d",
         id,unityNameAscii(nm).c_str(),b,f,th,lab);
  }
}
static void initTracker(){
  auto& a=drill.api;
  if(!a.init() || !X.init(a.handle)){ LOGE("v0.6.0: IL2CPP indisponivel para rastreio"); return; }
  auto goClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","GameObject");
  auto trClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Transform");
  auto objClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Object");
  auto compClass=a.klass("UnityEngine.CoreModule.dll","UnityEngine","Component");
  auto rbClass=a.klass("UnityEngine.PhysicsModule.dll","UnityEngine","Rigidbody");
  trk.getPosition=a.method(trClass,"get_position",0);
  trk.getRotation=a.method(trClass,"get_rotation",0);
  trk.objGetName=a.method(objClass,"get_name",0);
  trk.goGetTransform=a.method(goClass,"get_transform",0);
  trk.compGetTransform=a.method(compClass,"get_transform",0);
  trk.compGetGameObject=a.method(compClass,"get_gameObject",0);
  trk.findObjects=findMethodTyped(objClass,"FindObjectsOfType",{"System.Type"});
  if(!trk.findObjects) trk.findObjects=a.method(objClass,"FindObjectsOfType",1);
  if(goClass) trk.goType=a.type_get_object(a.class_get_type(goClass));
  if(rbClass) trk.rbType=a.type_get_object(a.class_get_type(rbClass));
  trk.ready=g_frame.valid && trk.getPosition && trk.getRotation && trk.objGetName &&
            trk.goGetTransform && trk.findObjects && trk.goType;
  LOGI("v0.6.0: rastreio %s (mesa=%s findObjects=%s rigidbody=%s)",
       trk.ready?"pronto":"DESLIGADO",g_frame.valid?"ok":"sem alvo de referencia",
       trk.findObjects?"ok":"nao",trk.rbType?"ok":"nao");
  // UnityWebRequest
  auto uwr=a.klass("UnityEngine.UnityWebRequestModule.dll","UnityEngine.Networking","UnityWebRequest");
  auto dl=a.klass("UnityEngine.UnityWebRequestModule.dll","UnityEngine.Networking","DownloadHandler");
  trk.uwrPut=findMethodTyped(uwr,"Put",{"System.String","System.String"});
  trk.uwrSetMethod=findMethodTyped(uwr,"set_method",{"System.String"});
  trk.uwrSetHeader=findMethodTyped(uwr,"SetRequestHeader",{"System.String","System.String"});
  trk.uwrGet=findMethodTyped(uwr,"Get",{"System.String"});
  trk.uwrSend=a.method(uwr,"SendWebRequest",0);
  trk.uwrIsDone=a.method(uwr,"get_isDone",0);
  trk.uwrCode=a.method(uwr,"get_responseCode",0);
  trk.uwrError=a.method(uwr,"get_error",0);
  trk.uwrDispose=a.method(uwr,"Dispose",0);
  trk.uwrSetTimeout=a.method(uwr,"set_timeout",1);
  trk.uwrGetDownload=a.method(uwr,"get_downloadHandler",0);
  trk.dlGetText=a.method(dl,"get_text",0);
  LOGI("v0.6.0: UnityWebRequest %s (Put=%s Get=%s Send=%s)",
       (trk.uwrGet&&trk.uwrSend&&trk.uwrIsDone)?"pronto (envio por Get em partes)":"INDISPONIVEL",
       trk.uwrPut?"ok":"nao",trk.uwrGet?"ok":"nao",trk.uwrSend?"ok":"nao");
  // v0.6.1: a lista de classes "Ball" sai no inicio do primeiro bloco, nao ao abrir o jogo.
}
static void noteLaunchReleased(){
  if(!trk.blockActive) return;
  const double now=nowSeconds();
  trk.lastRelease=now; trk.releasePending=true; ++trk.released;
  trk.scanAt1=now+0.05; trk.scanAt2=now+0.45;
}
// v0.6.5: deixa so o objeto que de fato se comportou como bola (menos trabalho
// por quadro e nenhuma varredura nova durante o bloco).
static void lockOnBall(){
  if(trk.locked) return;
  const Candidate* best=nullptr;
  for(const auto& c:trk.cands) if(c.shotsStarted>=2 && (!best||c.shotsStarted>best->shotsStarted)) best=&c;
  if(!best) return;
  trk.lockedName=best->name; // copia antes de mover os candidatos
  std::vector<Candidate> keep;
  for(auto& c:trk.cands){
    if(c.shotsStarted>0 || c.phase!=Candidate::Idle){ keep.push_back(std::move(c)); c.tr.h=0; }
    else c.tr.reset();
  }
  trk.cands=std::move(keep);
  trk.locked=true;
  LOGI("v0.6.6: bola identificada: %s; acompanhando %zu objeto(s), sem novas varreduras",
       trk.lockedName.c_str(),trk.cands.size());
}
static void trackerTick(void* self){
  const double now=nowSeconds();
  if(now-trk.lastTick<0.001) return; // varios BallLaunchers no mesmo quadro
  const double gap=trk.lastTick<0?0.0:now-trk.lastTick;
  trk.lastTick=now;
#ifdef ELEVEN_CAM
  cam::tick(static_cast<int>(trk.shots.size()));
#endif
  if(trk.ready || trk.uwrIsDone) pollUpload(now);
  if(!trk.ready || !trk.blockActive) return;
  if(!drillEnabled() || self!=drill.activeLauncher) return;
  // v0.6.5: o jogo ficou parado (headset tirado do rosto, menu do sistema,
  // aviso do Quest...). Nao e um fim de bloco: o relogio das tentativas abertas
  // e empurrado para frente e a velocidade e recalculada do zero.
  if(gap>0.5){
    LOGI("v0.6.5: jogo parado por %.1f s; bloco continua",gap);
    for(auto& c:trk.cands){
      c.havePrev=false; c.haveV=false; c.descValid=false; c.desc0Valid=false;
      if(c.phase!=Candidate::Idle){ c.phaseStart+=gap; c.hitTime+=gap; }
    }
    trk.lastRelease+=gap; trk.lastShotStart+=gap;
  }
  // Procura a bola logo apos cada lancamento liberado, se ela ainda nao apareceu.
  const bool waiting=trk.releasePending && trk.lastShotStart<trk.lastRelease;
  bool lockedAlive=false;
  for(const auto& c:trk.cands) if(c.tr.h) lockedAlive=true;
  if(trk.locked && !lockedAlive){
    LOGE("v0.6.5: objeto da bola sumiu; voltando a procurar");
    trk.locked=false;
  }
  if(!trk.locked){
    if(trk.scanAt1>0 && now>=trk.scanAt1){ trk.scanAt1=-1; if(waiting||trk.cands.empty()) scanCandidates(); }
    if(trk.scanAt2>0 && now>=trk.scanAt2){ trk.scanAt2=-1; if(waiting) scanCandidates(); }
  }
  static double lastStatus=-100;
  if(now-lastStatus>10.0){
    lastStatus=now;
    int open=0; for(const auto& s:trk.shots) open+=(s.result==ShotResult::Pendente);
    LOGI("v0.6.5: status bloco: objetos=%zu tentativas=%zu abertas=%d liberadas=%d varreduras=%d bola=%s",
         trk.cands.size(),trk.shots.size(),open,trk.released,trk.scans,
         trk.locked?trk.lockedName.c_str():"procurando");
  }
  auto& a=drill.api;
  for(auto& c:trk.cands){
    void* tr=c.tr.get(); if(!tr) continue;
    void* boxed=a.call(trk.getPosition,tr);
    if(!boxed){ if(c.phase!=Candidate::Idle) resolveShot(c,ShotResult::Indeterminado,now); c.tr.reset(); continue; }
    Vec3 w{}; std::memcpy(&w,a.unbox(boxed),sizeof(w));
    if(!std::isfinite(w.x)||!std::isfinite(w.y)||!std::isfinite(w.z)) continue;
    processSample(c,w,now);
  }
  lockOnBall();
  maybeFinishBlock(now,"robo parado");
}

// Called only on the Unity thread. Polling at most once per second avoids
// re-reading a configuration file for each rendered frame.
static void refreshPreset(bool force=false) {
  auto now=SteadyClock::now();
  if(!force && drill.lastSelectionPoll!=SteadyClock::time_point{} &&
     now-drill.lastSelectionPoll<std::chrono::seconds(1)) return;
  drill.lastSelectionPoll=now;
  const char* path=nullptr;
  PresetSelection selected=readPresetFromFile(&path);
  if(drill.selectionLogged && selected==drill.selection) return;
  drill.selectionLogged=true;
  LOGI("Treino v0.3.2: preset detectado: %s -> %s; arquivo=%s; %s",
       selectionName(drill.selection),selectionName(selected),
       path?path:"NAO ENCONTRADO",g_presetInfo.c_str());
  // v0.6.4: no modo "qualquer exercicio" o JSON nao decide nada; uma gravacao
  // do arquivo pelo jogo nao pode zerar a serie no meio.
  if(g_cfg.qualquerExercicio){ drill.selection=selected; return; }
  // Re-selection must start a fresh 15s countdown; do not affect the game
  // when the preset is different or the file is unavailable.
  blockAbort("troca de exercicio");
  drill.activeLauncher=nullptr;
  drill.state=DrillState::Idle;
  drill.launches=0;
  drill.printedSecond=-2;
  displayValue(-1);
  drill.selection=selected;
}

static int countdownRemaining() {
  using seconds=std::chrono::duration<double>;
  const auto elapsed=std::chrono::duration_cast<seconds>(SteadyClock::now()-drill.startTime).count();
  return std::clamp(static_cast<int>(std::ceil(kCountdownSeconds-elapsed)),0,kCountdownSeconds);
}
// ============================================================================
// v0.6.2: reinicio de serie sem precisar desativar o mod.
//  1) Botao B (controle direito) ou Y (esquerdo): nova serie na hora.
//  2) Desligar e religar o robo: pausa nas chamadas de LaunchBall = nova serie.
// O bloco em andamento e salvo (planilha) antes de reiniciar.
// ============================================================================
struct RestartInput {
  bool inited=false;
  void* ovrGetDown{};        // OVRInput.GetDown(RawButton, Controller)
  void* legacyGetKeyDown{};  // UnityEngine.Input.GetKeyDown(KeyCode)
  bool ovrBroken=false, legacyBroken=false;
  double lastPress=-10;
};
static RestartInput g_in;
static double g_lastLaunchCall=-1;
// v0.6.8: intervalo em segundos (config.txt intervalo=). As chamadas da maquina
// ficam bloqueadas e o proprio mod lanca no Update, no tempo exato.
static const void* g_launchMi=nullptr;
static double g_nextLaunch=-1, g_machinePeriod=0;
static void setPresetListVisible(void* launcher,bool visible); // v0.7.2
static void releaseBall(void* self){
  originalLaunchBall(self,g_launchMi);
  ++drill.launches;
  noteLaunchReleased();
  LOGI("Treino v0.6.8: lancamento %d/%d%s",drill.launches,seriesN(),
       g_cfg.intervaloS>0?" (intervalo do mod)":"");
  if(drill.launches>=seriesN()){
    drill.state=DrillState::Finished;
    LOGI("Treino v0.6.8: %d/%d; maquina parada (B = novo bloco)",drill.launches,seriesN());
    setPresetListVisible(nullptr,true); // v0.7.2: lista volta assim que acabam as bolas
  }
}
static void onRunning(){ g_nextLaunch=nowSeconds(); }
static void scheduledLaunch(void* self){
  if(g_cfg.intervaloS<=0 || drill.state!=DrillState::Running || !g_launchMi ||
     drill.launches>=seriesN()) return;
  const double now=nowSeconds();
  // v0.7.2: sem "sinal de vida" da maquina. Esta funcao roda no Update do proprio
  // lancador, que so existe com a maquina ligada; desligar = OnDisable = para tudo.
  // (Na v0.7.1 a maquina chamava a cada 4,7 s, o mod esperava por ela e soltava
  // 2 bolas seguidas: intervalos 4,68 s / 1,32 s.)
  if(now<g_nextLaunch) return;
  releaseBall(self);
  g_nextLaunch+=g_cfg.intervaloS;
  if(now-g_nextLaunch>g_cfg.intervaloS) g_nextLaunch=now+g_cfg.intervaloS; // volta de pausa: sem rajada
}
static double g_lastUpdateCall=-1, g_maxUpdateGap=0; // v0.6.5: detecta jogo parado

static void* findOvrGetDown(void* klass){
  if(!klass||!X.class_get_methods||!X.method_get_name||!X.method_param_count||
     !X.method_get_param||!X.type_get_name) return nullptr;
  void* iter=nullptr;
  while(void* m=X.class_get_methods(klass,&iter)){
    const char* n=X.method_get_name(m);
    if(!n||std::strcmp(n,"GetDown")!=0||X.method_param_count(m)!=2) continue;
    char* p0=X.type_get_name(X.method_get_param(m,0));
    char* p1=X.type_get_name(X.method_get_param(m,1));
    const bool ok=p0&&p1&&std::strstr(p0,"RawButton")&&std::strstr(p1,"Controller");
    if(p0&&X.il2cpp_free) X.il2cpp_free(p0);
    if(p1&&X.il2cpp_free) X.il2cpp_free(p1);
    if(ok) return m;
  }
  return nullptr;
}
static void initRestartInput(){
  g_in.inited=true;
  auto& a=drill.api;
  if(!X.init(a.handle)) return;
  static const char* images[]={"Oculus.VR.dll","Assembly-CSharp.dll",
                               "Assembly-CSharp-firstpass.dll","Eleven.dll"};
  for(const char* img:images){
    void* k=a.klass(img,"","OVRInput");
    if(k && (g_in.ovrGetDown=findOvrGetDown(k))) break;
  }
  void* input=a.klass("UnityEngine.InputLegacyModule.dll","UnityEngine","Input");
  g_in.legacyGetKeyDown=findMethodTyped(input,"GetKeyDown",{"UnityEngine.KeyCode"});
  LOGI("v0.6.2: botao de reinicio: OVRInput=%s Input.GetKeyDown=%s",
       g_in.ovrGetDown?"ok":"nao",g_in.legacyGetKeyDown?"ok":"nao");
}
static bool callBool(void* m,void** args,bool& broken,const char* what){
  void* ex=nullptr;
  void* r=drill.api.invoke(m,nullptr,args,&ex);
  if(ex){ broken=true; LOGE("v0.6.2: %s indisponivel neste jogo; desligado",what); return false; }
  return r && *static_cast<uint8_t*>(drill.api.unbox(r))!=0;
}
static const char* restartButtonDown(){
  if(g_in.ovrGetDown && !g_in.ovrBroken){
    int b=0x2, rTouch=0x2;     // OVRInput.RawButton.B, Controller.RTouch
    void* argsB[]={&b,&rTouch};
    if(callBool(g_in.ovrGetDown,argsB,g_in.ovrBroken,"OVRInput")) return "B";
    int y=0x200, lTouch=0x1;   // OVRInput.RawButton.Y, Controller.LTouch
    void* argsY[]={&y,&lTouch};
    if(!g_in.ovrBroken && callBool(g_in.ovrGetDown,argsY,g_in.ovrBroken,"OVRInput")) return "Y";
  }
  if(g_in.legacyGetKeyDown && !g_in.legacyBroken){
    int kB=331;                // KeyCode.JoystickButton1 = B no Touch direito
    void* argsB[]={&kB};
    if(callBool(g_in.legacyGetKeyDown,argsB,g_in.legacyBroken,"Input.GetKeyDown")) return "B";
    int kY=333;                // KeyCode.JoystickButton3 = Y no Touch esquerdo
    void* argsY[]={&kY};
    if(!g_in.legacyBroken && callBool(g_in.legacyGetKeyDown,argsY,g_in.legacyBroken,"Input.GetKeyDown")) return "Y";
  }
  return nullptr;
}
static void setPresetListVisible(void* launcher,bool visible); // v0.6.9
static void startNewSeries(const char* reason){
  blockAbort(reason);              // salva a planilha do bloco que estava aberto
  drill.activeLauncher=nullptr;    // proxima tentativa do robo comeca os 15 s
  drill.state=DrillState::Idle;
  drill.launches=0;
  drill.printedSecond=-2;
  displayValue(-1);
  setPresetListVisible(nullptr,true); // v0.6.9
  LOGI("v0.6.2: nova serie (%s): a proxima tentativa do robo inicia a contagem de 15 s",reason);
}
static void onRestartButton(const char* why);
static void pollRestartButton(){
  if(!g_in.inited) initRestartInput();
  if(!drillEnabled()) return;
  const char* which=restartButtonDown();
  if(!which) return;
  const double now=nowSeconds();
  if(now-g_in.lastPress<1.0) return;   // evita duplo clique
  g_in.lastPress=now;
  LOGI("v0.6.2: botao %s apertado",which);
  onRestartButton(which[0]=='B'?"botao B":"botao Y");
}
static void onRestartButton(const char* why){
  // v0.7.1: B sempre comeca uma serie nova (contagem de 15 s na proxima bola do robo).
  // Bloco em andamento e descartado. Para liberar a maquina (trocar predefinicao):
  // desligue a maquina.
  if(drill.state!=DrillState::Idle) startNewSeries(why);
  g_armedByB=true; g_suppressAuto=false;
  LOGI("v0.7.1: %s: proxima bola do robo inicia a contagem de 15 s",why);
}

static void hookedUpdate(void* self,const void* mi) {
  // Required diagnostic: verifies that the hook is invoked during gameplay.
  ++drill.updatesSeen;
  if(drill.updatesSeen==1 || drill.updatesSeen%1800==0)
    LOGI("Treino v0.3.2: hook Update executado, chamadas=%llu",
         static_cast<unsigned long long>(drill.updatesSeen));
  refreshPreset();
  if(originalUpdate) originalUpdate(self,mi);
  // Retry until the headset's rendering camera is available.
  if(drill.displayNeedsRebuild){
    const auto t=SteadyClock::now();
    if(t-drill.lastRebuild>std::chrono::seconds(2)){
      drill.lastRebuild=t;
      createCountdownDisplay();
      if(drill.displayReady){ drill.displayNeedsRebuild=false; drill.shown=-2; LOGI("v0.6.6: visor recriado"); }
    }
  }
  attachDisplayToCamera();
  { const double t=nowSeconds();
    if(g_lastUpdateCall>=0) g_maxUpdateGap=std::max(g_maxUpdateGap,t-g_lastUpdateCall);
    g_lastUpdateCall=t; }
  static double lastButtonPoll=-1;
  { const double t=nowSeconds(); if(t-lastButtonPoll>0.001){ lastButtonPoll=t; pollRestartButton(); } }
  trackerTick(self); // v0.6.0: rastreio da bola e envio da planilha
  if(!drillEnabled() ||
     self!=drill.activeLauncher || drill.state==DrillState::Idle) return;
  if(drill.state==DrillState::Countdown){
    int left=countdownRemaining();
    displayValue(left);
    if(left!=drill.printedSecond){
      LOGI("Treino v0.3: inicio em %d s",left); drill.printedSecond=left;
    }
    if(left==0){
      drill.state=DrillState::Running;
      LOGI("Treino v0.4.0: contagem encerrada; visor oculto; lancamentos liberados");
      displayValue(-1);
      blockBegin();
      onRunning();
    }
  }
  scheduledLaunch(self); // v0.6.8
}
// ---- v0.6.8 (diagnostico) --------------------------------------------------
// 1) Qual objeto chama LaunchBall (robo do Ball Machine x outros lancadores,
//    ex.: a tela de raquetes). 2) Onde fica o painel de predefinicoes
//    ("Lancamentos da maquina"), para esconde-lo na contagem na proxima versao.
static std::string diagPath(Api& a,void* getName,void* getParent,void* tr,int maxDepth=14){
  std::string p;
  for(int d=0; tr && d<maxDepth; ++d){
    if(!p.empty()) p+=" < ";
    p+=unityNameAscii(a.call(getName,tr));
    tr=a.call(getParent,tr);
  }
  return p;
}
static std::string lowerAscii(std::string s){ for(auto& c:s) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
static void diagLauncher(void* self){
  static std::vector<void*> seen;
  for(void* s:seen) if(s==self) return;
  if(seen.size()<32) seen.push_back(self);
  Api a; if(!a.init()) return;
  const char* core="UnityEngine.CoreModule.dll";
  void* comp=a.klass(core,"UnityEngine","Component"); void* go=a.klass(core,"UnityEngine","GameObject");
  void* tr=a.klass(core,"UnityEngine","Transform"); void* obj=a.klass(core,"UnityEngine","Object");
  void* getGo=a.method(comp,"get_gameObject",0); void* getTr=a.method(go,"get_transform",0);
  void* getParent=a.method(tr,"get_parent",0); void* getName=a.method(obj,"get_name",0);
  if(!getGo||!getTr||!getParent||!getName) return;
  void* g=a.call(getGo,self); void* t=g?a.call(getTr,g):nullptr;
  LOGI("v0.6.8 diag: lancador %p (n%zu) = %s",self,seen.size(),diagPath(a,getName,getParent,t).c_str());
}
static void diagPresetPanel(){
  static int runs=0; if(++runs>3) return;
  Api a; if(!a.init()) return;
  const char* core="UnityEngine.CoreModule.dll";
  void* comp=a.klass(core,"UnityEngine","Component"); void* go=a.klass(core,"UnityEngine","GameObject");
  void* tr=a.klass(core,"UnityEngine","Transform"); void* obj=a.klass(core,"UnityEngine","Object");
  void* getGo=a.method(comp,"get_gameObject",0); void* getTr=a.method(go,"get_transform",0);
  void* getParent=a.method(tr,"get_parent",0); void* getName=a.method(obj,"get_name",0);
  void* getActive=a.method(go,"get_activeInHierarchy",0);
  void* findAll=findMethodTyped(obj,"FindObjectsOfType",{"System.Type"});
  if(!findAll) findAll=a.method(obj,"FindObjectsOfType",1);
  void* tmp=a.klass("Unity.TextMeshPro.dll","TMPro","TMP_Text");
  void* getText=tmp?a.method(tmp,"get_text",0):nullptr;
  LOGI("v0.6.8 diag: painel - findObjects=%d TMP_Text=%d get_text=%d",!!findAll,!!tmp,!!getText);
  if(!getGo||!getTr||!getParent||!getName||!findAll) return;
  auto activeGo=[&](void* g){ if(!getActive||!g) return true; void* b=a.call(getActive,g);
    return !b || *reinterpret_cast<uint8_t*>(a.unbox(b))!=0; };
  // (a) textos visiveis com palavras do painel
  if(tmp && getText){
    void* type=a.type_get_object(a.class_get_type(tmp));
    auto arr=reinterpret_cast<Array*>(call1(a,findAll,nullptr,type));
    int n=0, hits=0;
    if(arr && arr->max_length<20000){
      n=static_cast<int>(arr->max_length);
      for(uintptr_t i=0;i<arr->max_length && hits<40;++i){
        void* c=arr->items[i]; if(!c) continue;
        std::string txt=lowerAscii(unityNameAscii(a.call(getText,c)));
        static const char* keys[]={"amentos","launch","predef","preset","backhand","forehand","adicionar"};
        bool hit=false; for(const char* k:keys) if(txt.find(k)!=std::string::npos){ hit=true; break; }
        if(!hit) continue;
        void* g=a.call(getGo,c); if(!activeGo(g)) continue;
        ++hits;
        LOGI("v0.6.8 diag: texto \"%s\" em %s",txt.substr(0,40).c_str(),
             diagPath(a,getName,getParent,a.call(getTr,g)).c_str());
      }
    }
    LOGI("v0.6.8 diag: %d textos TMP ativos/inativos, %d com palavras do painel",n,hits);
  }
  // (b) GameObjects ativos com nomes de menu/painel
  void* goType=a.type_get_object(a.class_get_type(tr));
  auto arr=reinterpret_cast<Array*>(call1(a,findAll,nullptr,goType));
  int hits=0;
  if(arr && arr->max_length<50000){
    for(uintptr_t i=0;i<arr->max_length && hits<80;++i){
      void* t=arr->items[i]; if(!t) continue;
      std::string n=lowerAscii(unityNameAscii(a.call(getName,t)));
      static const char* keys[]={"launch","preset","drill","machine","menu","panel","list","scroll","canvas","tablet","ui"};
      bool hit=false; for(const char* k:keys) if(n.find(k)!=std::string::npos){ hit=true; break; }
      if(!hit) continue;
      ++hits;
      LOGI("v0.6.8 diag: objeto %s",diagPath(a,getName,getParent,t,6).c_str());
    }
    LOGI("v0.6.8 diag: %zu transforms ativos, %d com nomes de painel",static_cast<size_t>(arr->max_length),hits);
  }
}

// v0.7.0: qual predefinicao esta marcada na lista da maquina de bolas.
// Retorna 1 = "Backhand 30 bolas", 0 = outra, -1 = nao deu para saber.
// Le os itens de ShotList/ScrollingList/Presets: titulo (TMP_Text) e marcacao
// (Toggle do Unity, ou campo booleano de "selecionado" no script do item).
static int g_presetDetect=-1; static std::string g_presetName;
static int (*g_detectOverride)()=nullptr; // so para testes
static bool isSelectionField(const std::string& n){
  const std::string l=lowerStr(n);
  return l.find("select")!=std::string::npos || l=="ison" || l=="_ison" || l.find("checked")!=std::string::npos ||
         l.find("enabledshot")!=std::string::npos || l.find("isactive")!=std::string::npos;
}
static int detectPreset30(void* launcher,bool verbose){
  Api a; if(!a.init()||!X.init(a.handle)) return -1;
  const char* core="UnityEngine.CoreModule.dll";
  void* comp=a.klass(core,"UnityEngine","Component"); void* go=a.klass(core,"UnityEngine","GameObject");
  void* tr=a.klass(core,"UnityEngine","Transform"); void* obj=a.klass(core,"UnityEngine","Object");
  static void *getGo,*getTr,*getParent,*getName,*find,*childCount,*getChild,*inChildren,*getComps,*tmpText,*isOn,*tmpType,*toggleType,*monoType;
  static bool ok=false, tried=false;
  if(!tried){
    tried=true;
    getGo=a.method(comp,"get_gameObject",0); getTr=a.method(go,"get_transform",0);
    getParent=a.method(tr,"get_parent",0); getName=a.method(obj,"get_name",0);
    find=findMethodTyped(tr,"Find",{"System.String"}); childCount=a.method(tr,"get_childCount",0);
    getChild=findMethodTyped(tr,"GetChild",{"System.Int32"});
    inChildren=findMethodTyped(comp,"GetComponentInChildren",{"System.Type","System.Boolean"});
    getComps=findMethodTyped(go,"GetComponents",{"System.Type"});
    void* tmp=a.klass("Unity.TextMeshPro.dll","TMPro","TMP_Text"); tmpText=tmp?a.method(tmp,"get_text",0):nullptr;
    tmpType=tmp?a.type_get_object(a.class_get_type(tmp)):nullptr;
    void* tog=a.klass("UnityEngine.UI.dll","UnityEngine.UI","Toggle"); isOn=tog?a.method(tog,"get_isOn",0):nullptr;
    toggleType=tog?a.type_get_object(a.class_get_type(tog)):nullptr;
    void* mono=a.klass(core,"UnityEngine","MonoBehaviour"); monoType=mono?a.type_get_object(a.class_get_type(mono)):nullptr;
    ok=getGo&&getTr&&getParent&&getName&&find&&childCount&&getChild&&inChildren&&tmpText&&tmpType;
    LOGI("v0.7.0: leitura da predefinicao: metodos=%d toggle=%d componentes=%d",ok,!!isOn,!!getComps);
  }
  if(!ok||!launcher) return -1;
  // sobe ate BallMachineNUI e desce ate a lista
  void* g=a.call(getGo,launcher); void* t=g?a.call(getTr,g):nullptr; void* presets=nullptr;
  for(int d=0; t && d<8; ++d){
    if(unityNameAscii(a.call(getName,t))=="BallMachineNUI"){
      presets=call1(a,find,t,a.str_new("BallMachineNUIContextSwitch/BallMachinePanel/BallMachineNUIContext/ShotList/ScrollingList/Presets"));
      break;
    }
    t=a.call(getParent,t);
  }
  if(!presets){ if(verbose) LOGE("v0.7.0: lista de predefinicoes nao encontrada"); return -1; }
  void* cnt=a.call(childCount,presets); const int n=cnt?*static_cast<int*>(a.unbox(cnt)):0;
  using ObjGetClass=void*(*)(void*);
  using ClassGetFields=void*(*)(void*,void**);
  using FieldGetName=const char*(*)(void*);
  using FieldGetType=void*(*)(void*);
  using FieldGetOffset=size_t(*)(void*);
  static auto objClass=reinterpret_cast<ObjGetClass>(dlsym(a.handle,"il2cpp_object_get_class"));
  static auto getFields=reinterpret_cast<ClassGetFields>(dlsym(a.handle,"il2cpp_class_get_fields"));
  static auto fName=reinterpret_cast<FieldGetName>(dlsym(a.handle,"il2cpp_field_get_name"));
  static auto fType=reinterpret_cast<FieldGetType>(dlsym(a.handle,"il2cpp_field_get_type"));
  static auto fOff=reinterpret_cast<FieldGetOffset>(dlsym(a.handle,"il2cpp_field_get_offset"));
  int selected=-1; std::string selName; int nSel=0;
  for(int i=0;i<n && i<40;++i){
    int idx=i; void* item=call1(a,getChild,presets,&idx); if(!item) continue;
    void* txt=nullptr; { bool inc=true; void* args[]={tmpType,&inc}; void* ex=nullptr; txt=a.invoke(inChildren,item,args,&ex); if(ex) txt=nullptr; }
    const std::string title=txt?lowerStr(unityNameAscii(a.call(tmpText,txt))):"";
    int on=-1; std::string how, fieldsDesc;
    if(isOn && toggleType){
      bool inc=true; void* args[]={toggleType,&inc}; void* ex=nullptr;
      void* tg=a.invoke(inChildren,item,args,&ex);
      if(!ex && tg){ void* b=a.call(isOn,tg); if(b){ on=*static_cast<uint8_t*>(a.unbox(b))?1:0; how="Toggle"; } }
    }
    // scripts do proprio item: campos booleanos (para achar o "selecionado")
    if(getComps && monoType && objClass && getFields && fName && fType && fOff && X.type_get_name){
      void* ig=a.call(getGo,item);
      auto arr=ig?reinterpret_cast<Array*>(call1(a,getComps,ig,monoType)):nullptr;
      for(uintptr_t c=0; arr && c<arr->max_length && c<8; ++c){
        void* co=arr->items[c]; if(!co) continue;
        void* kl=objClass(co); const char* cn=X.class_get_name?X.class_get_name(kl):"?";
        void* iter=nullptr;
        while(void* f=getFields(kl,&iter)){
          char* tn=X.type_get_name(fType(f));
          const bool isBool=tn && std::strcmp(tn,"System.Boolean")==0;
          if(tn && X.il2cpp_free) X.il2cpp_free(tn);
          if(!isBool || fOff(f)==0 || fOff(f)>4096) continue;
          const std::string fn=fName(f)?fName(f):"?";
          const int v=static_cast<uint8_t*>(co)[fOff(f)];
          fieldsDesc+=std::string(cn?cn:"?")+"."+fn+"="+std::to_string(v)+" ";
          if(on<0 && isSelectionField(fn)){ on=v?1:0; how=std::string(cn?cn:"?")+"."+fn; }
        }
      }
    }
    if(verbose) LOGI("v0.7.0: item %d \"%s\" marcado=%d (%s) | %s",i,title.c_str(),on,how.empty()?"?":how.c_str(),fieldsDesc.substr(0,500).c_str());
    if(on==1){ ++nSel; selName=title;
      selected=(title.find("30 bolas")!=std::string::npos||title.find("30 balls")!=std::string::npos)?1:0; }
  }
  if(nSel!=1) selected=-1; // nenhum ou mais de um marcado: nao confia
  g_presetName=selName;
  return selected;
}

// v0.6.9: esconde a lista "Lancamentos da maquina de bolas" (ShotList) durante o bloco.
// Caminho visto no log da v0.6.8:
//   BallLauncher < BallLauncherBase < BallMachineNUI
//   ShotList < BallMachineNUIContext < BallMachinePanel < BallMachineNUIContextSwitch < BallMachineNUI
static Pinned g_shotList; static bool g_shotListHidden=false;

static void setPresetListVisible(void* launcher,bool visible){
  if(visible && !g_shotListHidden) return;
  if(!visible && g_shotListHidden) return;
  Api a; if(!a.init()) return;
  const char* core="UnityEngine.CoreModule.dll";
  void* comp=a.klass(core,"UnityEngine","Component"); void* go=a.klass(core,"UnityEngine","GameObject");
  void* tr=a.klass(core,"UnityEngine","Transform"); void* obj=a.klass(core,"UnityEngine","Object");
  void* getGo=a.method(comp,"get_gameObject",0); void* getTr=a.method(go,"get_transform",0);
  void* getParent=a.method(tr,"get_parent",0); void* getName=a.method(obj,"get_name",0);
  void* find=findMethodTyped(tr,"Find",{"System.String"}); void* setActive=a.method(go,"SetActive",1);
  if(!getGo||!getTr||!getParent||!getName||!find||!setActive){ LOGE("v0.6.9: metodos para esconder a lista indisponiveis"); return; }
  void* list=g_shotList.get();
  if(!visible && !list && launcher){
    void* g=a.call(getGo,launcher); void* t=g?a.call(getTr,g):nullptr;
    for(int d=0; t && d<8; ++d){
      if(unityNameAscii(a.call(getName,t))=="BallMachineNUI"){
        void* sl=call1(a,find,t,a.str_new("BallMachineNUIContextSwitch/BallMachinePanel/BallMachineNUIContext/ShotList"));
        if(sl) list=a.call(getGo,sl);
        break;
      }
      t=a.call(getParent,t);
    }
    if(list) g_shotList.set(list);
    else { LOGE("v0.6.9: lista de lancamentos (ShotList) nao encontrada"); return; }
  }
  if(!list) return;
  bool flag=visible;
  if(write1(a,setActive,list,&flag)){
    g_shotListHidden=!visible;
    LOGI("v0.6.9: lista de lancamentos %s",visible?"de volta":"escondida durante o bloco");
  }
}

static void hookedLaunch(void* self,const void* mi) {
  if(!originalLaunchBall) return;
  ++drill.launchesSeen;
  refreshPreset(true);
  if(drill.launchesSeen<=5 || drill.launchesSeen%600==0)
    LOGI("Treino v0.3.2: hook LaunchBall chamado %llu vezes; preset=%s",
         static_cast<unsigned long long>(drill.launchesSeen),
         selectionName(drill.selection));
  // Never block balls in any other preset, including when the JSON is absent.
  if(!drillEnabled()) {
    originalLaunchBall(self,mi);
    return;
  }
  // v0.6.2: robo desligado e religado = pausa nas chamadas. Comeca nova serie.
  {
    const double t=nowSeconds();
    const double gap=g_lastLaunchCall<0?0.0:t-g_lastLaunchCall;
    g_lastLaunchCall=t;
    g_launchMi=mi;
    if(gap>0.05 && gap<3.0) g_machinePeriod=g_machinePeriod<=0?gap:0.8*g_machinePeriod+0.2*gap;
    // v0.6.5: so conta como "religou o robo" se o jogo continuou rodando
    // durante a pausa (quadros normais). Jogo parado (headset fora do rosto,
    // menu do sistema) nao reinicia nada. Bloco em andamento nunca e reiniciado
    // sozinho: para isso existe o botao B.
    const bool gameRan=g_maxUpdateGap<1.0;
    // v0.7.1: a regra "robo religado (pausa > 3 s)" foi retirada: com a maquina a
    // cada 4,7 s ela reiniciava a serie logo apos a bola 30 e a maquina seguia
    // lancando. Agora so o botao B ou desligar a maquina reiniciam.
    (void)gameRan;
    const bool restart=false;
    if(gap>3.0 && !restart)
      LOGI("v0.6.5: pausa de %.1f s nas chamadas do robo (maior intervalo entre quadros %.1f s, estado=%d): serie mantida",
           gap,g_maxUpdateGap,static_cast<int>(drill.state));
    g_maxUpdateGap=0;
    if(restart){
      char why[64]; std::snprintf(why,sizeof(why),"robo religado apos %.1f s",gap);
      startNewSeries(why);
    }
  }
  if(drill.state==DrillState::Idle || drill.activeLauncher!=self){
    // v0.7.0: so comeca a serie com "Backhand 30 bolas" marcada (ou se o B pediu)
    static double lastCheck=-10; static int lastDet=-2; static std::string lastName;
    const double tnow=nowSeconds();
    if(tnow-lastCheck>0.5 || lastDet==-2){
      lastCheck=tnow;
      const bool verbose=lastDet==-2;
      g_presetDetect=g_detectOverride?g_detectOverride():detectPreset30(self,verbose);
      if(g_presetDetect!=lastDet || g_presetName!=lastName){
        LOGI("v0.7.0: predefinicao marcada: %s (%s)",
             g_presetDetect==1?"Backhand 30 bolas":g_presetDetect==0?"outra":"nao identificada",
             g_presetName.empty()?"-":g_presetName.c_str());
        if(lastDet!=-2 && g_presetDetect!=lastDet) g_suppressAuto=false; // trocou a predefinicao
        lastDet=g_presetDetect; lastName=g_presetName;
      }
    }
    const bool start=g_armedByB || (g_presetDetect==1 && !g_suppressAuto);
    if(!start){ originalLaunchBall(self,mi); return; } // bola normal do jogo, sem contagem
    g_armedByB=false;
    drill.activeLauncher=self;
    drill.launches=0;
    drill.state=DrillState::Countdown;
    drill.startTime=SteadyClock::now();
    drill.printedSecond=-2;
    displayValue(kCountdownSeconds);
    LOGI("Treino v0.3: primeira tentativa de lancamento: contagem de 15 s iniciada");
    setPresetListVisible(self,false); // v0.6.9
    return; // Block first ball while counting down.
  }
  if(drill.state==DrillState::Countdown){
    if(countdownRemaining()>0) return;
    drill.state=DrillState::Running;
    displayValue(-1); // Hide countdown even if a launch callback beats Update.
    LOGI("Treino v0.4.0: contagem concluida (chamada LaunchBall); visor oculto");
    blockBegin();
    onRunning();
  }
  if(drill.state==DrillState::Finished || drill.launches>=seriesN()) return;
  if(g_cfg.intervaloS>0) return; // v0.6.8: o mod lanca no Update, no intervalo configurado
  releaseBall(self); // intervalo e configuracao de bola da propria maquina
}
static void resetSeries(void* self,const char* reason){
  g_suppressAuto=false; g_armedByB=false; // v0.7.0: maquina desligada = volta ao normal (mesmo apos B)
  if(self!=drill.activeLauncher) return;
  setPresetListVisible(nullptr,true); // v0.6.9
  blockAbort(reason);
  drill.activeLauncher=nullptr;
  drill.state=DrillState::Idle;
  drill.launches=0;
  drill.printedSecond=-2;
  displayValue(-1);
  LOGI("Treino v0.3: %s; pronto para nova serie",reason);
}
static void hookedOnDisable(void* self,const void* mi) {
  if(originalOnDisable) originalOnDisable(self,mi);
  LOGI("Treino v0.3.2: BallLauncher.OnDisable recebido");
  resetSeries(self,"OnDisable");
}
static void hookedOnEnable(void* self,const void* mi) {
  if(originalOnEnable) originalOnEnable(self,mi);
  LOGI("Treino v0.3.2: BallLauncher.OnEnable recebido");
  // Fallback when the component is reactivated without a preceding OnDisable.
  resetSeries(self,"OnEnable");
}
static void* methodPointer(Api& api,void* klass,const char* name,bool required=true){
  void* method=api.method(klass,name,0);
  if(!method){
    if(required) LOGE("Treino v0.3: metodo %s nao encontrado",name);
    else LOGI("Treino v0.3: evento opcional %s indisponivel",name);
    return nullptr;
  }
  // Unity 2022 MethodInfo begins with Il2CppMethodPointer.
  void* pointer=nullptr;std::memcpy(&pointer,method,sizeof(pointer));
  Dl_info dli{};
  if(!pointer || dladdr(pointer,&dli)==0 || !dli.dli_fname ||
     !std::strstr(dli.dli_fname,"libil2cpp.so")) {
    LOGE("Treino v0.3: ponteiro de %s nao validado, sem hook",name);
    return nullptr;
  }
  LOGI("Treino v0.3: metodo %s em %p",name,pointer);
  return pointer;
}
static void installTraining() {
  // Scotland2 late_load runs on the Unity main thread after IL2CPP init.
  // Fail closed if any required hook is unavailable: never launch balls ourselves.
  auto& a=drill.api;
  if(!a.init()){LOGE("Treino v0.3: falha na API IL2CPP");return;}
  auto launcher=a.klass("Eleven.dll","ELEVEN","BallLauncher");
  if(!launcher) launcher=a.klass("Assembly-CSharp.dll","ELEVEN","BallLauncher");
  if(!launcher){LOGE("Treino v0.3: ELEVEN.BallLauncher nao encontrado");return;}
  // v0.6.4: registra os campos do BallLauncher (para identificar o exercicio
  // atual pela memoria do jogo numa versao futura).
  {
    using GetFields=void*(*)(void*,void**);
    using FieldName=const char*(*)(void*);
    using FieldType=const void*(*)(void*);
    auto gf=reinterpret_cast<GetFields>(dlsym(a.handle,"il2cpp_class_get_fields"));
    auto fn=reinterpret_cast<FieldName>(dlsym(a.handle,"il2cpp_field_get_name"));
    auto ft=reinterpret_cast<FieldType>(dlsym(a.handle,"il2cpp_field_get_type"));
    X.init(a.handle);
    if(gf&&fn&&ft&&X.type_get_name){
      std::string list; void* it=nullptr; int n=0;
      while(void* f=gf(launcher,&it)){
        char* tn=X.type_get_name(ft(f));
        if(list.size()<900) list+=std::string(fn(f))+":"+(tn?tn:"?")+" | ";
        if(tn&&X.il2cpp_free) X.il2cpp_free(tn);
        ++n;
      }
      LOGI("v0.6.4: campos do BallLauncher (%d): %s",n,list.c_str());
    }
  }
  auto update=methodPointer(a,launcher,"Update");
  auto launch=methodPointer(a,launcher,"LaunchBall");
  auto disable=methodPointer(a,launcher,"OnDisable",false);
  auto enable=methodPointer(a,launcher,"OnEnable",false);
  if(!update||!launch){LOGE("Treino v0.3: hooks obrigatorios indisponiveis");return;}
  // A countdown that is invisible can confuse players. Do not intercept the
  // real ball launcher unless the complete, non-colliding yellow display exists.
  createCountdownDisplay();
  if(!drill.displayReady){
    LOGE("Treino v0.3: visor incompleto; lancador original NAO sera alterado");
    return;
  }
  // Install Update first to keep countdown refreshed every frame.
  int statusUpdate=DobbyHook(update,(void*)hookedUpdate,(void**)&originalUpdate);
  if(statusUpdate!=0 || !originalUpdate){
    LOGE("Treino v0.3: DobbyHook Update falhou: %d",statusUpdate);return;
  }
  int statusLaunch=DobbyHook(launch,(void*)hookedLaunch,(void**)&originalLaunchBall);
  if(statusLaunch!=0 || !originalLaunchBall){
    LOGE("Treino v0.3: DobbyHook LaunchBall falhou: %d",statusLaunch);
    // Undo first hook, since an Update hook without launch limiting is useless.
    DobbyDestroy(update); originalUpdate=nullptr;return;
  }
  bool hasResetHook=false;
  if(disable){
    int s=DobbyHook(disable,(void*)hookedOnDisable,(void**)&originalOnDisable);
    LOGI("Treino v0.3: hook OnDisable=%d",s);
    hasResetHook=(s==0 && originalOnDisable);
  }
  if(enable){
    int s=DobbyHook(enable,(void*)hookedOnEnable,(void**)&originalOnEnable);
    LOGI("Treino v0.3: hook OnEnable=%d",s);
    hasResetHook=hasResetHook || (s==0 && originalOnEnable);
  }
  if(!hasResetHook){
    LOGE("Treino v0.3.2: sem evento de reset, escolha outro preset e volte para reiniciar");
  }
  LOGI("Treino v0.4.0: hooks prontos; HUD 15s apenas; 30 bolas controladas internamente");
  initTracker();
  refreshPreset(true);
}

#ifdef ELEVEN_CAM
#include "cam.inc"
#endif
} // namespace

MOD_EXTERN_FUNC void setup(CModInfo* output) noexcept {
  *output=info;
  LOGI("setup: v%s alvos A/B; 30 bolas; planilha por bloco",MOD_VER);
}
MOD_EXTERN_FUNC void late_load() noexcept {
  LOGI("late_load v%s: alvos A/B; HUD 15s; rastreio da bola e planilha por bloco",MOD_VER);
  loadConfig();
  createTargets();
  installTraining();
}
