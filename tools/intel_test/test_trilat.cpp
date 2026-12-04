// ============================================================
//  test_trilat.cpp — Host C++17 simulation tests for
//  TENGEN Swarm 2D/3D Trilateration, Calibration, and Replay Guard (Epic 2.3).
// ============================================================
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "swarm/trilateration.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

struct Rng {
  uint32_t s = 0xCAFEBABEu;
  float uniform(float lo, float hi) {
    s = s * 1664525u + 1013904223u;
    float u = (float)(s >> 8) / 16777216.0f;
    return lo + u * (hi - lo);
  }
};

static float synthRssi(float px, float py, float pz, float ax, float ay, float az,
                       float txRef, float n, float noiseDb) {
  float d = std::sqrt((px - ax) * (px - ax) + (py - ay) * (py - ay) + (pz - az) * (pz - az));
  if (d < 0.25f) d = 0.25f;
  return txRef - 10.0f * n * std::log10(d) + noiseDb;
}

static void test_3node_2d_noise() {
  // 3 non-collinear anchors around a 4x4m room
  const float ax[3] = { -1.8f, 1.8f, 0.0f };
  const float ay[3] = {  0.9f, 0.9f, 0.9f };
  const float az[3] = {  0.0f, 0.0f, 3.6f };
  const float txRef = -58.5f, n = 2.25f;
  Rng rng;

  double sqSum = 0.0;
  int count = 0;
  for (int ix = 0; ix < 10; ix++) {
    for (int iz = 0; iz < 10; iz++) {
      float tx = -1.4f + (2.8f * ix) / 9.0f;
      float tz =  0.4f + (2.8f * iz) / 9.0f;
      for (int t = 0; t < 5; t++) {
        AnchorObs obs[3];
        for (int k = 0; k < 3; k++) {
          float noise = rng.uniform(-3.0f, 3.0f);
          obs[k] = { ax[k], ay[k], az[k], synthRssi(tx, 0.9f, tz, ax[k], ay[k], az[k], txRef, n, noise), 1.0f, n };
        }
        TrilatResult r = trilaterateSwarm(obs, 3, txRef, n, 0.9f);
        CHECK(r.converged && r.nUsed == 3 && !r.is3d);
        float err = std::hypot(r.x - tx, r.z - tz);
        sqSum += (double)err * err;
        count++;
      }
    }
  }
  double rms = std::sqrt(sqSum / count);
  CHECK(rms < 0.80);
  std::printf("OK   3-node 2D trilateration under +-3 dB noise: RMS=%.3f m (<0.80 m, n=%d)\n", rms, count);
}

static void test_4node_3d_noise() {
  // 4 staggered floor-to-ceiling anchors spanning a 3.2x2.4x3.2m room volume
  const float ax[4] = { -1.6f, 1.6f, -1.6f, 1.6f };
  const float ay[4] = {  0.2f, 2.6f,  2.5f, 0.2f };
  const float az[4] = {  0.0f, 0.0f,  3.2f, 3.2f };
  const float txRef = -58.5f, n = 2.30f;
  Rng rng;

  double sqSum = 0.0, sqXz = 0.0;
  int count = 0;
  for (int i = 0; i < 200; i++) {
    float tx = rng.uniform(-1.2f, 1.2f);
    float ty = rng.uniform(0.5f, 2.1f);
    float tz = rng.uniform(0.4f, 2.8f);
    AnchorObs obs[4];
    for (int k = 0; k < 4; k++) {
      float noise = rng.uniform(-3.0f, 3.0f);
      obs[k] = { ax[k], ay[k], az[k], synthRssi(tx, ty, tz, ax[k], ay[k], az[k], txRef, n, noise), 1.0f, n };
    }
    TrilatResult r = trilaterateSwarm(obs, 4, txRef, n, 1.0f);
    CHECK(r.converged && r.nUsed == 4 && r.is3d);
    float dx = r.x - tx, dy = r.y - ty, dz = r.z - tz;
    sqXz += (double)(dx * dx + dz * dz);
    sqSum += (double)(dx * dx + dy * dy + dz * dz);
    count++;
  }
  double rmsXz = std::sqrt(sqXz / count);
  double rms = std::sqrt(sqSum / count);
  CHECK(rmsXz < 0.80);
  CHECK(rms < 0.80);
  std::printf("OK   4-node 3D trilateration under +-3 dB noise: 3D RMS=%.3f m, 2D RMS=%.3f m (<0.80 m, n=%d)\n", rms, rmsXz, count);
}

static void test_6node_swarm_with_multipath_dip() {
  const float ax[6] = { -1.6f, 1.6f, -1.6f, 1.6f, 0.0f, 0.0f };
  const float ay[6] = {  0.2f, 2.6f,  2.5f, 0.2f, 2.6f, 0.2f };
  const float az[6] = {  0.0f, 0.0f,  3.2f, 3.2f, 1.6f, 3.2f };
  const float txRef = -58.5f, n = 2.25f;
  Rng rng;

  double sqSum = 0.0;
  for (int i = 0; i < 150; i++) {
    float tx = rng.uniform(-1.2f, 1.2f);
    float ty = rng.uniform(0.5f, 2.1f);
    float tz = rng.uniform(0.4f, 2.8f);
    int dipNode = i % 6;
    AnchorObs obs[6];
    for (int k = 0; k < 6; k++) {
      float noise = rng.uniform(-3.0f, 3.0f) + (k == dipNode ? -12.0f : 0.0f);
      obs[k] = { ax[k], ay[k], az[k], synthRssi(tx, ty, tz, ax[k], ay[k], az[k], txRef, n, noise), 1.0f, n };
    }
    TrilatResult r = trilaterateSwarm(obs, 6, txRef, n, 1.0f);
    CHECK(r.converged && r.nUsed == 6 && r.is3d);
    float dx = r.x - tx, dy = r.y - ty, dz = r.z - tz;
    sqSum += (double)(dx * dx + dy * dy + dz * dz);
  }
  double rms = std::sqrt(sqSum / 150.0);
  std::printf("OK   6-node 3D Swarm with -12 dB multipath fade outlier: RMS=%.3f m (<0.80 m)\n", rms);
  std::fflush(stdout);
  CHECK(rms < 0.80);
}

static void test_2node_baseline_fallback() {
  AnchorObs obs[2] = {
    { -1.5f, 0.9f, 0.0f, -63.0f, 1.0f, 2.25f },
    {  1.5f, 0.9f, 0.0f, -66.0f, 1.0f, 2.25f },
  };
  TrilatResult r = trilaterateSwarm(obs, 2, -58.5f, 2.25f, 0.9f);
  CHECK(r.converged && r.nUsed == 2 && !r.is3d);
  CHECK(std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.z));
  CHECK(r.z > 0.0f && r.x < 0.0f); // closer to node 0 (-1.5)
  std::printf("OK   2-node legacy stereo baseline fallback verified (x=%.2f z=%.2f)\n", r.x, r.z);
}

static void test_multi_anchor_calibration() {
  const float ax[4] = { -1.5f, 1.5f, -1.5f, 1.5f };
  const float ay[4] = {  0.8f, 1.8f,  0.8f, 1.8f };
  const float az[4] = {  0.0f, 0.0f,  3.0f, 3.0f };
  const float trueOfs[4] = { 0.0f, -6.5f, 4.0f, -3.0f };
  const float trueN = 2.75f, txRef = -58.5f;
  const float pts[3][3] = { { 0.0f, 1.0f, 1.5f }, { -0.8f, 1.2f, 0.5f }, { 0.9f, 0.7f, 2.6f } };

  Rng rng;
  CalibSample samples[4 * 3 * 4];
  int ns = 0;
  for (int p = 0; p < 3; p++) {
    for (int rep = 0; rep < 4; rep++) {
      for (uint8_t u = 0; u < 4; u++) {
        float rssi = synthRssi(pts[p][0], pts[p][1], pts[p][2], ax[u], ay[u], az[u],
                               txRef, trueN, trueOfs[u] + rng.uniform(-1.0f, 1.0f));
        samples[ns++] = { u, ax[u], ay[u], az[u], pts[p][0], pts[p][1], pts[p][2], rssi };
      }
    }
  }
  CalibResult c = calibrateSwarmNodes(samples, ns, txRef, 2.25f);
  CHECK(c.ok);
  CHECK(std::fabs(c.pathLossN - trueN) < 0.15f);
  for (int u = 0; u < 4; u++) {
    CHECK(c.nodeValid[u]);
    CHECK(std::fabs(c.nodeOffsetDb[u] - trueOfs[u]) < 0.8f);
  }
  std::printf("OK   multi-anchor calibration: n=%.2f (true %.2f), rms=%.2f dB\n", c.pathLossN, trueN, c.rmsDb);
}

static void test_replay_guard() {
  SwarmReplayGuard g;
  CHECK(g.accept(10, 1));
  CHECK(!g.accept(10, 1));        // duplicate reject
  CHECK(g.accept(10, 5));
  CHECK(g.accept(10, 3));         // out-of-order inside 32-pkt window
  CHECK(!g.accept(10, 3));        // duplicate of out-of-order
  CHECK(g.accept(10, 40));
  CHECK(!g.accept(10, 5));        // too old (>32 behind)
  CHECK(!g.accept(11, 50));       // spoofed bootId with high seq rejected
  CHECK(g.accept(11, 1));         // valid fresh reboot accepted
  CHECK(!g.accept(11, 1));
  std::printf("OK   SwarmReplayGuard monotonic, sliding-window, and reboot protection\n");
}

int main() {
  test_3node_2d_noise();
  test_4node_3d_noise();
  test_6node_swarm_with_multipath_dip();
  test_2node_baseline_fallback();
  test_multi_anchor_calibration();
  test_replay_guard();
  std::printf("6 host trilateration tests passed\n");
  return 0;
}
