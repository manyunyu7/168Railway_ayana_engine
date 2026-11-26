#include "engine/app/camera_rig.h"
#include "engine/world/sway.h"
#include <algorithm>
#include <cmath>

namespace eng {

namespace {
constexpr float ZOOM_LIPAT = 4, FOV_MIN = 8, ZOOM_TAU = 0.09f;     // uji3dZoom.ts
constexpr float EL_MIN = -8 * PI / 180, EL_MAKS = PI / 2;            // uji3dOrbit.ts elevation clamp
constexpr float MATA_JALAN = 1.62f, LAJU_JALAN = 4.5f, LAJU_LARI = 12; // walker eye / speeds
constexpr float LAJU_ORANG = 1.4f, LARI_ORANG = 4.5f;                  // avatar speeds (docs/multiplayer.md §5)
constexpr float MATA_ORANG = 1.8f, ORANG_MIN = 2, ORANG_MAKS = 9, PITCH_ORANG = -12 * PI / 180;
constexpr float BADAN_TAU = 0.12f;                                     // how fast the body turns onto the travel direction
constexpr float RADIUS_JALAN = 0.38f, NAIK_MAKS = 0.45f, GRAVITASI = 9.81f, LAJU_LOMPAT = 4.6f; constexpr int LOMPAT_MAKS = 2;
constexpr float TINGGI_SINAR[3] = {0.35f, 1.05f, 1.55f};   // knee, chest, head above the feet
constexpr float KERB_PERON = 1.1f, RUANG_KEPALA = 0.12f, MIRING_MIN = 0.25f;   // platform kerb stepped onto without a jump; head room under a ceiling
constexpr float DRAG_KABIN = 0.004f, DRAG_ORBIT = 0.005f, DRAG_JALAN = 0.005f;
constexpr float KABIN_SISI_MAKS = 1.2f, KABIN_TINGGI_MIN = 0.5f, KABIN_TINGGI_MAKS = 3.5f;   // cab eye limits
constexpr float LAJU_KABIN = 1.5f, LAJU_KABIN_CEPAT = 4;               // m/s
constexpr float AKSEL_TAU = 0.35f;

float fovTeropong(float baku) { return std::max(FOV_MIN, baku / ZOOM_LIPAT); }
float fovDariCampur(float baku, float c) { c = std::clamp(c, 0.f, 1.f); return baku + (fovTeropong(baku) - baku) * c; }
float skalaSeret(float kini, float baku) { return std::tan(kini * PI / 360) / std::tan(baku * PI / 360); }
vec3 horizontal(vec3 v) { v.y = 0; return v; }
float shortAngle(float a) { while (a > PI) a -= 2 * PI; while (a < -PI) a += 2 * PI; return a; }
} // namespace

bool parseCamMode(const std::string& s, CamMode& out) {
  for (int i = 0; i < CAM_MODE_COUNT; ++i) if (s == camModeName((CamMode)i)) { out = (CamMode)i; return true; }
  return false;
}

CamProfile camProfile(CamMode m) {
  switch (m) {
    case CamMode::Orang:   return {"Orang ketiga", 0.1f, 12000, 60, false, 400, 5000, 12};
    case CamMode::Jalan:   return {"Jalan-jalan", 0.1f, 12000, 70, false, 400, 5000, 999};
    case CamMode::Kabin:   return {"Kabin", 0.08f, 12000, 62, false, 500, 6000, 26};
    case CamMode::Samping: return {"Samping", 0.5f, 20000, 52, false, 700, 9000, 7};
    case CamMode::Atas:    return {"Atas", 1, 40000, 52, true, 0, 0, 5};
    case CamMode::Ekor:    return {"Ekor", 0.5f, 20000, 52, false, 700, 9000, 8};
    default:               return {"Bebas", 1, 40000, 52, true, 0, 0, 999};
  }
}

MataKabin mataKabin(const std::string& k) {
  if (k == "cc201" || k == "cc203") return {2.4f, 3.05f, 0.6f};
  if (k == "cc206") return {1.58f, 2.94f, 0.60f};
  if (k == "krl-kuha") return {0.5f, 2.75f, -0.55f};
  return {2.2f, 3.2f, 0};   // MATA_BAWAAN
}

vec3 TrainPath::pointBehind(float d) const {
  if (pts.empty()) return {};
  if (pts.size() == 1) return pts[0];
  d = std::max(0.f, d);
  if (d >= cum.back()) { vec3 dir = normalize(pts.back() - pts[pts.size() - 2]); return pts.back() + dir * (d - cum.back()); }
  size_t i = 1; while (i < cum.size() && cum[i] < d) ++i;
  float seg = cum[i] - cum[i - 1], t = seg > 0 ? (d - cum[i - 1]) / seg : 0;
  return lerp(pts[i - 1], pts[i], t);
}

float CameraRig::fovBaku() const {
  return mode == CamMode::Kabin ? fovKabin : mode == CamMode::Jalan ? fovJalan : camProfile(mode).fov;
}

void CameraRig::setMode(CamMode m, vec3 eye, vec3 look) {
  mode = m;
  campurKam_ = 0;
  lihatYaw_ = lihatPitch_ = orbitAz_ = orbitEl_ = 0; toleh_ = 0;
  upOrbit_ = upKam_ = {0, 1, 0};
  camPos_ = eye; camLook_ = look; camUp_ = {0, 1, 0};
  fovKini_ = fovDariCampur(fovBaku(), zoomCampur_);   // keep a running telescope blend (no jump while Z is held)
}

void CameraRig::enterWalk(vec3 eye, vec3 look, const GroundFn& ground) {
  vec3 arah = horizontal(look - eye);
  jalanYaw_ = dot(arah, arah) > 1e-6f ? std::atan2(-arah.x, -arah.z) : 0;
  jalanPitch_ = 0; tempuh_ = 0;
  pejalan_ = {look.x, ground(look.x, look.z), look.z};
  vyJalan_ = 0; diTanah_ = true; lompatSisa_ = LOMPAT_MAKS; lompatSebelum_ = false;
}

// ORANG: the walker stands where the previous view was aimed, the camera swings behind it.
void CameraRig::enterOrang(vec3 eye, vec3 look, const GroundFn& ground) {
  enterWalk(eye, look, ground);
  vec3 arah = horizontal(look - eye);
  orangYaw_ = dot(arah, arah) > 1e-6f ? std::atan2(-arah.x, -arah.z) : 0;   // same convention as jalanYaw_
  orangPitch_ = PITCH_ORANG;
  badanYaw_ = std::atan2(std::cos(orangYaw_), -std::sin(orangYaw_));         // body faces where the camera looks
  lajuPejalan_ = 0;
}

// dunia3d.ts rig(): position + look point for the train modes
bool CameraRig::rig(const TrainPath& t, const GroundFn& ground) {
  auto arahKA = [&](float dari) {
    vec3 a = t.pointBehind(dari), b = t.pointBehind(dari + 12);
    vec3 f = horizontal(a - b); if (dot(f, f) < 1e-6f) return false;
    vFwd_ = normalize(f); vKanan_ = {-vFwd_.z, 0, vFwd_.x}; return true;
  };
  auto jagaTanah = [&](vec3& p, float minH) { p.y = std::max(p.y, ground(p.x, p.z) + minH); };
  float panjang = t.length;
  switch (mode) {
    case CamMode::Kabin: {
      MataKabin mk = mataKabin(t.sarana);
      float lim = std::max(0.f, panjang * 0.5f);
      kabinMaju = std::clamp(kabinMaju, -lim, lim);
      kabinSisi = std::clamp(kabinSisi, -KABIN_SISI_MAKS - mk.sisi, KABIN_SISI_MAKS - mk.sisi);
      kabinNaik = std::clamp(kabinNaik, KABIN_TINGGI_MIN - mk.tinggi, KABIN_TINGGI_MAKS - mk.tinggi);
      float mundur = mk.mundur - kabinMaju;   // metres behind the nose (negative = ahead of it)
      vec3 mata = t.pointBehind(std::max(0.f, mundur));
      if (!arahKA(std::max(0.f, mundur))) return false;
      posKam_ = mata + vFwd_ * std::max(0.f, -mundur) + vKanan_ * (mk.sisi + kabinSisi); posKam_.y = mata.y + mk.tinggi + kabinNaik;
      // cab sway (dunia3d.ts rig 'kabin'): shifting terms damped while zoomed (redamGoyang), roll not
      sway::Goyang g;
      float skala = sway::skalaLaju(t.timeScale) * std::max(0.f, goyangSkala);
      if (skala > 0) {
        auto yawAt = [&](float d) { vec3 f = horizontal(t.pointBehind(d) - t.pointBehind(d + 12)); return std::atan2(-f.z, f.x); };
        float kurva = sway::kurvaRel(yawAt(0), yawAt(sway::BASIS_KURVA), sway::BASIS_KURVA);
        g = sway::goyangKabin(sway::hitungGoyang({posKam_.x, posKam_.z, t.speed, kurva, aksel_, skala}));
      }
      float rg = std::sqrt(skalaSeret(fovKini_, fovBaku()));
      posKam_ += vKanan_ * (g.geser * rg); posKam_.y += g.naik * rg;
      lihatKam_ = posKam_ + vFwd_ * 100 + vKanan_ * (-100 * g.yaw * rg); lihatKam_.y += 100 * g.angguk * rg;
      upKam_ = vec3{0, 1, 0} * std::cos(g.roll) + vKanan_ * std::sin(g.roll);
      return true;
    }
    case CamMode::Samping: {
      vec3 hidung = t.pointBehind(0), sasaran = t.pointBehind(std::min(panjang * 0.28f, 55.f));
      if (!arahKA(0)) return false;
      posKam_ = hidung + vKanan_ * (jarakSamping * sisiSamping) + vFwd_ * (jarakSamping * 0.45f); posKam_.y = hidung.y + tinggiSamping;
      jagaTanah(posKam_, 2);
      lihatKam_ = sasaran; lihatKam_.y = sasaran.y + 2;
      return true;
    }
    case CamMode::Atas: {
      vec3 jangkar = t.pointBehind(panjang * 0.5f);
      if (!arahKA(0)) return false;
      posKam_ = jangkar; posKam_.y = jangkar.y + tinggiAtas;
      lihatKam_ = jangkar;
      return true;
    }
    case CamMode::Ekor: {
      vec3 buntut = t.pointBehind(panjang);
      if (!arahKA(std::max(0.f, panjang - 12))) return false;
      posKam_ = buntut - vFwd_ * jarakEkor; posKam_.y = buntut.y + jarakEkor * 0.35f + 3;
      jagaTanah(posKam_, 3);
      lihatKam_ = buntut; lihatKam_.y = buntut.y + 2.5f;
      return true;
    }
    default: return false;
  }
}

// KABIN: drag turns the LOOK DIRECTION about the eye (the neck), the world shifts.
void CameraRig::tolehKepala() {
  if (lihatYaw_ == 0 && lihatPitch_ == 0) return;
  vec3 arah = lihatKam_ - posKam_; float jauh = length(arah); if (jauh < 1e-4f) return;
  arah = arah / jauh;
  arah = quat::axisAngle({0, 1, 0}, lihatYaw_).toMat4().transformDir(arah);
  vec3 kanan = cross(arah, {0, 1, 0});
  if (dot(kanan, kanan) > 1e-8f) arah = quat::axisAngle(normalize(kanan), lihatPitch_).toMat4().transformDir(arah);
  lihatKam_ = posKam_ + arah * jauh;
}

// SAMPING/ATAS/EKOR: drag orbits AROUND the subject (uji3dOrbit.ts orbitSubjek) — azimuth relative to the
// train's heading so the camera does not swing on every curve; offset length preserved.
void CameraRig::orbitKe(const GroundFn& ground) {
  vec3 d = posKam_ - lihatKam_; float jauh = length(d); if (!(jauh > 1e-4f)) return;
  float f = dot(d, vFwd_), k = dot(d, vKanan_);
  float az0 = f * f + k * k < 1e-8f * jauh * jauh ? PI : std::atan2(k, f);   // vertical offset (ATAS): behind the train = heading-up
  float el0 = std::asin(std::clamp(d.y / jauh, -1.f, 1.f));
  float az = az0 + orbitAz_, elMau = el0 + orbitEl_, el = std::clamp(elMau, EL_MIN, EL_MAKS);
  float ce = std::cos(el), se = std::sin(el), ca = std::cos(az), sa = std::sin(az);
  vec3 h = vFwd_ * ca + vKanan_ * sa;
  posKam_ = lihatKam_ + h * (jauh * ce) + vec3{0, jauh * se, 0};
  upOrbit_ = {-h.x * se, ce - h.y * se, -h.z * se};
  orbitEl_ += el - elMau;   // clamped part written back so the drag does not accumulate invisible angle
  float minY = ground(posKam_.x, posKam_.z) + 2; if (posKam_.y < minY) posKam_.y = minY;
}

// uji3dJalanRaba.ts sinarDatar over both sources: the scenery triangles (rays at the three heights, from the
// body's centre and both sides of the RADIUS so a corner brushed diagonally also pushes) and the vehicle boxes
// (2-D slab test at the same heights). Distances are along the step direction from the body's centre line.
// A wall whose top is a kerb (NAIK_MAKS above the feet; KERB_PERON for platform geometry) is stepped on, not hit.
CameraRig::KenaDinding CameraRig::sinarDatar(vec3 kaki, float ax, float az, float jauh, const WalkInput& in) const {
  KenaDinding dekat;
  auto lebihDekat = [&](float d, float nx, float nz) { if (!dekat.ada || d < dekat.jarak) dekat = {d, nx, nz, true}; };
  const float px = -az, pz = ax;   // perpendicular in the (x, z) plane
  for (float h : TINGGI_SINAR) {
    const float y = kaki.y + h;
    if (in.mesh) for (float s : {0.f, -RADIUS_JALAN, RADIUS_JALAN}) {
      WalkCollider::WallHit k;
      vec3 o{kaki.x + px * s, y, kaki.z + pz * s};
      // walk the ray past kerbs: a hit whose top the walker steps over is skipped and the ray continues behind it
      float mulai = 0;
      for (int n = 0; n < 4 && mulai < jauh; ++n) {
        if (!in.mesh->wallRay({o.x + ax * mulai, y, o.z + az * mulai}, ax, az, jauh - mulai, k)) break;
        float d = mulai + k.dist;
        if (k.top <= kaki.y + (k.peron ? KERB_PERON : NAIK_MAKS)) { mulai = d + 0.01f; continue; }
        lebihDekat(d, k.nx, k.nz); break;
      }
    }
    if (in.boxes) for (const WalkBox& wb : *in.boxes) {
      const AABB& b = wb.box;
      if (!wb.wall || b.min.y > y || b.max.y < y || b.max.y <= kaki.y + NAIK_MAKS) continue;
      float t0 = 0, t1 = jauh; int sisi = -1;   // 2-D slab; the entry axis gives the face normal
      const float o[2] = {kaki.x, kaki.z}, d[2] = {ax, az}, mn[2] = {b.min.x, b.min.z}, mx[2] = {b.max.x, b.max.z};
      bool luar = false;
      for (int i = 0; i < 2 && !luar; ++i) {
        if (std::fabs(d[i]) < 1e-9f) { if (o[i] < mn[i] || o[i] > mx[i]) luar = true; continue; }
        float inv = 1 / d[i], a = (mn[i] - o[i]) * inv, c = (mx[i] - o[i]) * inv; if (a > c) std::swap(a, c);
        if (a > t0) { t0 = a; sisi = i; } if (c < t1) t1 = c;
        if (t0 > t1) luar = true;
      }
      if (luar) continue;
      float nx = sisi == 0 ? (ax > 0 ? -1.f : 1.f) : 0, nz = sisi == 1 ? (az > 0 ? -1.f : 1.f) : 0;
      if (sisi < 0) { nx = -ax; nz = -az; }   // started inside the box: push straight back
      lebihDekat(t0, nx, nz);
    }
  }
  return dekat;
}

// uji3dJalanKaki.ts luncur: the component of the step that enters a wall is dropped, the rest slides along it.
// Two rounds — the second wall of a corner is only seen after the first is obeyed.
void CameraRig::luncur(float& dx, float& dz, const WalkInput& in) const {
  for (int iter = 0; iter < 2; ++iter) {
    float jauh = std::hypot(dx, dz);
    if (jauh < 1e-6f) { dx = dz = 0; return; }
    float ax = dx / jauh, az = dz / jauh;
    // the ray is long enough for an oblique wall (cos >= MIRING_MIN) to be seen before the body reaches it
    KenaDinding k = sinarDatar(pejalan_, ax, az, jauh + RADIUS_JALAN / MIRING_MIN, in);
    if (!k.ada) return;
    float nl = std::hypot(k.nx, k.nz);
    if (nl < 1e-6f) { dx = dz = 0; return; }
    float nx = k.nx / nl, nz = k.nz / nl;
    if (nx * ax + nz * az > 0) { nx = -nx; nz = -nz; }   // back faces of unwound third-party meshes
    // allowed advance: until the body (a disc of RADIUS) touches the wall plane — the ray distance is along the
    // step, so an oblique approach stops RADIUS / cos earlier, not RADIUS (else a diagonal walk sinks into the wall)
    float miring = std::max(MIRING_MIN, -(nx * ax + nz * az));
    if (k.jarak > jauh + RADIUS_JALAN / miring) return;
    float boleh = std::max(0.f, k.jarak - RADIUS_JALAN / miring);
    float bx = ax * boleh, bz = az * boleh, sx = dx - bx, sz = dz - bz, d = sx * nx + sz * nz;
    dx = bx + (sx - nx * d); dz = bz + (sz - nz * d);
  }
}

// uji3dJalanKaki.ts Pejalan.langkah: slide along walls, then the floor under the feet — the ground, a box top or
// the nearest mesh floor probed from NAIK_MAKS above the feet (KERB_PERON for platform floors, so a 1 m platform is
// stepped onto at its edge; ramps and stairs are ordinary floors). Jump on the key's rising edge (double jump
// while the quota lasts), gravity otherwise; a ceiling stops the rise (head room RUANG_KEPALA over the eye).
void CameraRig::langkahPejalan(float dtRaw, const GroundFn& ground, const WalkInput& in, float yaw, float vJalan, float vLari) {
  const float dt = std::min(0.05f, std::max(0.f, dtRaw));   // a stalled frame must not teleport through a wall
  vec3 fwd{-std::sin(yaw), 0, -std::cos(yaw)}, right{std::cos(yaw), 0, -std::sin(yaw)};
  float v = in.run ? vLari : vJalan;
  vec3 move = fwd * in.forward + right * in.side;
  lajuPejalan_ = 0;
  if (dot(move, move) > 1e-6f) {
    move = normalize(move) * (v * dt);
    float dx = move.x, dz = move.z;
    luncur(dx, dz, in);
    pejalan_.x += dx; pejalan_.z += dz;
    float d = std::sqrt(dx * dx + dz * dz);
    tempuh_ += d;
    lajuPejalan_ = dt > 0 ? d / dt : 0;
    if (d > 1e-5f) {   // body yaw follows the direction actually travelled (sliding along a wall turns it too)
      float mau = std::atan2(-dz, dx);
      badanYaw_ += shortAngle(mau - badanYaw_) * (1 - std::exp(-dt / BADAN_TAU));
    }
  }
  // vertical: floor under the feet
  float lantai = ground(pejalan_.x, pejalan_.z); bool lantaiPeron = false;
  if (in.boxes) {
    float atas = pejalan_.y + NAIK_MAKS;
    for (const WalkBox& wb : *in.boxes) {
      const AABB& b = wb.box;
      if (pejalan_.x < b.min.x || pejalan_.x > b.max.x || pejalan_.z < b.min.z || pejalan_.z > b.max.z) continue;
      if (b.max.y <= atas && b.max.y >= atas - (NAIK_MAKS + 6) && b.max.y > lantai) lantai = b.max.y;
    }
  }
  if (in.mesh) {
    WalkCollider::FloorHit k;
    // probed from the kerb height first (a platform floor within KERB_PERON), else from the step height
    bool ada = in.mesh->floorBelow({pejalan_.x, pejalan_.y + KERB_PERON, pejalan_.z}, KERB_PERON + 6, k);
    if (ada && !(k.peron || k.y <= pejalan_.y + NAIK_MAKS)) ada = in.mesh->floorBelow({pejalan_.x, pejalan_.y + NAIK_MAKS, pejalan_.z}, NAIK_MAKS + 6, k);
    if (ada && k.y > lantai) { lantai = k.y; lantaiPeron = k.peron && k.y > pejalan_.y + NAIK_MAKS; }
  }
  bool tekanLompat = in.jump && !lompatSebelum_;
  lompatSebelum_ = in.jump;
  if (tekanLompat && (diTanah_ || lompatSisa_ > 0)) {
    if (diTanah_) lompatSisa_ = LOMPAT_MAKS;
    vyJalan_ = LAJU_LOMPAT; diTanah_ = false; --lompatSisa_;
  }
  // stick to the floor only when it is near: up/down within NAIK_MAKS (stairs, ramps), or a platform kerb up
  if (diTanah_ && vyJalan_ <= 0 && (std::fabs(lantai - pejalan_.y) <= NAIK_MAKS || (lantaiPeron && lantai - pejalan_.y <= KERB_PERON))) { pejalan_.y = lantai; vyJalan_ = 0; }
  else {
    vyJalan_ -= GRAVITASI * dt;
    float yBaru = pejalan_.y + vyJalan_ * dt;
    if (vyJalan_ > 0 && in.mesh) {   // ceiling: only while rising (a double jump inside a room must not land on its roof)
      float jangkau = MATA_JALAN + RUANG_KEPALA + (yBaru - pejalan_.y), atap;
      if (in.mesh->ceilingAbove({pejalan_.x, pejalan_.y + 0.05f, pejalan_.z}, std::max(0.f, jangkau - 0.05f), atap) && yBaru + MATA_JALAN + RUANG_KEPALA > atap) {
        yBaru = atap - MATA_JALAN - RUANG_KEPALA; vyJalan_ = 0;
      }
    }
    pejalan_.y = yBaru;
    if (pejalan_.y <= lantai) { pejalan_.y = lantai; vyJalan_ = 0; diTanah_ = true; lompatSisa_ = LOMPAT_MAKS; }
    else diTanah_ = false;
  }
}

// JALAN: the eye rides the walker (first person).
void CameraRig::langkahJalan(float dt, const GroundFn& ground, const WalkInput& in) {
  langkahPejalan(dt, ground, in, jalanYaw_, LAJU_JALAN, LAJU_LARI);
  float ayun = diTanah_ ? std::sin(tempuh_ * 2.1f) * 0.035f : 0;   // step bob from distance walked, not time; none in the air
  posKam_ = {pejalan_.x, pejalan_.y + MATA_JALAN + ayun, pejalan_.z};
  vec3 arah{-std::sin(jalanYaw_) * std::cos(jalanPitch_), std::sin(jalanPitch_), -std::cos(jalanYaw_) * std::cos(jalanPitch_)};
  lihatKam_ = posKam_ + arah * 60;
  camPos_ = posKam_; camLook_ = lihatKam_; camUp_ = {0, 1, 0};
}

// Boom length that clears the world: the walls (WalkCollider) and the vehicle boxes between the target and the
// eye pull the camera in. The wall ray is horizontal (the collider only knows horizontal rays), so a steep boom
// is tested over its horizontal reach — enough to stop the camera passing through a station wall.
float CameraRig::boomOrang(vec3 target, vec3 dir, float maks, const WalkInput& in) const {
  float jarak = maks;
  float hx = dir.x, hz = dir.z, hl = std::sqrt(hx * hx + hz * hz);
  if (in.mesh && hl > 1e-3f) {
    WalkCollider::WallHit k;
    float jauh = maks * hl;
    if (in.mesh->wallRay({target.x, target.y, target.z}, hx / hl, hz / hl, jauh, k)) jarak = std::min(jarak, std::max(0.f, k.dist / hl - 0.25f));
  }
  if (in.boxes) for (const WalkBox& wb : *in.boxes) {   // segment vs AABB (slab test along the boom)
    if (!wb.wall) continue;
    const AABB& b = wb.box;
    float t0 = 0, t1 = jarak; bool luar = false;
    const float o[3] = {target.x, target.y, target.z}, d[3] = {dir.x, dir.y, dir.z};
    const float mn[3] = {b.min.x, b.min.y, b.min.z}, mx[3] = {b.max.x, b.max.y, b.max.z};
    for (int i = 0; i < 3 && !luar; ++i) {
      if (std::fabs(d[i]) < 1e-9f) { if (o[i] < mn[i] || o[i] > mx[i]) luar = true; continue; }
      float inv = 1 / d[i], a = (mn[i] - o[i]) * inv, c = (mx[i] - o[i]) * inv; if (a > c) std::swap(a, c);
      t0 = std::max(t0, a); t1 = std::min(t1, c);
      if (t0 > t1) luar = true;
    }
    if (!luar) jarak = std::min(jarak, std::max(0.f, t0 - 0.25f));
  }
  return std::max(0.4f, jarak);
}

// ORANG: the walker carries the avatar, the camera orbits behind it (drag = yaw/pitch, scroll = boom).
void CameraRig::langkahOrang(float dt, const GroundFn& ground, const WalkInput& in) {
  langkahPejalan(dt, ground, in, orangYaw_, LAJU_ORANG, LARI_ORANG);
  vec3 target{pejalan_.x, pejalan_.y + MATA_ORANG, pejalan_.z};
  float cp = std::cos(orangPitch_), sp = std::sin(orangPitch_);
  vec3 arah{-std::sin(orangYaw_) * cp, sp, -std::cos(orangYaw_) * cp};   // camera view direction
  jarakOrang = std::clamp(jarakOrang, ORANG_MIN, ORANG_MAKS);
  float jarak = boomOrang(target, arah * -1.f, jarakOrang, in);
  posKam_ = target - arah * jarak;
  posKam_.y = std::max(posKam_.y, ground(posKam_.x, posKam_.z) + 0.4f);
  lihatKam_ = target;
  upKam_ = {0, 1, 0};
}

// KABIN: move the eye with the keys (clamped in rig()) and filter the subject's acceleration for the brake pitch.
void CameraRig::langkahKabin(float dt, const WalkInput& in, const TrainPath& t) {
  if (in.reset) resetKabin();
  float v = (in.run ? LAJU_KABIN_CEPAT : LAJU_KABIN) * std::max(0.f, dt);
  kabinMaju += in.forward * v; kabinSisi += in.side * v; kabinNaik += in.up * v;
  if (t.id != subjekId_) { subjekId_ = t.id; vSebelum_ = t.speed; aksel_ = 0; return; }
  float dtSim = std::max(0.f, dt) * (float)std::max(0.0, t.timeScale);
  if (dtSim <= 0) return;
  aksel_ += ((t.speed - vSebelum_) / dtSim - aksel_) * std::min(1.f, dtSim / AKSEL_TAU);
  vSebelum_ = t.speed;
}

void CameraRig::langkahZoom(float dt) {
  float mau = bolehTeropong() && (teropongTahan || teropongKunci) ? 1.f : 0.f;
  if (zoomCampur_ != mau) {
    float n = zoomCampur_ + (mau - zoomCampur_) * (1 - std::exp(-std::max(0.f, dt) / ZOOM_TAU));
    zoomCampur_ = std::fabs(n - mau) < 1e-3f ? mau : n;
  }
  fovKini_ = fovDariCampur(fovBaku(), zoomCampur_);
}

bool CameraRig::step(float dt, const TrainPath* subject, const GroundFn& ground, const WalkInput& walk) {
  langkahZoom(dt);
  if (mode == CamMode::Bebas) return true;
  if (mode == CamMode::Jalan) { langkahJalan(dt, ground, walk); return true; }
  if (mode == CamMode::Orang) {
    langkahOrang(dt, ground, walk);
    campurKam_ = std::min(1.f, campurKam_ + dt / 0.4f);
    float redam = 4 + (camProfile(mode).redam - 4) * campurKam_;
    float k = 1 - std::exp(-redam * std::max(0.f, dt));
    camPos_ = lerp(camPos_, posKam_, k); camLook_ = lerp(camLook_, lihatKam_, k); camUp_ = {0, 1, 0};
    return true;
  }
  if (!subject || !subject->valid()) return false;
  if (mode == CamMode::Kabin) langkahKabin(dt, walk, *subject);
  if (!rig(*subject, ground)) return false;
  toleh_ += dt;
  if (mode == CamMode::Kabin) {
    if (toleh_ > 1.2f) { float kk = 1 - std::exp(-3 * dt); lihatYaw_ -= lihatYaw_ * kk; lihatPitch_ -= lihatPitch_ * kk; }   // the neck returns by itself
    tolehKepala();
  } else orbitKe(ground);
  campurKam_ = std::min(1.f, campurKam_ + dt / 0.4f);
  float redam = 4 + (camProfile(mode).redam - 4) * campurKam_;
  float k = 1 - std::exp(-redam * dt);
  if (mode == CamMode::Kabin && campurKam_ >= 1) camPos_ = posKam_;   // position sticks absolutely (at 16-32x a lerp lags into the loco body); the look point keeps the "neck"
  else camPos_ = lerp(camPos_, posKam_, k);
  camLook_ = lerp(camLook_, lihatKam_, k);
  if (mode == CamMode::Kabin) camUp_ = normalize(lerp(camUp_, upKam_, k)); else camUp_ = upOrbit_;   // heading-up ATAS is born here
  return true;
}

void CameraRig::drag(float dx, float dy) {
  float sk = skalaSeret(fovKini_, fovBaku());   // slower while zoomed: screen pixels per drag pixel stay constant
  if (mode == CamMode::Kabin) { lihatYaw_ -= dx * DRAG_KABIN * sk; lihatPitch_ = std::clamp(lihatPitch_ - dy * DRAG_KABIN * sk, -1.2f, 1.2f); toleh_ = 0; }
  else if (mode == CamMode::Orang) { orangYaw_ -= dx * DRAG_ORBIT * sk; orangPitch_ = std::clamp(orangPitch_ - dy * DRAG_ORBIT * sk, -1.2f, 1.0f); }
  else if (mode == CamMode::Jalan) { jalanYaw_ -= dx * DRAG_JALAN * sk; jalanPitch_ = std::clamp(jalanPitch_ - dy * DRAG_JALAN * sk, -1.4f, 1.4f); }
  else if (mode != CamMode::Bebas) { orbitAz_ += dx * DRAG_ORBIT * sk; orbitEl_ += dy * DRAG_ORBIT * sk; }
}

void CameraRig::scroll(float steps) {
  float f = std::pow(0.9f, steps);
  switch (mode) {
    case CamMode::Kabin: fovKabin = std::clamp(fovKabin * f, 20.f, 90.f); break;   // zoom (fov); W/S move the eye
    case CamMode::Jalan: fovJalan = std::clamp(fovJalan * f, 45.f, 95.f); break;
    case CamMode::Orang: jarakOrang = std::clamp(jarakOrang / f, ORANG_MIN, ORANG_MAKS); break;   // scroll up = closer
    case CamMode::Samping: jarakSamping = std::clamp(jarakSamping * f, 8.f, 160.f); break;
    case CamMode::Atas: tinggiAtas = std::clamp(tinggiAtas * f, 40.f, 2000.f); break;
    case CamMode::Ekor: jarakEkor = std::clamp(jarakEkor * f, 10.f, 200.f); break;
    default: break;
  }
}

float CameraRig::fogDensity(float worldW) const {
  CamProfile p = camProfile(mode);
  float dekat = std::min(p.corridorFog ? worldW * 0.4f : p.fogNear, p.far * 0.6f);
  float jauh = std::min(p.corridorFog ? worldW * 2.2f : p.fogFar, p.far * 0.98f);
  float mid = (dekat + jauh) * 0.5f;
  return mid > 0 ? std::sqrt(std::log(2.f)) / mid : 0;   // 1 - exp(-(d·D)²) = 0.5 at the midpoint of the linear range
}

} // namespace eng
