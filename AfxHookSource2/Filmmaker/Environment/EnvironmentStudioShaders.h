#pragma once
R"HLSL(
// Both the surface renderer and GI injection use the same emitter/profile/projector evaluation.
int StudioSamples(int l) { return lightStudio[l].x>.5?4:1; }
float3 StudioPosition(int l,int sample) {
    float3 area=lightRightWidth[l].xyz*lightRightWidth[l].w*((sample&1)? .288675135:-.288675135)
        +lightUpHeight[l].xyz*lightUpHeight[l].w*((sample&2)? .288675135:-.288675135);
    return lightPositionRange[l].xyz+(lightStudio[l].x<.5?0:area);
}
float StudioPattern(int l,float3 p) {
    float3 delta=p-lightPositionRange[l].xyz;
    float forward=dot(delta,lightDirectionCone[l].xyz);
    int pattern=(int)lightStudio[l].y,profile=(int)lightStudio[l].z;
    float mask=(lightStudio[l].x>.5&&forward<=0)?0:1;
    [branch]if(mask>0&&(pattern!=0||profile!=0)){
        [branch]if(forward<=.001)mask=0;
        else{
            float tangent=sqrt(max(0,1-lightDirectionCone[l].w*lightDirectionCone[l].w))/max(.01,lightDirectionCone[l].w);
            float2 uv=float2(dot(delta,lightRightWidth[l].xyz),dot(delta,lightUpHeight[l].xyz))/max(1,forward*tangent);
            float2 q=uv*lightStudio[l].w;
            float2 edge=abs(frac(q*.5+.5)-.5);
            float m1=smoothstep(.04,.075,min(edge.x,edge.y));
            float m2=smoothstep(.15,.23,abs(frac(q.y*.5+.5)-.5));
            float m3=smoothstep(-.25,.35,sin(q.x*2.3+sin(q.y*1.7))*cos(q.y*3.1+sin(q.x)));
            float caustic=abs(sin(q.x*2+lightPatternTime[l].x)+sin(q.y*2.7-lightPatternTime[l].x*.8));
            float m4=.1+.9*pow(saturate(1-caustic),6);
            mask=pattern==1?m1:(pattern==2?m2:(pattern==3?m3:(pattern==4?m4:1)));
            float cosine=saturate(forward/max(length(delta),.001));
            float p1=pow(cosine,4),p2=pow(saturate(1-abs(cosine-.75)*4),2),p3=pow(saturate(1-abs(uv.y)),4)*saturate(1-abs(uv.x)*.25);
            mask*=profile==1?p1:(profile==2?p2:(profile==3?p3:1));
        }
    }
    return mask;
}
float StudioAttenuation(int l,int sample,float3 p,out float3 dir) {
    float3 delta=StudioPosition(l,sample)-p;
    float distance=length(delta);dir=delta/max(distance,.001);
    float attenuation=saturate(1-distance/lightPositionRange[l].w);attenuation*=attenuation;
    float cone=lightDirectionCone[l].w;
    if(cone>-1)attenuation*=smoothstep(cone,min(.9999,cone+.12),dot(-dir,lightDirectionCone[l].xyz));
    if(lightStudio[l].x>.5)attenuation*=saturate(dot(-dir,lightDirectionCone[l].xyz));
    return attenuation*StudioPattern(l,p)/StudioSamples(l);
}
)HLSL"
