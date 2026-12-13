#version 460
#extension GL_EXT_nonuniform_qualifier : require
#ifdef RT
#extension GL_EXT_ray_query : require
#extension GL_EXT_buffer_reference : require
layout(set = 0, binding = 2) uniform accelerationStructureEXT tlas;
// Same 32-byte vertices as rasterization, starting at the opaque material group for this BLAS pose.
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer VertexData { vec4 attributes[]; };
struct HitMaterial { vec4 color; VertexData vertices; uint slot; uint pad; };
layout(std430, set = 0, binding = 3) readonly buffer Materials { HitMaterial materials[]; };
#endif
#include "common.glsl"
#include "water.glsl"
#include "enhanced.glsl"
layout(set = 0, binding = 0) uniform sampler2D tex[];
layout(location = 0) in vec3 vNrm;
layout(location = 1) in vec2 vUv;
layout(location = 2) in float vDist;
layout(location = 3) in vec3 vWorld;
layout(location = 4) in vec4 vCur;
layout(location = 5) in vec4 vPrev;
layout(location = 0) out vec4 oColor;
#ifdef MOTION
layout(location = 1) out vec2 oMotion;
layout(location = 2) out float oReactive;
#endif

#ifdef RT
float sun_visibility(vec3 P, vec3 L) {
    rayQueryEXT q;
    rayQueryInitializeEXT(q, tlas, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT, 0xFF, P, 0.008, L, 400.0);
    while (rayQueryProceedEXT(q)) {}
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1.0 : 0.0;
}

// Closest hit, not first candidate: return textured radiance and a distance-weighted occlusion term.
vec4 trace_surface(vec3 P, vec3 D, float radius, vec3 L, vec3 amb, vec3 sun, bool bounce) {
    rayQueryEXT q;
    rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xFF, P, 0.01, D, radius);
    while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) return vec4(0.0);
    float distanceHit = rayQueryGetIntersectionTEXT(q, true);
    float weight = 1.0 - smoothstep(0.0, radius, distanceHit);
    if (!bounce) return vec4(0.0, 0.0, 0.0, weight);
    uint id = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)) + uint(rayQueryGetIntersectionGeometryIndexEXT(q, true));
    HitMaterial mat = materials[id];
    uint first = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true)) * 6u;
    vec2 bary = rayQueryGetIntersectionBarycentricsEXT(q, true);
    vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    vec4 a = mat.vertices.attributes[first] * w.x + mat.vertices.attributes[first + 2] * w.y + mat.vertices.attributes[first + 4] * w.z;
    vec4 b = mat.vertices.attributes[first + 1] * w.x + mat.vertices.attributes[first + 3] * w.y + mat.vertices.attributes[first + 5] * w.z;
    vec3 normal = normalize(transpose(mat3(rayQueryGetIntersectionWorldToObjectEXT(q, true))) * vec3(a.w, b.xy));
    float lod = max(0.0, log2(1.0 + distanceHit * 0.18));
    vec3 color = mat.color.rgb * textureLod(tex[nonuniformEXT(mat.slot)], b.zw, lod).rgb;
    if (dot(normal, L) < 0.0) normal = -normal;
    float direct = dot(normal, L) * sun_visibility(P + D * distanceHit + normal * 0.015, L);
    return vec4(color * (amb + sun * direct), weight);
}

// Fixed world directions project a separate silhouette per ray. Rotate the cosine samples per pixel instead.
vec3 indirect(vec3 N, vec3 L, vec3 amb, vec3 sun, bool ultra) {
    float fade = 1.0 - smoothstep(16.0, ultra ? 70.0 : 38.0, vDist);
    if (fade <= 0.0) return amb;
    vec3 T = normalize(cross(abs(N.y) < 0.95 ? vec3(0, 1, 0) : vec3(0, 0, 1), N));
    vec3 B = cross(N, T);
    vec3 sum = vec3(0.0);
    int count = ultra ? 4 : 2;
    float rotation = eg_jitter(gl_FragCoord.xy);
    float offset = eg_jitter(gl_FragCoord.yx);
    for (int i = 0; i < count; ++i) {
        float angle = 6.2831853 * (rotation + float(i) / float(count));
        float r2 = (float(i) + offset) / float(count);  // equal-area strata on the projected disk
        vec3 D = sqrt(1.0 - r2) * N + sqrt(r2) * (cos(angle) * T + sin(angle) * B);
        vec4 hit = trace_surface(vWorld + N * 0.015, D, ultra ? 3.0 : 1.6, L, amb, sun, ultra);
        sum += mix(amb, hit.rgb * 0.42, hit.a);
    }
    return mix(amb, sum / float(count), 0.62 * fade);
}
#endif

void main() {
    Cam c = cams[pc.params.z];
    uint flags = pc.params.y;
    bool ultra = (flags & 32u) != 0u;
    int finish = int((flags >> 7) & 3u);
    vec3 eye = -transpose(mat3(c.view)) * c.view[3].xyz;
    vec3 L = -c.lightDir.xyz;
    vec3 V = normalize(eye - vWorld);
    vec3 horizon = c.fogColor.w > 0.5 ? c.fogColor.rgb : vec3(0.62, 0.75, 0.9);
    vec3 col;
    if ((flags & 8u) != 0u) {
        float tm = c.fogRange.z;
        vec3 b0 = texture(tex[nonuniformEXT(pc.params.x)], water_uv(vUv, tm, 0)).rgb;
        vec3 b1 = texture(tex[nonuniformEXT(pc.params.x)], water_uv(vUv, tm, 1)).rgb;
        float height;
        vec3 N = water_normal(b0, b1, vWorld, tm, vDist, height);
        vec4 reflected = vec4(0.0);
#ifdef RT
        reflected = trace_surface(vWorld + vec3(0, 0.025, 0), reflect(-V, N), 250.0, L, c.amb.rgb, c.dif.rgb, true);
#endif
        col = water_shade(b0, b1, vWorld, eye, L, c.amb.rgb, c.dif.rgb, horizon, N, height, reflected);
    } else {
        float relief = uintBitsToFloat(pc.params.w);
        vec3 n = normalize(vNrm);
        float sh = 1.0;
        vec2 uv = vUv;
        if (relief != 0.0) uv = eg_parallax(tex[nonuniformEXT(pc.params.x)], vUv, vWorld, eye, relief, vDist, L, n, sh);
        vec4 t;
        if ((flags & 2u) != 0u) {
            // Sky faces share the repeating world sampler. Never filter across opposite face edges.
            vec2 edge = 0.5 / vec2(textureSize(tex[nonuniformEXT(pc.params.x)], 0));
            t = textureLod(tex[nonuniformEXT(pc.params.x)], clamp(uv, edge, 1.0 - edge), 0.0);
        } else t = textureGrad(tex[nonuniformEXT(pc.params.x)], uv, dFdx(vUv), dFdy(vUv));
        if (t.a < 0.5) discard;
        col = t.rgb * pc.color.rgb;
        if ((flags & 1u) == 0u) {
            if (dot(n, V) < 0.0) n = -n;
            float d = abs(dot(n, L));
            vec3 ambient = c.amb.rgb, sun = c.dif.rgb * sh;
#ifdef RT
            vec3 geometric = normalize(vNrm);
            if (dot(geometric, V) < 0.0) geometric = -geometric;
            if (d > 0.001) sun *= sun_visibility(vWorld + (dot(geometric, L) < 0.0 ? -geometric : geometric) * 0.015, L);
            ambient = indirect(geometric, L, ambient, c.dif.rgb, ultra);
#endif
            if (finish != 0) {
                vec3 R = reflect(-V, n);
                vec3 reflection = eg_environment(R);
#ifdef RT
                if (vDist < (ultra ? 80.0 : 30.0)) {
                    vec4 hit = trace_surface(vWorld + n * 0.015, R, ultra ? 120.0 : 50.0, L, c.amb.rgb, c.dif.rgb, true);
                    reflection = mix(reflection, hit.rgb, hit.a);
                }
#endif
                col = eg_finish(col, n, V, L, ambient, sun, reflection, finish);
            } else col *= ambient + sun * d;
            if ((flags & 64u) != 0u) col = eg_air(col, vWorld - eye, L);
        }
        if ((flags & 16u) != 0u) {
            vec4 cl = eg_clouds(eye, -V, L, c.amb.rgb, c.dif.rgb, horizon, c.fogRange.z, gl_FragCoord.xy, ultra);
            col = col * (1.0 - cl.a) + cl.rgb;
        }
    }
    if (c.fogColor.w > 0.5 && (flags & 2u) == 0u) {
        float f = clamp((c.fogRange.y - vDist) / (c.fogRange.y - c.fogRange.x), 0.0, 1.0);
        col = mix(c.fogColor.rgb, col, f);
    }
    if ((flags & 512u) != 0u) col = min(linear_srgb(col), vec3(12.5));
    oColor = vec4(col, pc.color.a);
#ifdef MOTION
    vec2 cur = vCur.xy / vCur.w;
    vec2 prev = vPrev.w > 1e-5 ? vPrev.xy / vPrev.w : cur;
    oMotion = vec2(prev.x - cur.x, cur.y - prev.y) * 0.5;
    oReactive = (flags & 8u) != 0u ? 0.75 : finish != 0 ? 0.32 : ((flags & 3u) == 1u || pc.color.a < 0.999) ? 0.85 : 0.0;
#endif
}
