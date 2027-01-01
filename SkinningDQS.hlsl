// D3D9 SM3 replacement source for SKIN2001. Compile as vs_3_0.
// c44-c97: vanilla 3x4 bone matrices; c98.x: DQS blend amount;
// c100 onward: two float4s per bone (real quaternion, dual quaternion).
float4 ModelViewProj[4] : register(c1);
float4 FogParam : register(c14);
float4 FogColor : register(c15);
float4 EyePosition : register(c16);
float4 Bones[54] : register(c44);
float4 DqsBlend : register(c98);
float4 DebugMode : register(c99);
float4 DqPalette[156] : register(c100);

struct VSInput {
    float4 position : POSITION0;
    float4 tangent : TANGENT0;
    float4 binormal : BINORMAL0;
    float4 normal : NORMAL0;
    float4 uv0 : TEXCOORD0;
    float4 uv1 : TEXCOORD1;
    float4 color : COLOR0;
    float4 weights : BLENDWEIGHT0;
    float4 indices : BLENDINDICES0;
};
struct VSOutput {
    float4 color : COLOR0;
    float4 fog : COLOR1;
    float4 position : POSITION0;
    float2 uv0 : TEXCOORD0;
    float4 eye : TEXCOORD1;
    float4 eyePosition : TEXCOORD2;
    float4 uv1 : TEXCOORD3;
    float3 tangent : TEXCOORD4;
    float3 binormal : TEXCOORD5;
    float3 normal : TEXCOORD6;
};

float4 QMul(float4 a, float4 b) {
    return float4(a.x*b.x-dot(a.yzw,b.yzw), a.x*b.yzw+b.x*a.yzw+cross(a.yzw,b.yzw));
}
float4 BoneReal(int bone) { return DqPalette[bone * 3]; }
float4 BoneDual(int bone) { return DqPalette[bone * 3 + 1]; }
float4 BoneMeta(int bone) { return DqPalette[bone * 3 + 2]; }
float3 DqsPosition(float3 p, int4 bi, float4 w, out bool valid) {
    float4 m0=BoneMeta(bi.x), m1=BoneMeta(bi.y), m2=BoneMeta(bi.z), m3=BoneMeta(bi.w);
    valid=(w.x<=0 || m0.y>0.5) && (w.y<=0 || m1.y>0.5) && (w.z<=0 || m2.y>0.5) && (w.w<=0 || m3.y>0.5);
    if (!valid) return p;
    float4 q0=BoneReal(bi.x), q1=BoneReal(bi.y), q2=BoneReal(bi.z), q3=BoneReal(bi.w);
    float4 d0=BoneDual(bi.x), d1=BoneDual(bi.y), d2=BoneDual(bi.z), d3=BoneDual(bi.w);
    float4 refq=q0;
    if (w.y > w.x) refq=q1;
    if (w.z > max(w.x,w.y)) refq=q2;
    if (w.w > max(w.x,max(w.y,w.z))) refq=q3;
    float s0=dot(refq,q0)<0 ? -1 : 1;
    float s1=dot(refq,q1)<0 ? -1 : 1;
    float s2=dot(refq,q2)<0 ? -1 : 1;
    float s3=dot(refq,q3)<0 ? -1 : 1;
    float4 qr=w.x*s0*q0+w.y*s1*q1+w.z*s2*q2+w.w*s3*q3;
    float4 qd=w.x*s0*d0+w.y*s1*d1+w.z*s2*d2+w.w*s3*d3;
    float inv=rsqrt(max(dot(qr,qr),1e-12));
    qr*=inv;
    qd*=inv;
    qd-=qr*dot(qr,qd);
    float scale=w.x*m0.x+w.y*m1.x+w.z*m2.x+w.w*m3.x;
    float totalWeight=dot(w,1.0.xxxx);
    float4 conjugate=float4(qr.x,-qr.yzw);
    float4 rotated=QMul(QMul(qr,float4(0,p)),conjugate);
    float4 translation=QMul(qd,conjugate);
    return rotated.yzw*scale+2*translation.yzw*totalWeight;
}
float3 LbsPosition(float3 p, int4 row, float4 w) {
    float4 hp=float4(p,1);
    float3 a=float3(dot(Bones[row.x],hp),dot(Bones[row.x+1],hp),dot(Bones[row.x+2],hp));
    float3 b=float3(dot(Bones[row.y],hp),dot(Bones[row.y+1],hp),dot(Bones[row.y+2],hp));
    float3 c=float3(dot(Bones[row.z],hp),dot(Bones[row.z+1],hp),dot(Bones[row.z+2],hp));
    float3 d=float3(dot(Bones[row.w],hp),dot(Bones[row.w+1],hp),dot(Bones[row.w+2],hp));
    return a*w.x+b*w.y+c*w.z+d*w.w;
}
float3 LbsDirection(float3 v, int4 row, float4 w) {
    float3 a=float3(dot(Bones[row.x].xyz,v),dot(Bones[row.x+1].xyz,v),dot(Bones[row.x+2].xyz,v));
    float3 b=float3(dot(Bones[row.y].xyz,v),dot(Bones[row.y+1].xyz,v),dot(Bones[row.y+2].xyz,v));
    float3 c=float3(dot(Bones[row.z].xyz,v),dot(Bones[row.z+1].xyz,v),dot(Bones[row.z+2].xyz,v));
    float3 d=float3(dot(Bones[row.w].xyz,v),dot(Bones[row.w+1].xyz,v),dot(Bones[row.w+2].xyz,v));
    return normalize(a*w.x+b*w.y+c*w.z+d*w.w);
}
VSOutput main(VSInput i) {
    VSOutput o;
    float4 w=float4(i.weights.y,i.weights.x,i.weights.z,1-dot(i.weights.xyz,1));
    int4 row=(int4)(floor(i.indices.yzxw*765.01));
    int4 bi=row/3;
    float3 lbs=LbsPosition(i.position.xyz,row,w);
    bool dqsValid;
    float3 dqs=DqsPosition(i.position.xyz,bi,w,dqsValid);
    float armStrength=dot(w,float4(BoneMeta(bi.x).z,BoneMeta(bi.y).z,BoneMeta(bi.z).z,BoneMeta(bi.w).z));
    float alpha=dqsValid ? saturate(DqsBlend.x*armStrength) : 0.0;
    float3 skinned=lerp(lbs,dqs,alpha);
    if (DebugMode.x>0.5 && alpha>0.0) skinned=lbs+(dqs-lbs)*alpha*5.0;
    float4 hp=float4(skinned,1);
    o.position=float4(dot(ModelViewProj[0],hp),dot(ModelViewProj[1],hp),dot(ModelViewProj[2],hp),dot(ModelViewProj[3],hp));
    o.tangent=LbsDirection(i.tangent.xyz,row,w);
    o.binormal=LbsDirection(i.binormal.xyz,row,w);
    o.normal=LbsDirection(i.normal.xyz,row,w);
    float difference=length(dqs-lbs);
    o.color=DebugMode.x>0.5 ? (dqsValid ? float4(0.2+0.8*saturate(difference*2.0),0,0,1) : float4(0,0,1,1)) : saturate(i.color);
    o.fog.xyz=FogColor.xyz;
    float z=o.position.z;
    float depth=length(float3(o.position.xy,o.position.w-o.position.z));
    o.fog.w=exp(log(saturate(1-saturate((FogParam.x-depth)/FogParam.y)))*FogParam.z);
    o.uv0=i.uv0.xy;
    o.eye=hp;
    o.eyePosition=EyePosition;
    o.uv1=i.uv1;
    
    return o;
}
