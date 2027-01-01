#pragma once
R"HLSL(
// Filter shading normals only for the weather coating. The underlying lighting keeps its
// geometric normal, and same-sample depth/hard-corner rejection prevents silhouette halos.
// THE GROUND'S OWN FACING, seen at any angle. The shared reconstruction (SurfaceNormalAt) gives up
// when a pixel's neighbours lie far apart in the world and returns the direction to the eye. Ground
// seen at a grazing angle (down a slope, across a far yard) and treads seen from above (a pixel or
// two tall each) always have neighbours far apart, so snow was handed the eye's direction for a
// floor, found it too steep and left it bare, and came back as the eye moved.
// This one has no distance limit. Depth is affine across the screen on any plane, so for each axis
// it reads two pixels each way and takes the side whose depths run on in a straight line: that side
// is the same surface and the other one crosses an edge. (After J. Turanszki, "Improved normal
// reconstruction from depth", wickedengine.net 2019, and atyuwen, "Accurate Normal Reconstruction
// from Depth Buffer", atyuwen.github.io 2021.)
// (`pixel` is the depth texel's centre, DepthTexelCenter, and the steps are whole depth texels: read
// at frame pixels of a smaller depth, two of them were often the same texel and no side was straight.)
float3 CoatingBaseNormal(float2 pixel,float depth,uint sample,float3 center,float3 fallback){
    float3 t0=0,t1=0;float2 step=DepthTexelStep();
    bool ok=true;
    [loop]for(int a=0;a<2;++a){
        float2 s=a?float2(0,step.y):float2(step.x,0);
        float2 l1=pixel-s,l2=pixel-2*s,r1=pixel+s,r2=pixel+2*s;
        bool left=all(l2>.5)&&all(l2<dimensions.xy-.5),right=all(r2>.5)&&all(r2<dimensions.xy-.5);
        float dl1=0,dl2=0,dr1=0,dr2=0;
        if(left){
            uint s1,s2;float rl1=ReadRawSampleDepthSel(l1,sample,s1),rl2=ReadRawSampleDepthSel(l2,sample,s2);
            dl1=NormalizeDepth(rl1);dl2=NormalizeDepth(rl2);
            left=!IsSky(dl1)&&!IsSky(dl2)&&!IsViewmodelFromRaw(l1,rl1,s1)&&!IsViewmodelFromRaw(l2,rl2,s2);
        }
        if(right){
            uint s1,s2;float rr1=ReadRawSampleDepthSel(r1,sample,s1),rr2=ReadRawSampleDepthSel(r2,sample,s2);
            dr1=NormalizeDepth(rr1);dr2=NormalizeDepth(rr2);
            right=!IsSky(dr1)&&!IsSky(dr2)&&!IsViewmodelFromRaw(r1,rr1,s1)&&!IsViewmodelFromRaw(r2,rr2,s2);
        }
        if(!left&&!right){ok=false;break;}
        float el=left?abs(2*dl1-dl2-depth):1e30,er=right?abs(2*dr1-dr2-depth):1e30;
        float3 tv=el<er?center-World(l1,dl1):World(r1,dr1)-center;
        if(a==0)t0=tv;else t1=tv;
    }
    float3 res=fallback;
    if(ok){
        float3 n=cross(t0,t1);
        if(dot(n,n)>=1e-12){n=normalize(n);res=dot(n,camera.xyz-center)<0?-n:n;}
    }
    return res;
}
float3 CoatingNormalAt(float2 pixel,float depth,uint sample,float3 centerNormal,float3 center,bool viewmodel) {
    float worldPerPixel=2*length(center-camera.xyz)/max(1,dimensions.y*length(viewProjection[1].xyz));
    // Keep coating normal smoothing tight and corner-preserving: a wide 10px plane fit with a
    // loose angle gate bent vertical wall bases upward into floors (vertical top-down streaks) and
    // bent floors/car trunks near edges downward into walls (vanishing sand/snow at grazing angles).
    float radius=clamp(4/max(worldPerPixel,.001),1,4);
    float worldRadius=max(worldPerPixel*radius,.5);
    // The hands and weapon keep the shared normal (no coating lies on them).
    float3 base=viewmodel?centerNormal:CoatingBaseNormal(pixel,depth,sample,center,centerNormal);
    float3 filtered=FilterSurfaceNormalAt(pixel,depth,sample,false,base,radius,worldRadius*1.5,center,viewmodel);
    return (dot(filtered,base)<.90||(base.z<.45&&filtered.z>base.z+.06)||(base.z>.82&&filtered.z<.82))?base:filtered;
}
float3 CoatingNormal(float2 pixel,float depth,uint sample,float3 centerNormal) {
    uint sel;float raw=ReadRawSampleDepthSel(pixel,sample,sel);
    bool viewmodel=IsViewmodelFromRaw(pixel,raw,sel);
    return CoatingNormalAt(pixel,depth,sample,centerNormal,ReceiverPositionRaw(pixel,depth,raw,viewmodel),viewmodel);
}
float CoatingDetailFade(float footprint,float frequency) { return 1-smoothstep(.25,1,footprint*frequency); }
float CoatingCoverage(float amount,float noise,float softness) {
    float threshold=1-(1+softness)*amount;
    return smoothstep(threshold,threshold+softness,noise)*saturate(amount*8);
}
)HLSL"
