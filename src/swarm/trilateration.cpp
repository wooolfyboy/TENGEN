// ============================================================
//  trilateration.cpp — Weighted 2D/3D Levenberg-Marquardt RSSI
//  trilateration & multi-anchor room calibration.
// ============================================================
#include "swarm/trilateration.h"
#include <math.h>
#include <string.h>

static inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static bool solveLinear3x3(const float A[3][3], const float b[3], float x[3]) {
  float M[3][4];
  for (int r = 0; r < 3; r++) {
    M[r][0] = A[r][0];
    M[r][1] = A[r][1];
    M[r][2] = A[r][2];
    M[r][3] = b[r];
  }
  for (int col = 0; col < 3; col++) {
    int piv = col;
    float best = fabsf(M[col][col]);
    for (int r = col + 1; r < 3; r++) {
      float v = fabsf(M[r][col]);
      if (v > best) { best = v; piv = r; }
    }
    if (best < 1e-9f) return false;
    if (piv != col) {
      for (int c = col; c < 4; c++) {
        float tmp = M[col][c]; M[col][c] = M[piv][c]; M[piv][c] = tmp;
      }
    }
    float inv = 1.0f / M[col][col];
    for (int c = col; c < 4; c++) M[col][c] *= inv;
    for (int r = 0; r < 3; r++) {
      if (r == col) continue;
      float f = M[r][col];
      for (int c = col; c < 4; c++) M[r][c] -= f * M[col][c];
    }
  }
  x[0] = M[0][3];
  x[1] = M[1][3];
  x[2] = M[2][3];
  return true;
}

static float rssiDist(float rssi, float txRefDb, float n) {
  float expn = (txRefDb - rssi) / (10.0f * clampf(n, 1.4f, 4.5f));
  return clampf(powf(10.0f, expn), 0.20f, 16.0f);
}

TrilatResult trilaterateSwarm(const AnchorObs* obs, int nObs, float txRefDb,
                              float defaultN, float defaultY) {
  TrilatResult res{};
  res.y = defaultY;
  res.z = 1.5f;
  res.errM = 3.0f;
  if (!obs || nObs <= 0) return res;

  int n = nObs > SWARM_MAX_NODES ? SWARM_MAX_NODES : nObs;
  res.nUsed = (uint8_t)n;

  float nArr[SWARM_MAX_NODES];
  float wArr[SWARM_MAX_NODES];
  float xMin = obs[0].ax, xMax = obs[0].ax;
  float yMin = obs[0].ay, yMax = obs[0].ay, ySum = 0.0f;
  float zMin = obs[0].az, zMax = obs[0].az;
  float meanN = 0.0f;
  for (int i = 0; i < n; i++) {
    nArr[i] = (obs[i].pathLossN > 0.5f) ? clampf(obs[i].pathLossN, 1.4f, 4.5f) : clampf(defaultN, 1.4f, 4.5f);
    wArr[i] = (obs[i].weight > 0.0f) ? obs[i].weight : 1.0f;
    if (obs[i].ax < xMin) xMin = obs[i].ax;
    if (obs[i].ax > xMax) xMax = obs[i].ax;
    if (obs[i].ay < yMin) yMin = obs[i].ay;
    if (obs[i].ay > yMax) yMax = obs[i].ay;
    if (obs[i].az < zMin) zMin = obs[i].az;
    if (obs[i].az > zMax) zMax = obs[i].az;
    ySum += obs[i].ay;
    meanN += nArr[i];
  }
  meanN /= (float)n;
  float yMean = ySum / (float)n;

  if (n == 1) {
    float d = rssiDist(obs[0].rssi, txRefDb, nArr[0]);
    res.x = obs[0].ax;
    res.y = obs[0].ay;
    res.z = obs[0].az + d * 0.85f;
    res.errM = clampf(0.55f + d * 0.30f, 0.55f, 3.5f);
    res.is3d = false;
    res.converged = true;
    return res;
  }

  if (n == 2) {
    float d0 = rssiDist(obs[0].rssi, txRefDb, nArr[0]);
    float d1 = rssiDist(obs[1].rssi, txRefDb, nArr[1]);
    float dx = obs[1].ax - obs[0].ax;
    float dz = obs[1].az - obs[0].az;
    float D = hypotf(dx, dz);
    float midX = 0.5f * (obs[0].ax + obs[1].ax);
    float midZ = 0.5f * (obs[0].az + obs[1].az);
    if (D < 0.25f) {
      float dAvg = 0.5f * (d0 + d1);
      res.x = midX;
      res.y = yMean;
      res.z = midZ + dAvg;
      res.errM = clampf(0.50f + dAvg * 0.28f, 0.50f, 3.2f);
      res.is3d = false;
      res.converged = true;
      return res;
    }
    float ux = dx / D, uz = dz / D;
    float px = -uz, pz = ux;
    if (pz < 0.0f) { px = -px; pz = -pz; }
    float resid = 0.0f;
    float diffD = d0 - d1;
    if (fabsf(diffD) > D * 0.94f) {
      resid = fabsf(diffD) - D * 0.94f;
      float mid = 0.5f * (d0 + d1);
      float capped = (diffD > 0.0f ? 1.0f : -1.0f) * D * 0.94f;
      d0 = mid + 0.5f * capped;
      d1 = mid - 0.5f * capped;
    }
    float xMid = clampf((d0 * d0 - d1 * d1) / (2.0f * D), -D * 1.55f, D * 1.55f);
    float zSq = 0.5f * (d0 * d0 + d1 * d1 - 0.5f * D * D) - xMid * xMid;
    float vPerp = sqrtf(zSq > 0.06f ? zSq : 0.06f);
    res.x = midX + ux * xMid + px * vPerp;
    res.y = yMean;
    res.z = midZ + uz * xMid + pz * vPerp;
    res.errM = clampf(0.28f + 0.14f * sqrtf(d0 * d1) + resid * 0.22f, 0.28f, 2.8f);
    res.is3d = false;
    res.converged = true;
    return res;
  }

  // N >= 3: Levenberg-Marquardt in RSSI domain with exact Huber loss
  const bool is3d = (n >= 4 && (yMax - yMin) >= 0.35f);
  static constexpr float LN10 = 2.302585093f;
  const float yLo = (yMin - 0.35f > 0.0f) ? (yMin - 0.35f) : 0.0f;
  const float yHi = yMax + 0.55f;
  const float xLoHull = xMin - 0.35f, xHiHull = xMax + 0.35f;
  const float zLoHull = zMin - 0.35f, zHiHull = zMax + 0.35f;
  static constexpr float Y_PRIOR_W2 = 4.0f;
  static constexpr float HULL_W     = 16.0f;

  auto outHull = [](float v, float lo, float hi) -> float {
    if (v < lo) return v - lo;
    if (v > hi) return v - hi;
    return 0.0f;
  };

  auto evalCost = [&](const float p[3], float rOut[SWARM_MAX_NODES], float effWOut[SWARM_MAX_NODES]) -> float {
    float cost = 0.0f;
    for (int i = 0; i < n; i++) {
      float dx = p[0] - obs[i].ax;
      float dy = (is3d ? p[1] : yMean) - obs[i].ay;
      float dz = p[2] - obs[i].az;
      float dist = sqrtf(dx * dx + dy * dy + dz * dz + 0.0225f);
      float pred = txRefDb - 10.0f * nArr[i] * log10f(dist);
      float r = pred - obs[i].rssi;
      float absR = fabsf(r);
      float ew = (absR <= 5.0f) ? wArr[i] : (wArr[i] * (5.0f / absR));
      rOut[i] = r;
      effWOut[i] = ew;
      if (wArr[i] > 0.0f) {
        cost += (absR <= 5.0f) ? (0.5f * wArr[i] * r * r) : (wArr[i] * 5.0f * (absR - 2.5f));
      }
    }
    if (is3d) {
      float dyP = p[1] - yMean;
      cost += 0.5f * Y_PRIOR_W2 * dyP * dyP;
    }
    if (n >= 4) {
      float dxO = outHull(p[0], xLoHull, xHiHull);
      float dzO = outHull(p[2], zLoHull, zHiHull);
      cost += 0.5f * HULL_W * (dxO * dxO + dzO * dzO);
    }
    return cost;
  };

  auto runLm = [&](const float init[3], int maxIter, float pOut[3], bool& convOut) -> float {
    float p[3] = { init[0], is3d ? init[1] : yMean, init[2] };
    float r[SWARM_MAX_NODES], ew[SWARM_MAX_NODES];
    float cost = evalCost(p, r, ew);
    float lambda = 0.05f;
    convOut = false;

    for (int iter = 0; iter < maxIter; iter++) {
      float H[3][3] = {};
      float g[3] = {};
      for (int i = 0; i < n; i++) {
        if (ew[i] <= 0.0f) continue;
        float dx = p[0] - obs[i].ax;
        float dy = (is3d ? p[1] : yMean) - obs[i].ay;
        float dz = p[2] - obs[i].az;
        float d2 = dx * dx + dy * dy + dz * dz + 0.0225f;
        float k = -10.0f * nArr[i] / (LN10 * d2);
        float J[3] = { k * dx, is3d ? k * dy : 0.0f, k * dz };
        float w = ew[i];
        for (int a = 0; a < 3; a++) {
          g[a] += w * J[a] * r[i];
          for (int b = 0; b < 3; b++) H[a][b] += w * J[a] * J[b];
        }
      }

      if (!is3d) {
        H[1][0] = H[0][1] = H[1][2] = H[2][1] = 0.0f;
        H[1][1] = 1.0f;
        g[1] = 0.0f;
      } else {
        H[1][1] += Y_PRIOR_W2;
        g[1] += Y_PRIOR_W2 * (p[1] - yMean);
      }
      if (n >= 4) {
        float dxO = outHull(p[0], xLoHull, xHiHull);
        float dzO = outHull(p[2], zLoHull, zHiHull);
        if (dxO != 0.0f) { H[0][0] += HULL_W; g[0] += HULL_W * dxO; }
        if (dzO != 0.0f) { H[2][2] += HULL_W; g[2] += HULL_W * dzO; }
      }

      float A[3][3];
      memcpy(A, H, sizeof(A));
      for (int a = 0; a < 3; a++) {
        if (!is3d && a == 1) continue;
        A[a][a] += lambda * (H[a][a] + 1e-3f);
      }
      float negG[3] = { -g[0], -g[1], -g[2] };
      float delta[3] = {};
      if (!solveLinear3x3(A, negG, delta)) {
        lambda *= 4.0f;
        if (lambda > 1e5f) break;
        continue;
      }

      float cand[3] = {
        clampf(p[0] + delta[0], -25.0f, 25.0f),
        is3d ? clampf(p[1] + delta[1], yLo, yHi) : yMean,
        clampf(p[2] + delta[2], -25.0f, 25.0f),
      };
      float rCand[SWARM_MAX_NODES], ewCand[SWARM_MAX_NODES];
      float candCost = evalCost(cand, rCand, ewCand);
      if (candCost <= cost) {
        float stepNorm = sqrtf(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        p[0] = cand[0]; p[1] = cand[1]; p[2] = cand[2];
        memcpy(r, rCand, sizeof(r));
        memcpy(ew, ewCand, sizeof(ew));
        cost = candCost;
        lambda = clampf(lambda * 0.35f, 1e-4f, 1e4f);
        if (stepNorm < 1e-3f) { convOut = true; break; }
      } else {
        lambda *= 4.0f;
        if (lambda > 1e5f) break;
      }
    }
    pOut[0] = p[0]; pOut[1] = is3d ? p[1] : yMean; pOut[2] = p[2];
    if (!convOut && cost < 1e6f) convOut = true;
    return cost;
  };

  auto weightedCentroid = [&](int skipIdx, float out[3]) {
    float wx = 0.0f, wy = 0.0f, wz = 0.0f, wSum = 0.0f;
    for (int i = 0; i < n; i++) {
      if (i == skipIdx) continue;
      float wi = powf(10.0f, clampf(obs[i].rssi, -110.0f, -20.0f) / 20.0f) * wArr[i];
      wx += obs[i].ax * wi;
      wy += obs[i].ay * wi;
      wz += obs[i].az * wi;
      wSum += wi;
    }
    if (wSum > 0.0f) { out[0] = wx / wSum; out[1] = is3d ? (wy / wSum) : yMean; out[2] = wz / wSum; }
    else { out[0] = 0.0f; out[1] = yMean; out[2] = 1.0f; }
  };

  float cx = 0.0f, cz = 0.0f;
  int bestIdx = 0;
  for (int i = 0; i < n; i++) {
    cx += obs[i].ax;
    cz += obs[i].az;
    if (obs[i].rssi > obs[bestIdx].rssi) bestIdx = i;
  }
  cx /= (float)n; cz /= (float)n;

  float wc[3];
  weightedCentroid(-1, wc);
  float starts[3][3] = {
    { wc[0], wc[1], wc[2] + 0.35f },
    { cx, yMean, cz },
    { obs[bestIdx].ax, is3d ? obs[bestIdx].ay : yMean, obs[bestIdx].az + 0.40f },
  };

  float bestCost = 1e30f;
  float bestP[3] = { wc[0], wc[1], wc[2] };
  bool bestConv = false;
  const int nStarts = (n >= 5) ? 2 : 3;
  for (int s = 0; s < nStarts; s++) {
    float pCand[3];
    bool cOk = false;
    float c = runLm(starts[s], 24, pCand, cOk);
    if (c < bestCost) {
      bestCost = c;
      memcpy(bestP, pCand, sizeof(bestP));
      bestConv = cOk;
    }
  }

  float rFinal[SWARM_MAX_NODES], ewFinal[SWARM_MAX_NODES];
  evalCost(bestP, rFinal, ewFinal);

  // Leave-One-Out consensus pass for N >= 5 to reject multipath-faded node
  if (n >= 5) {
    float allSq = 0.0f;
    for (int i = 0; i < n; i++) allSq += rFinal[i] * rFinal[i];
    float allRms = sqrtf(allSq / (float)n);
    int bestDrop = -1;
    float bestRemRms = allRms;
    float bestLooP[3] = { bestP[0], bestP[1], bestP[2] };
    float centerInit[3] = { cx, yMean, cz };
    for (int drop = 0; drop < n; drop++) {
      float savedW = wArr[drop];
      wArr[drop] = 0.0f;
      float pDrop[3];
      bool okB = false;
      runLm(centerInit, 14, pDrop, okB);
      float rDrop[SWARM_MAX_NODES], ewDrop[SWARM_MAX_NODES];
      evalCost(pDrop, rDrop, ewDrop);
      float remSq = 0.0f;
      for (int i = 0; i < n; i++) if (i != drop) remSq += rDrop[i] * rDrop[i];
      float remRms = sqrtf(remSq / (float)(n - 1));
      wArr[drop] = savedW;
      // Multipath fade weakens measured RSSI, so predicted > measured (rDrop[drop] > 3.5 dB)
      if (rDrop[drop] > 3.5f && remRms < bestRemRms) {
        bestRemRms = remRms;
        bestDrop = drop;
        memcpy(bestLooP, pDrop, sizeof(bestLooP));
      }
    }
    if (bestDrop >= 0 && bestRemRms <= allRms * 0.80f) {
      wArr[bestDrop] = 0.0f;
      memcpy(bestP, bestLooP, sizeof(bestP));
      evalCost(bestP, rFinal, ewFinal);
    }
  }

  float wTotal = 0.0f, wSq = 0.0f, dMean = 0.0f;
  int dCnt = 0;
  for (int i = 0; i < n; i++) {
    if (wArr[i] <= 0.0f) continue;
    float dx = bestP[0] - obs[i].ax;
    float dy = (is3d ? bestP[1] : yMean) - obs[i].ay;
    float dz = bestP[2] - obs[i].az;
    dMean += sqrtf(dx * dx + dy * dy + dz * dz + 0.0225f);
    wSq += ewFinal[i] * rFinal[i] * rFinal[i];
    wTotal += ewFinal[i];
    dCnt++;
  }
  dMean = dCnt > 0 ? (dMean / (float)dCnt) : 2.0f;
  float rmsDb = wTotal > 0.0f ? sqrtf(wSq / wTotal) : 3.0f;
  float errM = dMean * (powf(10.0f, rmsDb / (10.0f * meanN)) - 1.0f);

  res.x = bestP[0];
  res.y = is3d ? bestP[1] : yMean;
  res.z = bestP[2];
  res.errM = clampf(errM, 0.15f, 3.5f);
  res.is3d = is3d;
  res.converged = bestConv;
  return res;
}

CalibResult calibrateSwarmNodes(const CalibSample* samples, int nSamples,
                                float txRefDb, float defaultN) {
  CalibResult out{};
  out.pathLossN = clampf(defaultN, 1.6f, 4.0f);
  if (!samples || nSamples <= 0) return out;

  float sumX[SWARM_MAX_NODES] = {};
  float sumY[SWARM_MAX_NODES] = {};
  int   cnt[SWARM_MAX_NODES] = {};

  for (int i = 0; i < nSamples; i++) {
    uint8_t u = samples[i].nodeIdx;
    if (u >= SWARM_MAX_NODES) continue;
    float dx = samples[i].tx - samples[i].rx;
    float dy = samples[i].ty - samples[i].ry;
    float dz = samples[i].tz - samples[i].rz;
    float d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (d < 0.25f) d = 0.25f;
    float x = -10.0f * log10f(d);
    float y = samples[i].rawRssi - txRefDb;
    sumX[u] += x;
    sumY[u] += y;
    cnt[u]++;
  }

  // Within-node fixed-effects regression cancels unknown per-node antenna offsets
  float sxx = 0.0f, sxy = 0.0f;
  for (int i = 0; i < nSamples; i++) {
    uint8_t u = samples[i].nodeIdx;
    if (u >= SWARM_MAX_NODES || cnt[u] < 2) continue;
    float dx = samples[i].tx - samples[i].rx;
    float dy = samples[i].ty - samples[i].ry;
    float dz = samples[i].tz - samples[i].rz;
    float d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (d < 0.25f) d = 0.25f;
    float x = -10.0f * log10f(d) - (sumX[u] / (float)cnt[u]);
    float y = (samples[i].rawRssi - txRefDb) - (sumY[u] / (float)cnt[u]);
    sxx += x * x;
    sxy += x * y;
  }
  if (sxx > 4.0f) {
    out.pathLossN = clampf(sxy / sxx, 1.6f, 4.0f);
  }

  int activeNodes = 0;
  for (int u = 0; u < SWARM_MAX_NODES; u++) {
    if (cnt[u] > 0) {
      out.nodeValid[u] = true;
      out.nodeOffsetDb[u] = clampf((sumY[u] - out.pathLossN * sumX[u]) / (float)cnt[u], -25.0f, 25.0f);
      activeNodes++;
    }
  }
  if (activeNodes == 0) return out;

  float sqErr = 0.0f;
  int used = 0;
  for (int i = 0; i < nSamples; i++) {
    uint8_t u = samples[i].nodeIdx;
    if (u >= SWARM_MAX_NODES || !out.nodeValid[u]) continue;
    float dx = samples[i].tx - samples[i].rx;
    float dy = samples[i].ty - samples[i].ry;
    float dz = samples[i].tz - samples[i].rz;
    float d = sqrtf(dx * dx + dy * dy + dz * dz);
    if (d < 0.25f) d = 0.25f;
    float pred = txRefDb + out.nodeOffsetDb[u] - 10.0f * out.pathLossN * log10f(d);
    float e = pred - samples[i].rawRssi;
    sqErr += e * e;
    used++;
  }
  out.rmsDb = used > 0 ? sqrtf(sqErr / (float)used) : 0.0f;
  out.ok = true;
  return out;
}
