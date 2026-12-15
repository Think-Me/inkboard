// Screen-spec registry and target-size resolution, ported from screen_specs.go: a tag
// reports its logical canvas size (w/h); the server renders for that size.
import type { Db } from "../db.js";
import { getGateway } from "./db.js";

export interface ScreenSpec {
  w: number;
  h: number;
  label: string;
}

export const SCREEN_SPECS: ScreenSpec[] = [
  { w: 250, h: 122, label: "2.13寸 250×122" },
  { w: 400, h: 300, label: "4.2寸 ZKC42B 400×300" },
];

/** Exact w×h match, else the nearest by area, else the default 250×122. */
export function resolveSpec(w: number, h: number): ScreenSpec {
  for (const s of SCREEN_SPECS) {
    if (s.w === w && s.h === h) return s;
  }
  if (w > 0 && h > 0) {
    let best = SCREEN_SPECS[0];
    let bestDiff = areaDiff(w, h, best);
    for (const s of SCREEN_SPECS.slice(1)) {
      const d = areaDiff(w, h, s);
      if (d < bestDiff) { best = s; bestDiff = d; }
    }
    return best;
  }
  return SCREEN_SPECS[0];
}

function areaDiff(w: number, h: number, s: ScreenSpec): number {
  return Math.abs(w * h - s.w * s.h);
}

/** The target size for `dev` (mac/name) on a gateway, else the default spec. */
export function targetSize(db: Db, gwId: string, dev: string): { w: number; h: number } {
  if (dev) {
    const gw = getGateway(db, gwId);
    for (const d of gw?.devices ?? []) {
      if (d.mac === dev || d.name === dev) {
        if (d.w && d.w > 0 && d.h && d.h > 0) return { w: d.w, h: d.h };
      }
    }
  }
  const s = resolveSpec(0, 0);
  return { w: s.w, h: s.h };
}
