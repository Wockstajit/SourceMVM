#pragma once
#include "RelightMath.h"
#include "../Environment/EnvironmentClimateMath.h"
#include "../Environment/EnvironmentSkyMath.h"
#include "../Environment/EnvironmentWorld.h"
#include "../Environment/EnvironmentScene.h"

namespace Filmmaker::Relight {
// A scene can request replacement lighting before its background map load finishes.
// Never disable native lighting or publish an unshadowed default sun in that interval.
inline bool MapLightingReady(const Scene& authored,const std::string& map,bool geometryReady) {
    return geometryReady && !map.empty() && authored.map==map;
}
// Global world controls also apply when Relight runs without an Environment scene.
inline void ApplyGlobalLighting(Scene& out,const Environment::WorldLook& world) {
    auto value=[&](const char* key,unsigned component,float fallback){
        const auto i=world.fields.find(key);
        return i!=world.fields.end()&&i->second.size()>component?float(i->second[component]):fallback;
    };
    const Vec3 tint{value("lightColor",0,255)/255,value("lightColor",1,255)/255,value("lightColor",2,255)/255};
    const float amount=(std::max)(0.f,value("lightAmount",0,1));
    out.intensity*=amount;
    if(tint.x!=1.f||tint.y!=1.f||tint.z!=1.f)
        for(auto& light:out.lights)light.color={light.color.x*tint.x,light.color.y*tint.y,light.color.z*tint.z};
    out.sunColor={out.sunColor.x*tint.x,out.sunColor.y*tint.y,out.sunColor.z*tint.z};
    out.sun*=amount*(std::max)(0.f,value("sunBrightness",0,1));
    if(value("skyTint",0,0)!=0)out.skyColor={out.skyColor.x*value("skyColor",0,255)/255,
        out.skyColor.y*value("skyColor",1,255)/255,out.skyColor.z*value("skyColor",2,255)/255};
    out.skyColor={out.skyColor.x*tint.x,out.skyColor.y*tint.y,out.skyColor.z*tint.z};
    uint64_t hash=out.generation;
    auto add=[&](const void* p,size_t bytes){auto b=static_cast<const unsigned char*>(p);for(size_t i=0;i<bytes;++i)hash=(hash^b[i])*1099511628211ull;};
    // Include the control itself: lamp-only scenes can have a black sun and sky.
    add(&tint,sizeof(tint));add(&out.intensity,sizeof(out.intensity));
    add(&out.sun,sizeof(out.sun));add(&out.skyColor,sizeof(out.skyColor));
    out.generation=hash;
}
// Scene Objects must enter the same material/occlusion path as map lights. The
// display composite deliberately skips illumination after native relighting.
// Called on a fresh captured scene, after map-light choices and before VFX lights.
inline unsigned ApplySceneObjectLights(Scene& out,const std::vector<Environment::Object>& objects,double time) {
    if(!out.enabled || !std::isfinite(time))return 0;
    unsigned added=0,emitters=0;
    for(const auto& object:objects) {
        if(!object.enabled||!object.IsLight())continue;
        if(emitters++>=16)break;
        const unsigned samples=object.kind=="area"?4u:1u;
        Vec3 forward,right,up;LightBasis(object.angles,forward,right,up);
        for(unsigned sample=0;sample<samples;++sample) {
            Light light;
            light.identity="scene:"+std::to_string(object.id)+":"+std::to_string(sample);
            light.kind=object.kind=="point"?"light_omni":"light_spot";
            light.sceneObject=true;light.runtimeShadows=object.shadows;
            light.position=samples==1?object.position:Environment::AreaLightSample(
                object.position,right,up,object.studio.width,object.studio.height,int(sample));
            light.angles=object.angles;light.color=object.color;light.range=object.range;
            light.sourceRadius=(std::max)(16.f,object.studio.sourceRadius);
            light.outerAngle=object.cone*.5f;
            light.innerAngle=std::acos((std::min)(.9999f,std::cos(Environment::Radians(light.outerAngle))+.12f))/Environment::Radians(1);
            // Match the old intensity's diffuse energy halfway through its range;
            // native materials then supply their actual normals and BRDF.
            light.lumens=object.intensity*object.range*object.range/(80.f*samples);
            light.brightnessScale=Environment::StudioCue(object.studio,time);
            out.lights.push_back(std::move(light));++added;
        }
    }
    return added;
}
}
