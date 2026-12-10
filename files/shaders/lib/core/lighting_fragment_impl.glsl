#if @useGPUShader4
    #extension GL_EXT_gpu_shader4: require
#endif

#if @lightingMethodClustered
    #include "lib/light/bindings.glsl"
#else
    #include "lib/light/bindings-legacy.glsl"
#endif

#include "lib/light/util.glsl"

uniform float near;
uniform vec2 screenRes;
uniform vec3 gridSize;

#if @pointShadowReceivers
uniform int pointShadowCount;
uniform bool pointShadowSoft;
uniform float pointShadowTexelSize;
uniform mat4 pointShadowViewToWorld;
uniform samplerCube pointShadowMap0;
uniform vec3 pointShadowPosition0;
uniform vec2 pointShadowRange0;
uniform samplerCube pointShadowMap1;
uniform vec3 pointShadowPosition1;
uniform vec2 pointShadowRange1;
uniform samplerCube pointShadowMap2;
uniform vec3 pointShadowPosition2;
uniform vec2 pointShadowRange2;
uniform samplerCube pointShadowMap3;
uniform vec3 pointShadowPosition3;
uniform vec2 pointShadowRange3;
float pointShadowCompare(samplerCube depthMap, vec3 delta, vec2 range) {
    float z = max(max(abs(delta.x), abs(delta.y)), abs(delta.z));
    if (z <= range.x || z >= range.y) return 1.0;
    float receiver = range.y / (range.y - range.x) * (1.0 - range.x / z);
    float bias = max(0.000002, range.x * 0.15 / (z * z));
    if (!pointShadowSoft)
        return step(receiver - bias, textureCube(depthMap, delta).r);

    // Filter in angular space, not in face UVs, so taps can cross cube seams.
    vec3 dir = normalize(delta);
    vec3 axis = abs(dir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    vec3 tangent = normalize(cross(axis, dir));
    vec3 bitangent = cross(dir, tangent);
    float angularStep = 3.0 * pointShadowTexelSize;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec3 tap = normalize(dir + angularStep * (float(x) * tangent + float(y) * bitangent));
            // Cubemap stores perspective depth along its dominant axis, not radial distance.
            float tapZ = length(delta) * max(max(abs(tap.x), abs(tap.y)), abs(tap.z));
            if (tapZ <= range.x || tapZ >= range.y) {
                sum += 1.0;
                continue;
            }
            float tapDepth = range.y / (range.y - range.x) * (1.0 - range.x / tapZ);
            float tapBias = max(0.000002, range.x * 0.15 / (tapZ * tapZ));
            sum += step(tapDepth - tapBias, textureCube(depthMap, tap).r);
        }
    }
    return sum / 9.0;
}
float localShadow(PointLight light, vec3 viewPos) {
    vec3 delta = (pointShadowViewToWorld * vec4(viewPos - light.position.xyz, 0.0)).xyz;
    if (pointShadowCount > 0 && distance(light.position.xyz, pointShadowPosition0) < 0.01)
        return pointShadowCompare(pointShadowMap0, delta, pointShadowRange0);
    if (pointShadowCount > 1 && distance(light.position.xyz, pointShadowPosition1) < 0.01)
        return pointShadowCompare(pointShadowMap1, delta, pointShadowRange1);
    if (pointShadowCount > 2 && distance(light.position.xyz, pointShadowPosition2) < 0.01)
        return pointShadowCompare(pointShadowMap2, delta, pointShadowRange2);
    if (pointShadowCount > 3 && distance(light.position.xyz, pointShadowPosition3) < 0.01)
        return pointShadowCompare(pointShadowMap3, delta, pointShadowRange3);
    return 1.0;
}
#endif

void doLighting(vec2 screenCoord, vec3 viewPos, vec3 viewNormal, float shininess, float shadowing, out vec3 diffuseLight, out vec3 ambientLight, out vec3 specularLight) {
    vec3 viewDir = normalize(viewPos);
    shininess = max(shininess, 1e-4);

    diffuseLight = vec3(0.0);
    ambientLight = vec3(0.0);
    specularLight = vec3(0.0);

    calcDirectionalLighting(sun, viewDir, viewNormal, shininess, diffuseLight, ambientLight, specularLight);

    diffuseLight *= shadowing;
    specularLight *= shadowing;

#if @lightingMethodClustered
    LightGrid grid = lightGrid[getClusterTileIndex(screenRes, gridSize, near, screenCoord, viewPos.z)];
    for (uint i = 0u; i < grid.count; ++i) {
        PointLight light = pointLight[lightIndexList[grid.offset + i]];
#else
    for (int i = 0; i < PointLightCount; ++i) {
        PointLight light = PointLight(
            vec4(lcalcPosition(i), 1.0),
            vec4(lcalcDiffuse(i), 0.0),
            vec4(lcalcAmbient(i), 0.0),
            lcalcSpecular(i),
            lcalcConstantAttenuation(i),
            lcalcLinearAttenuation(i),
            lcalcQuadraticAttenuation(i),
            lcalcRadius(i)
        );
#endif

#if @pointShadowReceivers
        float visibility = localShadow(light, viewPos);
        light.diffuse *= visibility;
        light.specular *= visibility;
#endif
        calcPointLighting(light, viewDir, viewPos, viewNormal, shininess, diffuseLight, ambientLight, specularLight);
    }
}

#if @lightingMethodClustered
vec3 doSpecularLighting(vec2 screenCoord, vec3 viewPos, vec3 viewNormal) {
    vec3 specular = vec3(0.0);
    vec3 viewDir = normalize(viewPos);
    float shininess = 50.0;

    LightGrid grid = lightGrid[getClusterTileIndex(screenRes, gridSize, near, screenCoord, viewPos.z)];
    for (uint i = 0u; i < grid.count; ++i) {
        PointLight light = pointLight[lightIndexList[grid.offset + i]];

        vec3 lightPos = light.position.xyz - viewPos;
        float lightDistance = length(lightPos);
        vec3 lightDir = lightPos / lightDistance;
        float attenuation = calcAttenuation(light, lightDistance) * clusterFade(viewPos, light.radius);
        #if @pointShadowReceivers
        attenuation *= localShadow(light, viewPos);
        #endif
        specular += light.specular.xyz * specularIntensity(viewNormal, viewDir, shininess, lightDir) * attenuation;
    }

    return specular;
}
#else
vec3 doSpecularLighting(vec2 screenCoord, vec3 viewPos, vec3 viewNormal) { return vec3(0.0); }
#endif
