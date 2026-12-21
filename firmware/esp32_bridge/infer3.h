// Segundo clasificador (especies 152-493: Johto, Hoenn y Sinnoh). Reutiliza las capas, el relleno y los
// ganchos del segundo nucleo de infer2.h; solo cambia el modelo (model_v2b.h, simbolos PV3_).
#pragma once
#include "infer2.h"
#include "model_v2b.h"

#pragma GCC push_options
#pragma GCC optimize("O3")

struct PnFcJob3 { const uint8_t* cur; const int32_t* gap; float* sc; int lo, hi; };
static void pnFcRange3(const uint8_t* cur, const int32_t* gapSum, float* scores, int lo, int hi) {
  const float scale = PV3_GAP ? PV3_FC_SCALE / (float)PV3_FEAT_HW : PV3_FC_SCALE;
  for (int o = lo; o < hi; ++o) {
    const int8_t* wr = PV3_WF + o * PV3_FEAT;
    int32_t acc = 0;
    if (PV3_GAP) { for (int i = 0; i < PV3_FEAT; ++i) acc += gapSum[i] * wr[i]; }
    else { for (int i = 0; i < PV3_FEAT; ++i) acc += cur[i] * wr[i]; }
    scores[o] = (float)acc * scale * PV3_WFS[o] + PV3_BF[o];
  }
}
static void pnFcJobFn3(void* a) { PnFcJob3* j = (PnFcJob3*)a; pnFcRange3(j->cur, j->gap, j->sc, j->lo, j->hi); }

// Puntuaciones crudas (antes de la temperatura). a/b: PV3_MAXACT bytes cada uno.
static void pokeScores3(const uint8_t* chw, uint8_t* a, uint8_t* b, uint8_t* pad, float* scores) {
  const uint8_t* cur = chw;
  uint8_t* bufs[2] = {a, b};
  for (int k = 0; k < PV3_NL; ++k) {
    uint8_t* dst = bufs[k & 1];
    const PnLayer& L = PV3_L[k];
    pnPrep(cur, pad, L);
    if (pnRunOther) {
      int mid = (L.oc / 2) & ~1;  // mitades pares
      PnConvJob other = {dst, pad, &L, mid, L.oc};
      pnRunOther(pnConvJobFn, &other);
      pnConvRange(dst, pad, L, 0, mid);
      pnWaitOther();
    } else {
      pnConvRange(dst, pad, L, 0, L.oc);
    }
    cur = dst;
  }
  int32_t gapSum[PV3_GAP ? PV3_FEAT_C : 1];
  if (PV3_GAP) {
    for (int c = 0; c < PV3_FEAT_C; ++c) {
      int32_t s = 0;
      for (int i = 0; i < PV3_FEAT_HW; ++i) s += cur[c * PV3_FEAT_HW + i];
      gapSum[c] = s;
    }
  }
  if (pnRunOther) {
    PnFcJob3 other = {cur, gapSum, scores, PV3_NCLS / 2, PV3_NCLS};
    pnRunOther(pnFcJobFn3, &other);
    pnFcRange3(cur, gapSum, scores, 0, PV3_NCLS / 2);
    pnWaitOther();
  } else {
    pnFcRange3(cur, gapSum, scores, 0, PV3_NCLS);
  }
}

// Top-3 entre las especies del segundo modelo (Johto, Hoenn y Sinnoh) y probabilidad (%) de "desconocido".
static void pokeInfer3(const uint8_t* chw, uint8_t* a, uint8_t* b, uint8_t* pad,
                      uint16_t ids[3], float pct[3], float* unknownPct) {
  float s[PV3_NCLS];
  pokeScores3(chw, a, b, pad, s);
  float mx = s[0];
  for (int i = 1; i < PV3_NCLS; ++i) if (s[i] > mx) mx = s[i];
  float sum = 0;
  for (int i = 0; i < PV3_NCLS; ++i) { s[i] = expf((s[i] - mx) / PV3_TEMP); sum += s[i]; }
  *unknownPct = s[PV3_UNKNOWN] * 100.0f / sum;
  s[PV3_UNKNOWN] = -1;
  for (int k = 0; k < 3; ++k) {
    int best = 0;
    for (int i = 1; i < PV3_UNKNOWN; ++i) if (s[i] > s[best]) best = i;
    ids[k] = (uint16_t)best; pct[k] = s[best] * 100.0f / sum; s[best] = -1;
  }
}

#pragma GCC pop_options
