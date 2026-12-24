/* Evaluate the cast on the combined material, before rain and blood. */
#define PORT_COLOR(sample) \
"  { float3 base=saturate(" sample ".rgb), c=saturate(col.rgb);\n" \
"    float warm=min(c.r-c.g*.98,c.r-c.b*1.45);\n" \
"    float amount=smoothstep(.012,.06,c.r)*smoothstep(.10,.32,warm/max(.001,c.r));\n" \
"    float3 tint=base/max(.012,dot(base,float3(.30,.59,.11)));\n" \
"    tint=lerp(float3(1,1,1),clamp(tint,.68,1.32),.78);\n" \
"    float light=dot(c,float3(.31,.53,.16));\n" \
"    col.rgb=lerp(col.rgb,light*tint*float3(.90,.97,1.04),amount); }\n"
