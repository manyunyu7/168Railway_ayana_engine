#include "engine/world/train_visual.h"
#include "engine/world/asset_catalog.h"
#include "engine/world/sway.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

// KRL berkabin (Kuha/Tc) — cermin KRL_BERKABIN di ppka-wannabe-2/src/tiga/armada.ts
static bool krlBerkabin(const std::string& m) { return m == "nryJr205KuhaBadan" || m == "nkJr205KuhaBadan" || m == "nkTm6000TcBadan" || m == "inkaCli225TcBadan"; }

namespace eng {

namespace {

// keretaVisual3d.ts / dunia3dKonst.ts light constants
constexpr float KORONA_BAKU = 0.22f, KORONA_LEBAR = 1.9f, KORONA_PX = 7, KORONA_MAKS = 0.24f, KORONA_MAJU = 0.12f;
constexpr unsigned WARNA_LAMPU_BAKU = 0xffe9b0, WARNA_AKHIRAN = 0xff2f1c;
// uji3dSemboyan21.ts UKUR_S21
constexpr float S21_TINGGI = 1.54f, S21_MASUK = 0.38f, S21_LENGAN = 0.09f, S21_PELAT = 0.34f, S21_TEBAL = 0.012f, S21_KACA = 0.155f;
constexpr float S21_RUMAH_X = 0.24f, S21_RUMAH_Y = 0.30f, S21_RUMAH_Z = 0.22f;

mat4 rotationZ(float a) { return quat::axisAngle({0, 0, 1}, a).toMat4(); }

AABB transformedBounds(const AABB& b, const mat4& m) {
  AABB r;
  for (int c = 0; c < 8; ++c)
    r.expand(m.transformPoint({c & 1 ? b.max.x : b.min.x, c & 2 ? b.max.y : b.min.y, c & 4 ? b.max.z : b.min.z}));
  return r;
}

vec3 hex(unsigned v) { return {((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f}; }

// texKabut: white radial gradient in alpha (0.95 centre, 0.38 at 40 %, 0 at the edge) — as signal_visual.cpp
rhi::Texture makeCoronaTexture() {
  const int S = 64; std::vector<uint8_t> px((size_t)S * S * 4);
  for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) {
    float d = std::hypot((float)x + 0.5f - S / 2.f, (float)y + 0.5f - S / 2.f) / (S / 2.f);
    float a = d < 0.4f ? 0.95f + (0.38f - 0.95f) * (d / 0.4f) : d < 1 ? 0.38f * (1 - (d - 0.4f) / 0.6f) : 0;
    uint8_t* o = &px[((size_t)y * S + x) * 4]; o[0] = o[1] = o[2] = 255; o[3] = (uint8_t)(a * 255);
  }
  return rhi::createTexture(S, S, rhi::Format::RGBA8, std::as_bytes(std::span(px)), true, false);
}

mat4 billboard(vec3 pos, vec3 eye, float size) {
  vec3 f = eye - pos; float l = length(f); f = l > 1e-6f ? f / l : vec3{0, 0, 1};
  vec3 r = cross({0, 1, 0}, f); float rl = length(r); r = rl > 1e-6f ? r / rl : vec3{1, 0, 0};
  vec3 u = cross(f, r);
  mat4 m;
  m.m[0][0] = r.x * size; m.m[0][1] = r.y * size; m.m[0][2] = r.z * size;
  m.m[1][0] = u.x * size; m.m[1][1] = u.y * size; m.m[1][2] = u.z * size;
  m.m[2][0] = f.x; m.m[2][1] = f.y; m.m[2][2] = f.z;
  m.m[3][0] = pos.x; m.m[3][1] = pos.y; m.m[3][2] = pos.z;
  return m;
}

// Disc/cylinder along X: radius r, from x0 to x1, centred at (·, cy, cz).
void cylinderX(MeshBuilder& mb, float r, float x0, float x1, float cy, float cz, int n = 24) {
  uint32_t base = (uint32_t)mb.vertices.size();
  for (int i = 0; i < n; ++i) {
    float a = (float)i / n * 2 * PI, y = cy + r * std::cos(a), z = cz + r * std::sin(a);
    vec3 nrm{0, std::cos(a), std::sin(a)};
    mb.vertex({x0, y, z}, nrm, {0, 0}); mb.vertex({x1, y, z}, nrm, {1, 0});   // side ring: 2i, 2i+1
  }
  for (int i = 0; i < n; ++i) { uint32_t j = (uint32_t)((i + 1) % n); mb.quad(base + 2u * (uint32_t)i, base + 2u * j, base + 2u * j + 1, base + 2u * (uint32_t)i + 1); }
  for (int cap = 0; cap < 2; ++cap) {   // caps as fans around a centre vertex
    float x = cap ? x1 : x0; vec3 nrm{cap ? 1.f : -1.f, 0, 0};
    uint32_t c = (uint32_t)mb.vertices.size(); mb.vertex({x, cy, cz}, nrm, {0.5f, 0.5f});
    for (int i = 0; i < n; ++i) { float a = (float)i / n * 2 * PI; mb.vertex({x, cy + r * std::cos(a), cz + r * std::sin(a)}, nrm, {0, 0}); }
    for (int i = 0; i < n; ++i) { uint32_t j = (uint32_t)((i + 1) % n); if (cap) mb.triangle(c, c + 1 + (uint32_t)i, c + 1 + j); else mb.triangle(c, c + 1 + j, c + 1 + (uint32_t)i); }
  }
}

} // namespace

// §7.1 `warna` per sarana; fallback 0x9aa3ac (loco) / 0x6f7a85 (car).
vec3 TrainVisuals::boxColor(const std::string& s, bool loco) {
  if (s == "cc203" || s == "cc206") return hex(0xe8e8e8);
  if (s == "cc201") return hex(0xe8b23b);
  if (s == "k1" || s == "m1") return hex(0x3b6fd6);
  if (s == "k3") return hex(0xd67f3b);
  if (s == "p" || s == "mp") return hex(0x4a5058);
  if (s == "gd") return hex(0x4a4136);
  if (s == "gk") return hex(0x3c3c40);
  if (s.rfind("krl", 0) == 0) return hex(0xd63b3b);
  return hex(loco ? 0x9aa3ac : 0x6f7a85);
}

void TrainVisuals::init(RollingStock& stock) {
  stock_ = &stock;
  MeshBuilder mb; mb.box({-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
  box_ = mb.upload();
  MeshBuilder bb; bb.quad({-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, 0.5f, 0});
  billboard_ = bb.upload();
  coronaTex_ = makeCoronaTexture();
  coronaMat_ = {}; coronaMat_.unlit = true; coronaMat_.alphaMode = AlphaMode::Blend; coronaMat_.additive = true; coronaMat_.doubleSided = true;
  // Semboyan 21, LEFT unit (extends to -Z from the mount point; uji3dSemboyan21.ts buatSemboyan21 sisi = -1)
  const float sisi = -1;
  { MeshBuilder m; cylinderX(m, S21_PELAT / 2, -S21_TEBAL / 2, S21_TEBAL / 2, 0, sisi * (S21_LENGAN + S21_TEBAL)); s21Plate_ = m.upload(); }
  { MeshBuilder m; m.box({-0.0225f, -0.0225f, sisi < 0 ? -S21_LENGAN : 0}, {0.0225f, 0.0225f, sisi < 0 ? 0 : S21_LENGAN}); s21Iron_ = m.upload(); }
  { MeshBuilder m; float z = sisi * (S21_LENGAN + S21_RUMAH_Z / 2);
    m.box({-S21_RUMAH_X / 2, -S21_RUMAH_Y / 2, z - S21_RUMAH_Z / 2}, {S21_RUMAH_X / 2, S21_RUMAH_Y / 2, z + S21_RUMAH_Z / 2}); s21Housing_ = m.upload(); }
  for (int k = 0; k < 2; ++k) {   // glass discs protruding 11 mm from the housing faces: red to the rear (-X), green forward
    float arah = k == 0 ? -1.f : 1.f, x = arah * (S21_RUMAH_X / 2 + 0.011f);
    MeshBuilder m; cylinderX(m, S21_KACA / 2, x - 0.01f, x + 0.01f, 0, sisi * (S21_LENGAN + S21_RUMAH_Z / 2), 20);
    (k == 0 ? s21Red_ : s21Green_) = m.upload();
  }
}

void TrainVisuals::shutdown() {
  rhi::destroyMesh(box_); rhi::destroyMesh(billboard_); rhi::destroyTexture(coronaTex_);
  rhi::destroyMesh(s21Plate_); rhi::destroyMesh(s21Iron_); rhi::destroyMesh(s21Housing_); rhi::destroyMesh(s21Red_); rhi::destroyMesh(s21Green_);
}

void TrainVisuals::update(const SimState& st, const WorldOrigin& origin, const RailProfile* rail, double timeScale) {
  vehicles_.clear(); labels_.clear(); lights_.clear(); markers_.clear(); poses_.clear();
  cabVehicleIdx_ = -1;
  // Doors advance in SIM time (a fast clock = fast doors); a clock jump backwards (set clock) resets them.
  float dtSim = 0;
  if (lastClock_ >= 0 && st.clock >= lastClock_ && st.clock - lastClock_ < 3600) dtSim = (float)(st.clock - lastClock_);
  else doors_.clear();
  lastClock_ = st.clock;
  const float skalaKA = sway::skalaLaju(timeScale);
  std::map<std::string, float> doors;
  // CULLING PER TRAIN (train_cull.h): the head's distance to the camera, not one global LOD from the reference
  // distance. Hide threshold follows the active fog. Without a cull context (tests, first frame) everything is Penuh.
  const AmbangCullKA ambang{AMBANG_LOD, batasSembunyiKA(cullFogFar_), KA_HISTERESIS};
  const bool pakaiModel = !cullValid_ || cullRef_ < AMBANG_LOD;   // dunia3d.ts `detail`: far reference = iconic boxes
  std::map<std::string, int> tingkat;
  cacah_ = {};

  for (const SimTrain& t : st.trains) {
    TingkatKA tk = TingkatKA::Penuh;
    if (cullValid_) {
      vec3 kepala = origin.toScene(t.x, t.y, 0);
      float jarak = std::hypot(kepala.x - cullEye_.x, kepala.z - cullEye_.z);
      auto lalu = tingkat_.find(t.id);
      tk = putuskanTingkatKA(jarak, lalu == tingkat_.end() ? TINGKAT_BELUM : lalu->second, ambang, !cullSubject_.empty() && t.id == cullSubject_);
    }
    tingkat[t.id] = (int)tk;
    (tk == TingkatKA::Penuh ? cacah_.penuh : tk == TingkatKA::Ringan ? cacah_.ringan : cacah_.sembunyi)++;
    const bool ringan = tk == TingkatKA::Ringan;
    // keretaVisual3d.ts: open while dwelling (unless the consist is resting), close otherwise; clamped to the clip
    const bool rehat = t.istirahat;
    float tPintu = doorTime(t.id) + (t.state == "dwell" && !rehat ? dtSim : -dtSim);
    tPintu = std::max(0.f, std::min(doorDuration_, tPintu));
    doors[t.id] = tPintu;   // kept in step while hidden, so the doors are right when the train reappears
    if (tk == TingkatKA::Sembunyi) continue;   // behind the fog: nothing of it is placed this frame
    struct PoseKey { const VehicleProto* p; bool interior; int idx; };
    std::vector<PoseKey> poseCache;   // per train: (proto, interior shown) -> scrubbed pose index
    const bool subjek = cullValid_ && !cullSubject_.empty() && t.id == cullSubject_;
    const size_t nCars = t.vehicles.size();
    for (size_t vi = 0; vi < nCars; ++vi) {
      const SimVehicle& v = t.vehicles[vi];
      // §7.4: a = front coupler, b = rear coupler (scene XZ), heights from the rail profile.
      vec3 a0 = origin.toScene(v.x1, v.y1, 0), b0 = origin.toScene(v.x2, v.y2, 0);
      // Ringan tier: one rail-height sample per car (pitch 0) and no track noise / sway - unreadable past AMBANG_LOD
      float hA0 = rail ? rail->railHeight(v.seg.c_str(), v.s) : 0.f;
      float hB0 = ringan ? hA0 : rail ? rail->railHeight(v.seg2.c_str(), v.s2) : 0.f;
      float dx0 = a0.x - b0.x, dz0 = a0.z - b0.z;
      float L0 = std::sqrt(dx0 * dx0 + dz0 * dz0);
      if (L0 < 1e-3f) { dx0 = std::cos(v.heading); dz0 = -std::sin(v.heading); L0 = 1; }
      // §7.5: the noise field moves the two RAIL POINTS (lift + lateral), so shared couplers stay joined
      float kx = -dz0 / L0, kz = dx0 / L0;
      const bool goyangAktif = skalaKA > 0 && !ringan;
      sway::Medan mA = goyangAktif ? sway::medan(a0.x, a0.z, t.speed, skalaKA) : sway::Medan{};
      sway::Medan mB = goyangAktif ? sway::medan(b0.x, b0.z, t.speed, skalaKA) : sway::Medan{};
      float ax = a0.x + kx * mA.geser, az = a0.z + kz * mA.geser, hA = hA0 + mA.naik;
      float bx = b0.x + kx * mB.geser, bz = b0.z + kz * mB.geser, hB = hB0 + mB.naik;
      float dx = ax - bx, dz = az - bz;
      float L = std::sqrt(dx * dx + dz * dz); if (L < 1e-3f) L = v.length > 0 ? v.length : 1;
      float ux = dx / L, uz = dz / L;
      float hy = (hA + hB) / 2;
      float yaw = std::atan2(-dz, dx), pitch = std::atan2(hA - hB, L);
      float cx = (ax + bx) / 2, cz = (az + bz) / 2;
      float kurva = sway::kurvaRel(sway::yawTiga(std::cos(v.t1), std::sin(v.t1)), sway::yawTiga(std::cos(v.t2), std::sin(v.t2)), L);
      float roll = goyangAktif ? sway::hitungGoyang({cx, cz, t.speed, kurva, 0, skalaKA}).roll : 0.f;
      // §7.4: the trailing KRL cab car faces backwards (cab at the rear of the consist). The bridge sends the
      // sarana id (`krl-kuha`) when no fleet model applies, the catalog slot otherwise: compare both.
      const char* slot = AssetCatalog::saranaSlot(v.model);
      // A facing-sensitive loco running reversed (`balik`, CC 201/203 "short hood") turns the same way.
      const bool kuhaEkor = (krlBerkabin(v.model) || (slot && krlBerkabin(slot))) && vi + 1 == nCars;
      const bool balik = kuhaEkor != v.balik;
      float yawM = yaw + (balik ? PI : 0), pitchM = balik ? -pitch : pitch, rollM = balik ? -roll : roll;
      VehicleInstance inst;
      inst.len = v.length; inst.loco = v.kind == "loco";
      inst.tembus = std::fabs(t.speed) < 0.3f;
      inst.centre = {cx, hy, cz};
      inst.proto = stock_ && pakaiModel ? stock_->proto(v.model) : nullptr;
      // cargo pick (muatan.ts setelMuatan): keyed by the train number, the consist name when the train has none
      inst.muatan = RollingStock::cargoHash(t.no.empty() ? t.consist : t.no, vi);
      if (inst.proto && !inst.proto->textured()) inst.proto = nullptr;   // textures still streaming: sarana-coloured box, never white
      inst.color = boxColor(v.sarana, inst.loco);
      // ridden = the subject's front car in cab view (sisiTunggal); interior meshes near the camera or ridden (sakelarInterior)
      inst.kabin = subjek && cabView_ && vi == 0 && inst.proto;
      inst.interior = inst.kabin || !cullValid_ || !inst.proto || inst.proto->interiorNodes.empty()
        || (cx - cullEye_.x) * (cx - cullEye_.x) + (hy - cullEye_.y) * (hy - cullEye_.y) + (cz - cullEye_.z) * (cz - cullEye_.z) < RollingStock::INTERIOR_JARAK * RollingStock::INTERIOR_JARAK;
      mat4 rot = mat4::rotationY(yawM) * rotationZ(pitchM) * mat4::rotationX(rollM);   // Euler 'YZX'
      const bool kepala = vi == 0 && !rehat, ekor = vi + 1 == nCars && !rehat;
      float k = 1, bodyL = v.length, bodyW = 3.0f;   // for the light points / tail markers
      vec3 lightCentre;                               // `mo.position` of pasangLampuKA
      const std::vector<LightPoint>* lightPts = nullptr; std::vector<LightPoint> boxLights;
      if (inst.proto) {
        const VehicleProto& p = *inst.proto;
        k = inst.scale = v.length / p.panjang;
        inst.place = mat4::translation({cx, hy + 0.02f, cz}) * rot;
        inst.bounds = transformedBounds(p.bounds, inst.place * mat4::scale({k, k, k}));
        if (!p.restWorld.empty() && !p.doorClips.empty() && tPintu > 0) {
          if (!p.doorClips.empty()) doorDuration_ = std::max(doorDuration_, p.doorDuration);
          int idx = -1;
          for (const PoseKey& k : poseCache) if (k.p == &p && k.interior == inst.interior) idx = k.idx;
          if (idx < 0) {   // both door clips scrubbed to the same time (sarana3d.ts setelPintu)
            std::vector<mat4> local = p.restLocal;
            for (int c : p.doorClips) scrubAnimation(p.body->nodes, p.body->animations[(size_t)c], tPintu, local);
            poses_.emplace_back(); computeWorld(p.body->nodes, p.body->roots, local, poses_.back());
            if (!inst.interior) RollingStock::sembunyikanInterior(p, poses_.back());
            idx = (int)poses_.size() - 1; poseCache.push_back({&p, inst.interior, idx});
          }
          inst.pose = idx;
        } else if (!p.doorClips.empty()) doorDuration_ = std::max(doorDuration_, p.doorDuration);
        // Live 3D cab control animation for the ridden locomotive (throttle, reverser, brakes, horn, switches, needle)
        if (inst.kabin && !p.cabControls.empty() && !p.restLocal.empty()) {
          std::vector<mat4> local = p.restLocal;
          if (!p.doorClips.empty() && tPintu > 0)
            for (int c : p.doorClips) scrubAnimation(p.body->nodes, p.body->animations[(size_t)c], tPintu, local);
          const SimCabControls& cb = t.cab;
          const float speedKmh = std::fabs(t.speed) * 3.6f;
          for (const CabControlNode& cc : p.cabControls) {
            if (cc.nodeIdx < 0 || (size_t)cc.nodeIdx >= local.size()) continue;
            mat4 delta;
            if (cc.control == "throttle") {
              float deg = cb.dynBrake > 0.05f ? (5.f + cb.dynBrake * 3.8f) : (-cb.throttle * 5.2f);
              delta = rotationZ(radians(deg));
            } else if (cc.control == "reverser") {
              delta = rotationZ(radians((float)(-cb.reverser) * 28.f));
            } else if (cc.control == "autobr") {
              delta = rotationZ(radians(cb.autoBrake * 17.f));
            } else if (cc.control == "indbr") {
              delta = rotationZ(radians(cb.indBrake * 38.f));
            } else if (cc.control == "horn") {
              if (cb.horn) delta = mat4::translation({0, -0.010f, 0});
            } else if (cc.control == "emergency") {
              if (cb.emergency || cb.autoBrake >= 2.9f) delta = mat4::translation({0, -0.015f, 0});
            } else if (cc.control == "headlight") {
              delta = mat4::rotationY(radians(-40.f + (float)cb.headlight * 40.f));
            } else if (cc.control == "wiper") {
              if (cb.wiper) delta = mat4::rotationY(radians(45.f));
            } else if (cc.control == "sand") {
              if (cb.sand) delta = mat4::translation({0, -0.008f, 0});
            } else if (cc.control == "bell") {
              if (cb.bell) delta = mat4::translation({0, -0.008f, 0});
            } else if (cc.control == "deadman") {
              if (cb.deadman) delta = rotationZ(radians(-14.f));
            } else if (cc.control == "needle") {
              float frac = std::clamp(speedKmh / 140.f, 0.f, 1.f);
              delta = mat4::rotationX(radians(-125.f + frac * 250.f));
            }
            local[(size_t)cc.nodeIdx] = local[(size_t)cc.nodeIdx] * delta;
          }
          poses_.emplace_back();
          computeWorld(p.body->nodes, p.body->roots, local, poses_.back());
          inst.pose = (int)poses_.size() - 1;
          cabVehicleIdx_ = (int)vehicles_.size();
        }
        bodyL = p.size.x * k; bodyW = p.size.z * k;
        lightCentre = {cx, hy + 0.02f, cz}; lightPts = &p.lights;
      } else {
        float h = inst.loco ? 4.0f : 3.7f;
        inst.place = mat4::translation({cx, hy + 0.55f + h / 2, cz}) * rot;
        inst.bounds = transformedBounds({{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}}, inst.place * mat4::scale({v.length, h, 3.0f}));
        lightCentre = {cx, hy + 0.55f, cz}; boxLights = fallbackLights({v.length, h, 3.0f}); lightPts = &boxLights;
      }
      // Head / tail lamps (pasangLampuKA): no roll in the lamp frame, flipped ends for the rear cab
      if (kepala || ekor) {
        mat4 lf = mat4::translation(lightCentre) * mat4::rotationY(yawM) * rotationZ(pitchM);
        const bool sorotMati = t.cab.valid && t.cab.headlight == 0;
        for (const LightPoint& lp : *lightPts) {
          int ujung = balik ? -lp.end : lp.end;
          bool tail = lp.role == LightRole::Akhiran;
          bool nyala = tail ? (ekor && ujung == -1) : (kepala && ujung == 1 && !sorotMati);
          if (!nyala) continue;
          lights_.push_back({lf.transformPoint(lp.pos * k), {ux * (float)ujung, 0, uz * (float)ujung}, tail});
        }
      }
      // Semboyan 21 on the last vehicle: mount points from the BODY size (titikSemboyan21), unflipped frame
      if (ekor) {
        mat4 f = mat4::translation({cx, hy + (inst.proto ? 0.02f : 0.f), cz}) * mat4::rotationY(yaw) * rotationZ(pitch) * mat4::rotationX(roll);
        float x = -(bodyL / 2 - S21_MASUK), z = bodyW / 2;
        markers_.push_back({f * mat4::translation({x, S21_TINGGI, -z}), false});
        markers_.push_back({f * mat4::translation({x, S21_TINGGI, z}), true});
      }
      if (vi == 0) labels_.push_back({t.id, t.no, t.name, t.state, t.speed, inst.centre + vec3{0, 4.5f, 0}, {ux, 0, uz}});
      vehicles_.push_back(inst);
    }
  }
  doors_.swap(doors);
  tingkat_.swap(tingkat);
}

// Coronas by day too (keretaVisual3d.ts pasangLampuKA: opacity 0.72 by day, 1 at night — a running train's
// headlight is lit around the clock; signal_visual.cpp drawCorona uses the same rule).
void TrainVisuals::drawLights(ModelRenderer& r) {
  if (lights_.empty()) return;
  const float siang = night_ ? 1.f : 0.72f;
  vec3 eye = r.eye();
  float perPx = 2 * std::tan(fovY_ / 2) / (float)std::max(1, viewportH_);
  coronaPool_.clear(); coronaPool_.reserve(lights_.size());   // blended draws keep a Material pointer until flush
  for (const TrainLight& l : lights_) {
    vec3 toCam = eye - l.pos; float d = length(toCam); if (d < 1e-3f) d = 1e-3f;
    float al = std::max(0.f, dot(l.aim, toCam) / d);
    float lebih = l.tail ? 1.f : 1.3f;
    float scale = std::max(std::min(KORONA_BAKU, KORONA_MAKS) * KORONA_LEBAR * lebih, KORONA_PX * lebih * d * perPx);
    vec3 c = hex(l.tail ? WARNA_AKHIRAN : WARNA_LAMPU_BAKU);
    coronaPool_.push_back(coronaMat_);
    coronaPool_.back().baseColor = {c.x, c.y, c.z, siang * (0.16f + 0.84f * al * al)};
    vec3 pos = l.pos + toCam * (std::min(KORONA_MAJU, d * 0.5f) / d);
    r.drawMesh(billboard_, coronaPool_.back(), coronaTex_, billboard(pos, eye, scale));
  }
}

// The ridden vehicle from inside (keretaVisual3d.ts sisiTunggal): every primitive of the body with the proto's cab
// material (single-sided skin, blended glass) instead of the file's. Goes through drawMesh, which carries the base
// colour texture only: the metal-rough / normal / emissive maps of that ONE car are dropped while it is ridden.
void TrainVisuals::drawCab(ModelRenderer& r, const VehicleInstance& v, const mat4& base, const std::vector<mat4>* pose, const Frustum* frustum) {
  const GpuModel& m = *v.proto->body;
  const std::vector<mat4>& world = pose && pose->size() == m.world.size() ? *pose : m.world;
  static const Material DEFAULT;
  for (size_t n = 0; n < m.nodes.size(); ++n) {
    int mi = m.nodes[n].mesh; if (mi < 0) continue;
    mat4 w = base * world[n];
    for (const GpuPrimitive& p : m.meshes[(size_t)mi].primitives) {
      if (frustum && !frustum->contains(p.bounds.transformed(w))) continue;
      const bool ada = p.material >= 0 && (size_t)p.material < v.proto->cabMaterials.size();
      const Material& mt = ada ? v.proto->cabMaterials[(size_t)p.material] : DEFAULT;
      rhi::Texture tex{}; if (ada && mt.baseColorTex >= 0 && (size_t)mt.baseColorTex < m.textures.size()) tex = m.textures[(size_t)mt.baseColorTex];
      r.drawMesh(p.mesh, mt, tex, w);
    }
  }
}

void TrainVisuals::draw(ModelRenderer& r, const Frustum* frustum) {
  drawn = culledVehicles = 0;
  Material boxMat; boxMat.metallic = 0; boxMat.roughness = 0.8f;
  for (const VehicleInstance& v : vehicles_) {
    if (frustum && !frustum->contains(v.bounds)) { ++culledVehicles; continue; }
    ++drawn;
    if (v.proto) {
      mat4 base = v.place * mat4::scale({v.scale, v.scale, v.scale});
      const std::vector<mat4>* pose = v.pose >= 0 ? &poses_[(size_t)v.pose]
        : !v.interior ? &v.proto->worldFar : v.proto->restWorld.empty() ? nullptr : &v.proto->restWorld;
      if (v.kabin) drawCab(r, v, base * v.proto->normalize, pose, frustum);
      else r.draw(*v.proto->body, base * v.proto->normalize, frustum, pose);
      for (const Attachment& p : v.proto->parts) r.draw(*p.model, base * p.local, frustum);
      for (const CargoSlot& c : v.proto->muatan) {   // one variant per point; not resident / still streaming = bare deck
        GpuModel* m = c.varian[RollingStock::cargoVariant(v.muatan, c.varian.size())];
        if (m && m->textured()) r.draw(*m, base * c.local, frustum);
      }
    } else {
      float h = v.loco ? 4.0f : 3.7f;
      boxMat.baseColor = {v.color.x, v.color.y, v.color.z, 1};
      boxMat.emissive = v.loco ? hex(0x1a1206) : vec3{};
      r.drawMesh(box_, boxMat, {}, v.place * mat4::scale({v.len, h, 3.0f}));
    }
  }
  // Semboyan 21: day = red plate, night = lantern (red glass to the rear, green forward); materials of
  // uji3dSemboyan21.ts. The right-hand unit is the left mesh mirrored in Z (the renderer flips winding).
  static Material iron, red, glassRed, glassGreen; static bool matsInit = false;
  if (!matsInit) {
    matsInit = true;
    iron.baseColor = {hex(0x2b2f33).x, hex(0x2b2f33).y, hex(0x2b2f33).z, 1}; iron.roughness = 0.72f; iron.metallic = 0.55f;
    red.baseColor = {hex(0xc41f1f).x, hex(0xc41f1f).y, hex(0xc41f1f).z, 1}; red.roughness = 0.55f; red.metallic = 0.15f; red.emissive = hex(0x1a0000);
    glassRed.baseColor = {hex(0x2a0000).x, hex(0x2a0000).y, hex(0x2a0000).z, 1}; glassRed.roughness = 0.25f; glassRed.metallic = 0; glassRed.emissive = hex(0xd81616);
    glassGreen.baseColor = {hex(0x002a10).x, hex(0x002a10).y, hex(0x002a10).z, 1}; glassGreen.roughness = 0.25f; glassGreen.metallic = 0; glassGreen.emissive = hex(0x18c04a);
  }
  for (const TailMarker& m : markers_) {
    { vec3 c = m.frame.transformPoint({0, 0, 0}); if (frustum && !frustum->contains(AABB{c - vec3{0.5f, 0.5f, 0.5f}, c + vec3{0.5f, 0.5f, 0.5f}})) continue; }
    mat4 f = m.right ? m.frame * mat4::scale({1, 1, -1}) : m.frame;
    r.drawMesh(s21Iron_, iron, {}, f);
    if (night_) { r.drawMesh(s21Housing_, iron, {}, f); r.drawMesh(s21Red_, glassRed, {}, f); r.drawMesh(s21Green_, glassGreen, {}, f); }
    else r.drawMesh(s21Plate_, red, {}, f);
  }
  drawLights(r);
}

bool TrainVisuals::pickCabControl(const Ray& ray, std::string& controlOut) const {
  if (cabVehicleIdx_ < 0 || (size_t)cabVehicleIdx_ >= vehicles_.size()) return false;
  const VehicleInstance& v = vehicles_[(size_t)cabVehicleIdx_];
  if (!v.proto || v.proto->cabControls.empty()) return false;
  const VehicleProto& p = *v.proto;
  const GpuModel& m = *p.body;
  const std::vector<mat4>& world = (v.pose >= 0 && (size_t)v.pose < poses_.size()) ? poses_[(size_t)v.pose] : m.world;
  const mat4 base = v.place * mat4::scale({v.scale, v.scale, v.scale}) * p.normalize;
  float bestT = 2.6f;   // ignore controls in the opposite cab (~15 m away)
  const std::string* bestCtrl = nullptr;
  constexpr float PAD = 0.022f;   // comfortable click/drag margin around small buttons & switches
  for (const CabControlNode& cc : p.cabControls) {
    if (cc.control == "needle") continue;
    if (cc.nodeIdx < 0 || (size_t)cc.nodeIdx >= world.size()) continue;
    int mi = m.nodes[(size_t)cc.nodeIdx].mesh;
    if (mi < 0 || (size_t)mi >= m.meshes.size()) continue;
    AABB lb;
    for (const GpuPrimitive& pr : m.meshes[(size_t)mi].primitives) lb.expand(pr.bounds);
    if (!lb.valid()) continue;
    lb.min -= vec3{PAD, PAD, PAD};
    lb.max += vec3{PAD, PAD, PAD};
    mat4 invNode = (base * world[(size_t)cc.nodeIdx]).inverse();
    vec3 lo = invNode.transformPoint(ray.origin);
    vec3 ld = invNode.transformPoint(ray.origin + ray.dir) - lo;
    float t = 0;
    if (intersect(Ray{lo, ld}, lb, t) && t >= 0.f && t < bestT) {
      bestT = t;
      bestCtrl = &cc.control;
    }
  }
  if (!bestCtrl) return false;
  controlOut = *bestCtrl;
  return true;
}

} // namespace eng
