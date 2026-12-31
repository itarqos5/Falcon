// Structural source patches and the fallback ladder's function cuts (translate.py's structural_patches, CUTS, cut).

#include "sm3_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace falcon::sm3::detail {

// ---- cap_wet_smoothness / patch_wet_reflection -------------------------------------------------

static const char* const WET_SMOOTHNESS_CAP = "0.65";

static std::string capWetSmoothness(std::string src) {
    const std::regex pattern = compileRe(R"rx(\b([A-Za-z_]\w*)\s*=\s*mix\s*\()rx");
    struct Edit {
        std::size_t start, end;
        std::string text;
    };
    std::vector<Edit> edits;
    for (const Match& m : finditer(src, pattern)) {
        const std::string var = m.str(1);
        if (toLower(var).find("smoothness") == std::string::npos) continue;
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        const std::vector<std::string> args = splitArgs(src.substr(openAt + 1, end - openAt - 1));
        if (args.size() != 3 || trim(args[0]) != var) continue;
        if (!fullMatch(trim(args[1]), compileRe(R"rx(1(?:\.0*)?|vec3\s*\(\s*1(?:\.0*)?\s*\))rx"))) continue;
        const std::string weight = trim(args[2]);
        if (toLower(weight).find("wet") == std::string::npos) continue;
        std::size_t semi = end + 1;
        while (semi < src.size() && (src[semi] == ' ' || src[semi] == '\t')) ++semi;
        if (semi >= src.size() || src[semi] != ';') continue;
        edits.push_back({m.pos, semi + 1, var + " = max(" + var + ", " + WET_SMOOTHNESS_CAP + " * (" + weight + "));"});
    }
    for (auto it = edits.rbegin(); it != edits.rend(); ++it)
        src = src.substr(0, it->start) + it->text + src.substr(it->end);
    return src;
}

static std::string patchWetReflection(std::string src) {
    if (src.find("falconWet") != std::string::npos || !searchRe(src, compileRe(R"rx(\bwetness\b)rx")))
        return src;
    Match reflected;
    if (!searchRe(src,
                  compileRe(R"rx(\b([A-Za-z_]\w*)\s*=\s*normalize\s*\(\s*reflect\s*\(\s*-?\s*([A-Za-z_]\w*)\s*,\s*([A-Za-z_]\w*)\s*\))rx"),
                  &reflected) ||
        !searchRe(src, compileRe(R"rx(\b[A-Za-z_]\w*\.smoothness\b)rx")))
        return src;
    const std::string reflVar = reflected.str(1), dirVar = reflected.str(2), normalVar = reflected.str(3);

    auto nearestField = [&](const std::string& field, std::size_t at) -> std::optional<std::string> {
        const auto found = finditer(src, compileRe(R"rx(\b([A-Za-z_]\w*)\.)rx" + field + R"rx(\b)rx"));
        if (found.empty()) return std::nullopt;
        const Match* best = &found.front();
        std::size_t bestDist = best->pos > at ? best->pos - at : at - best->pos;
        for (const Match& m : found) {
            const std::size_t d = m.pos > at ? m.pos - at : at - m.pos;
            if (d < bestDist) {
                best = &m;
                bestDist = d;
            }
        }
        return best->str(1);
    };

    const std::regex mixPattern = compileRe(
        R"rx(^([ \t]*)([A-Za-z_]\w*)\s*=\s*mix\s*\(\s*\2\s*,\s*([^;]+?)\s*,\s*vec3\s*\(\s*saturate\s*\(\s*([A-Za-z_]\w*)\s*\)\s*\)\s*\)\s*;)rx",
        true);
    const auto matches = finditer(src, mixPattern);
    for (auto it = matches.rbegin(); it != matches.rend(); ++it) {
        const Match& m = *it;
        const std::string indent = m.str(1), out = m.str(2);
        const std::string after = src.substr(m.end());
        Match add;
        if (!matchStart(after,
                        compileRe(R"rx(\s*)rx" + escapeRe(out) + R"rx(\s*\+=\s*([^;]*\.metalness[^;]*);)rx"), &add))
            continue;
        Match metal;
        if (!searchRe(add.str(1), compileRe(R"rx(\b([A-Za-z_]\w*)\.metalness\b)rx"), &metal)) continue;
        const auto surfaceOpt = nearestField("smoothness", m.pos);
        if (!surfaceOpt) continue;
        const std::string surface = *surfaceOpt;
        const auto waterOpt = nearestField("water", m.pos);
        std::string sky;
        const bool hasSkylight = searchRe(src, compileRe(R"rx(\bcolorSkylight\b)rx"));
        const bool hasSkyUp = searchRe(src, compileRe(R"rx(\bcolorSkyUp\b)rx"));
        if (hasSkylight && hasSkyUp) sky = "mix(colorSkylight,colorSkyUp,0.65)";
        else if (hasSkyUp) sky = "colorSkyUp";
        else if (hasSkylight) sky = "colorSkylight";
        else sky = "vec3(0.0)";
        std::vector<std::string> mask = {
            "saturate((" + surface + ".smoothness-0.60)*20.0)",
            "saturate(wetness*1.5)",
            "(1.0-" + metal.str(1) + ".metalness)"};
        if (waterOpt) mask.push_back("(1.0-step(0.5," + *waterOpt + ".water))");
        std::vector<std::string> lines = {
            indent + "float falconWet = " + join(mask, "*") + ";",
            indent + "if(falconWet>0.001)",
            indent + "  {",
            indent + "    vec3 falconRefl=normalize(" + reflVar + ");",
            indent + "    float falconFres=0.10+0.90*pow(1.0-saturate(dot(normalize(" + normalVar + "),normalize(" +
                dirVar + "))),5.0);",
            indent + "    vec3 falconSky=" + sky + ";"};
        if (searchRe(src, compileRe(R"rx(\bcolorSunlight\b)rx")) &&
            searchRe(src, compileRe(R"rx(\bworldLightVector\b)rx")))
            lines.push_back(indent + "    falconSky+=colorSunlight*pow(saturate(dot(falconRefl,worldLightVector)),24.0)*0.25;");
        lines.push_back(indent + "    falconSky*=mix(0.55,1.0,saturate(falconRefl.y*0.5+0.5));");
        lines.push_back(indent + "    " + out + "=mix(" + out + ",falconSky*0.20,saturate(falconWet*falconFres*0.55));");
        lines.push_back(indent + "  }");
        src = src.substr(0, m.end()) + "\n" + join(lines, "\n") + "\n" + src.substr(m.end());
    }
    return src;
}

// ---- compute-produced lighting fallbacks -------------------------------------------------------

static const char* const FALLBACK_SHADOW = R"glsl(float falconFallbackShadow(vec3 falconWorldPos, vec3 falconNormal) {
    vec4 falconClip = shadowProjection * (shadowModelView * vec4(falconWorldPos + falconNormal * 0.06, 1.0));
    vec3 falconSc = falconClip.xyz / falconClip.w * 0.5 + 0.5;
    if (any(lessThan(falconSc, vec3(0.0))) || any(greaterThan(falconSc, vec3(1.0)))) return 1.0;
    float falconSd = textureLod(shadowtex0, falconSc.xy, 0.0).r;
    return step(falconSc.z - 0.0015, falconSd);
}
)glsl";

static const char* const FALLBACK_UNPACK = R"glsl(vec2 falconFallbackUnpack2x8(float falconData) {
    float falconBits = floor(clamp(falconData, 0.0, 1.0) * 65535.0);
    return vec2(mod(falconBits, 256.0), mod(floor(falconBits / 256.0), 256.0)) / 255.0;
}
)glsl";

static std::string fallbackAmbient(const std::string& scale) {
    std::string s = std::string(FALLBACK_SHADOW) + FALLBACK_UNPACK + R"glsl(
vec3 falconFallbackAmbient(float falconPackedLm, vec3 falconNormal, mat4x3 falconPalette, vec3 falconWorldPos, float falconVertexAO) {
    vec2 falconLm = clamp(falconFallbackUnpack2x8(falconPackedLm), 0.0, 1.0);
    float falconSky = falconLm.y * falconLm.y;
    float falconBlock = falconLm.x * falconLm.x;
    float falconUp = clamp(falconNormal.y, -1.0, 1.0);
    vec3 falconToSun = normalize(vec3(shadowModelView[0][2], shadowModelView[1][2], shadowModelView[2][2]));
    float falconFacing = clamp(dot(falconNormal, falconToSun), 0.0, 1.0);
    float falconLit = falconFallbackShadow(falconWorldPos, falconNormal);
    float falconAo = clamp(clamp(falconVertexAO, 0.0, 1.0) * clamp(falconVertexAO, 0.0, 1.0) * 0.9 + 0.1, 0.1, 1.0);
    vec3 falconAmbient = falconPalette[2] * (0.32 + 0.18 * falconUp);
    vec3 falconDirect = falconPalette[0] * falconFacing * 0.9 * falconLit + falconPalette[1] * 0.15 * (0.5 + 0.5 * falconUp) * falconLit;
    return ((falconAmbient + falconDirect) * falconSky + falconPalette[3] * falconBlock * (0.22 + 0.10 * clamp(falconUp, 0.0, 1.0))) * falconAo;
}

vec3 falconFallbackScenePos(vec2 falconUvCoord, float falconDepth) {
    // Undo the TAAU downscale (uv spans 0..scale) and jitter before unprojecting, as the pack's screenToViewSpace().
    vec2 falconNdc = falconUvCoord / __FALCON_SCALE__ * 2.0 - 1.0;
    falconNdc -= taaOffset / __FALCON_SCALE__;
    vec4 falconView = gbufferProjectionInverse * vec4(falconNdc, falconDepth * 2.0 - 1.0, 1.0);
    return (gbufferModelViewInverse * vec4(falconView.xyz / falconView.w, 1.0)).xyz;
}
)glsl";
    return replaceAll(s, "__FALCON_SCALE__", scale);
}

static std::string fallbackWater() {
    return std::string(FALLBACK_SHADOW) + R"glsl(vec3 falconFallbackWaterLight(vec3 falconWorldPos, vec3 falconNormal, vec2 falconLmUv, vec3 falconSkyColor, float falconOcc) {
    vec2 falconLm = clamp(falconLmUv, 0.0, 1.0);
    float falconSky = falconLm.y * falconLm.y;
    float falconUp = clamp(falconNormal.y, -1.0, 1.0);
    vec3 falconToSun = normalize(vec3(shadowModelView[0][2], shadowModelView[1][2], shadowModelView[2][2]));
    float falconFacing = clamp(dot(falconNormal, falconToSun), 0.0, 1.0);
    float falconLit = falconFallbackShadow(falconWorldPos, falconNormal);
    vec3 falconAmbient = falconSkyColor * (0.34 + 0.20 * falconUp + falconFacing * 0.55 * falconLit);
    return falconAmbient * falconSky * falconOcc;
}
)glsl";
}

static std::string patchComputeLighting(std::string src) {
    if (src.find("falconFallbackAmbient") != std::string::npos) return src;
    if (!(searchRe(src, compileRe(R"rx(\bSphericalHarmonics\b)rx")) &&
          searchRe(src, compileRe(R"rx(\bReadLightSH\s*\(\s*colortex5\b)rx")) &&
          searchRe(src, compileRe(R"rx(\bProjectIrradiance\s*\(\s*)rx")) &&
          searchRe(src, compileRe(R"rx(\bReadLightAux\s*\(\s*colortex5\b)rx"))))
        return src;
    Match shVar, lmVar, normalVar, paletteVar, depthVar, outVar;
    if (!searchRe(src,
                  compileRe(R"rx(\bSphericalHarmonics\s+(\w+)\s*=\s*[^;]*\bReadLightSH\s*\(\s*colortex5\b)rx"),
                  &shVar))
        return src;
    if (!searchRe(src, compileRe(R"rx(\b\w+\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*colortex1\s*,)rx"),
                  &lmVar))
        return src;
    if (!searchRe(src, compileRe(R"rx(\bvec3\s+(\w+)\s*=\s*decodeNormal\s*\()rx"), &normalVar)) return src;
    if (!searchRe(src, compileRe(R"rx(\b(?:flat\s+)?in\s+mat4x3\s+(\w+)\s*;)rx"), &paletteVar)) return src;
    if (!searchRe(src, compileRe(R"rx(\blayout\s*\(\s*location\s*=\s*0\s*\)\s*out\s+vec4\s+(\w+)\s*;)rx"),
                  &outVar))
        return src;
    std::string depthName, uvName;
    if (searchRe(src,
                 compileRe(R"rx(\bfloat\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*depthtex0\s*,\s*(\w+))rx"),
                 &depthVar)) {
        depthName = depthVar.str(1);
        uvName = depthVar.str(2);
    } else {
        Match depthMatch, uvMatch;
        if (searchRe(src,
                     compileRe(R"rx(\bfloat\s+(\w+)\s*=\s*(?:texture|stex|texelFetch)\s*\(\s*depthtex0\s*\))rx"),
                     &depthMatch))
            depthName = depthMatch.str(1);
        if (searchRe(src, compileRe(R"rx(\bin\s+vec2\s+(\w+)\s*;)rx"), &uvMatch)) uvName = uvMatch.str(1);
    }
    if (depthName.empty() || uvName.empty()) return src;
    Match scale;
    const bool hasScale = searchRe(
        src, compileRe(R"rx(SphericalHarmonics\s+\w+\s*=\s*([0-9]+(?:\.[0-9]*)?)\s*!=\s*0\.5\s*\?)rx"), &scale);
    std::string helpers = fallbackAmbient(hasScale ? scale.str(1) : "0.5");
    if (!searchRe(src, compileRe(R"rx(\buniform\b[^;{}]*\btaaOffset\b)rx")))
        helpers = "uniform vec2 taaOffset;\n" + helpers;
    src = insertBeforeMain(src, helpers);
    src = subRe(src,
                compileRe(R"rx(\b(\w+)\s*=\s*ReadLightAux\s*\(\s*colortex5\s*,\s*ivec2\s*\(\s*gl_FragCoord\.xy\s*\)\s*\)\.y\s*;)rx"),
                "\\1 = 1.0;");
    const auto projects = finditer(src, compileRe(R"rx(\bProjectIrradiance\s*\()rx"));
    for (auto it = projects.rbegin(); it != projects.rend(); ++it) {
        const Match& m = *it;
        const std::size_t openAt = m.end() - 1;
        const std::size_t end = closingBrace(src, openAt);
        const std::vector<std::string> args = splitArgs(src.substr(openAt + 1, end - openAt - 1));
        if (args.size() != 2 || trim(args[0]) != shVar.str(1)) continue;
        Match tail;
        if (!matchStart(src.substr(end + 1), compileRe(R"rx([ \t]*\*[ \t]*(\w+)[ \t]*)rx"), &tail)) continue;
        const std::string replacement = "falconFallbackAmbient(" + lmVar.str(1) + ".z, " + normalVar.str(1) + ", " +
                                        paletteVar.str(1) + ", falconFallbackScenePos(" + uvName + ", " + depthName +
                                        "), " + outVar.str(1) + ".a)";
        src = src.substr(0, m.pos) + replacement + src.substr(end + 1 + tail.len);
    }
    return src;
}

static std::string patchComputeWaterLight(std::string src) {
    if (src.find("falconFallbackWaterLight") != std::string::npos) return src;
    Match call, paletteVar, lmVar, occVar;
    if (!searchRe(src,
                  compileRe(R"rx(\bgetLight\s*\(\s*(\w+)\s*\+\s*(\w+)\s*\*\s*([0-9]+(?:\.[0-9]*)?)\s*\))rx"),
                  &call))
        return src;
    if (!searchRe(src, compileRe(R"rx(\b(?:flat\s+)?in\s+mat4x3\s+(\w+)\s*;)rx"), &paletteVar)) return src;
    if (!searchRe(src, compileRe(R"rx(\bgetBlocklightMap\s*\(\s*[^,]+,\s*(\w+)\.x\s*\))rx"), &lmVar)) return src;
    if (!searchRe(src, compileRe(R"rx(\bfloat\s+(\w*[Oo]ccl\w*)\s*=)rx"), &occVar)) return src;
    Match skyIdx;
    const bool hasSky = searchRe(
        src,
        compileRe(R"rx(\bcube\s*\(\s*)rx" + escapeRe(lmVar.str(1)) + R"rx(\.y\s*\)\s*\*\s*)rx" +
                  escapeRe(paletteVar.str(1)) + R"rx(\s*\[\s*(\d+)\s*\])rx"),
        &skyIdx);
    const std::string index = hasSky ? skyIdx.str(1) : "2";
    const std::string replacement = "falconFallbackWaterLight(" + call.str(1) + ", " + call.str(2) + ", " + lmVar.str(1) +
                                    ", " + paletteVar.str(1) + "[" + index + "], " + occVar.str(1) + ")";
    src = src.substr(0, call.pos) + replacement + src.substr(call.pos + call.len);
    return insertBeforeMain(src, fallbackWater());
}

std::string structuralPatches(std::string& frag) {
    frag = capWetSmoothness(frag);
    frag = patchWetReflection(frag);
    frag = patchComputeLighting(frag);
    frag = patchComputeWaterLight(frag);
    return frag;
}

// ---- function cuts -----------------------------------------------------------------------------

static std::string flatSkyGi(const std::string& src, const std::vector<std::string>& names) {
    std::string sky = "vec3(0.0)";
    for (const char* cand : {"colorSkyUp", "colorSky", "skyColor", "ambientColor"}) {
        if (searchRe(src, compileRe(R"rx(\b)rx" + std::string(cand) + R"rx(\b)rx"))) {
            sky = cand;
            break;
        }
    }
    const std::string wet = searchRe(src, compileRe(R"rx(\bwetness\b)rx")) ? "wetness" : "0.0";
    const std::string light = names.size() > 6 ? names[6] : "0.0";
    const std::string result = sky + " * mix(" + light + " * " + light + ", (saturate(" + light +
                               " * 10.0) * saturate(" + light + " * 10.0)) * 8.0, " + wet + ") * 0.5";
    return (names.size() > 9 ? names[9] + " = 0.0; " : std::string()) + "return " + result + ";";
}

const std::vector<CutGroup>& cutGroups() {
    static const std::vector<CutGroup> groups = {
        {"volumetric fog",
         {{"vec4", "GetVolumetricFog", "vec3 vec2 vec3 vec3 vec3 float",
           "{5} = 1.0; return vec4(0.0, 0.0, 0.0, 1.0);", nullptr, "volumetric fog", true}}},
        {"volumetric clouds",
         {{"vec4", "renderClouds", "vec3 vec2 vec3 vec3 vec3", "{4} = vec3(0.0); return vec4(0.0, 0.0, 0.0, 1.0);",
           nullptr, "volumetric clouds", true},
          {"vec4", "GetVolumetricClouds", "int float float float float vec3 vec3 float float float float",
           "{2} = 1.0; return vec4(0.0);", nullptr, "volumetric clouds", false}}},
        {"ray-traced reflections",
         {{"vec4", "G", "float float vec3 vec3 vec3 vec3 vec3 float float",
           "{1} = 0.0; return vec4(0.0);", nullptr, "ray-traced reflections", true}}},
        {"screen-space water reflections",
         {{"vec4", "GetReflection",
           "vec3 vec3 vec3 vec3 float float sampler2D float float float float vec3 vec3 vec3 float",
           "vec3 r = normalize(reflect(nViewPos, normalM)); float up = clamp(r.y * 0.5 + 0.5, 0.0, 1.0); "
           "vec3 sky = mix(color * 0.35, color * 0.8 + shadowMult * 0.6, up); return vec4(sky, 1.0);",
           nullptr, "screen-space water reflections", true}}},
        {"ray-traced global illumination, flat sky ambient",
         {{"vec3", "C", "vec3 vec3 vec3 vec3 vec3 MaterialMask float vec2 float float", "",
           &flatSkyGi, "ray-traced global illumination, flat sky ambient", true},
          {"vec3", "G", "", "return vec3(0.0);", nullptr, "ray-traced global illumination, flat sky ambient",
           false}}},
        {"soft coloured shadow filtering and water caustics",
         {{"vec2", "ShadowFilterSurface", "ShadowReceiver bool float vec3",
           "{3} = vec3(1.0); return vec2(shadow2D(shadowtex1, vec3({0}.coord.xy, {0}.coord.z - {0}.bias)).x, 1.0);",
           nullptr, "soft coloured shadow filtering and water caustics", true},
          {"float", "WaterCausticReceiver", "sampler2D sampler2D mat4 mat4 vec3 vec3 float float", "return 1.0;",
           nullptr, "soft coloured shadow filtering and water caustics", false}}},
        {"screen-space water reflections and contact shadows",
         {{"vec4", "TraceWaterReflection", "vec3 vec3", "return vec4(0.0, 0.0, 0.0, 0.0);", nullptr,
           "screen-space water reflections and contact shadows", true},
          {"vec3", "ApplyMainOpaqueShadowContract", "vec3 vec2 vec2 vec4 vec4 Endpoint vec2", "return {0};", nullptr,
           "screen-space water reflections and contact shadows", false}}},
        {"volumetric fog and air scattering",
         {{"VolumeSample", "IntegrateVolume",
           "float float float float vec3 mat4 mat4 mat4 vec3 vec3 vec3 vec3 vec3 vec3 vec3 float float vec3 float float "
           "float float float",
           "VolumeSample s; s.scattering = vec3(0.0); s.transmittance = 1.0; s.spectralTransmission = vec3(1.0); return s;",
           nullptr, "volumetric fog and air scattering", true}}},
        {"held-item light",
         {{"vec3", "HandheldLightContribution", "vec3 vec3 vec3", "return vec3(0.0);", nullptr, "held-item light", true}}},
        {"cloud shadows",
         {{"float", "FoxySurfaceCloudShadow", "vec3 float float", "return 1.0;", nullptr, "cloud shadows", true}}},
        {"leaf shadow transmission",
         {{"vec4", "ShadowEvaluateSurface", "ShadowReceiver bool float bool float float",
           "return ShadowEvaluate({0}, {1}, {2}, {4}, {5});", nullptr, "leaf shadow transmission", true}}},
    };
    return groups;
}

static std::string formatCutBody(const std::string& body, const std::vector<std::string>& names) {
    std::string out;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '{') {
            std::size_t j = i + 1;
            while (j < body.size() && std::isdigit(static_cast<unsigned char>(body[j]))) ++j;
            if (j < body.size() && body[j] == '}' && j > i + 1) {
                const std::size_t idx = static_cast<std::size_t>(std::atoi(body.substr(i + 1, j - i - 1).c_str()));
                if (idx < names.size()) out += names[idx];
                i = j;
                continue;
            }
        }
        out += body[i];
    }
    return out;
}

std::string cutSource(const std::string& srcIn, const std::vector<CutSpec>& functions, bool* found) {
    std::string src = srcIn;
    bool any = false;
    for (const CutSpec& spec : functions) {
        const std::regex re =
            compileRe(R"rx(\b)rx" + spec.kind + R"rx(\s+)rx" + spec.name + R"rx(\s*\(([^()]*)\)\s*\{)rx");
        const auto matches = finditer(src, re);
        for (auto it = matches.rbegin(); it != matches.rend(); ++it) {
            const Match& m = *it;
            std::vector<std::vector<std::string>> params;
            for (const std::string& raw : splitArgs(stripComments(m.str(1)))) {
                const std::string t = trim(raw);
                if (t.empty() || t == "void") continue;
                params.push_back(pythonSplit(t));
            }
            std::vector<std::string> types;
            bool badParam = false;
            for (const auto& p : params) {
                if (p.size() < 2) {
                    badParam = true;
                    break;
                }
                types.push_back(p[p.size() - 2]);
            }
            if (badParam) continue;
            if (join(types, " ") != spec.types) continue;
            std::vector<std::string> names;
            for (const auto& p : params) names.push_back(p.back());
            const std::size_t end = closingBrace(src, m.end() - 1);
            const std::string text = spec.bodyFn ? spec.bodyFn(src, names) : formatCutBody(spec.body, names);
            src = src.substr(0, m.end()) + " " + text + " " + src.substr(end);
            any = true;
        }
    }
    if (found != nullptr) *found = any;
    return src;
}

}  // namespace falcon::sm3::detail
