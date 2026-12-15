// Panels of the BLE price tags managed through the gateway. Same Ink/codes layout as the
// ESP32 panels (see panels.ts): 0=black 1=white 2=yellow 3=red, 4 px/byte MSB first.
import { type Panel, PANELS } from "../panels.js";
import { resolveSpec, type ScreenSpec } from "./screen_specs.js";

/** 2.13" B/W/Y/R (250×122) — the gateway's default price tag. */
export const TAG213: Panel = {
  id: "tag213",
  name: '2.13" B/W/Y/R',
  width: 250,
  height: 122,
  colors: 4,
  codes: [0b00, 0b01, 0b10, 0b11],
  cornerRadius: 0,
  measured: { black: [30, 30, 30], white: [220, 215, 205], yellow: [200, 195, 60], red: [180, 50, 50] },
};

/** The inkboard Panel for a screen spec; 400×300 reuses inkboard's 4.2" B/W/Y/R panel. */
export function specPanel(spec: ScreenSpec): Panel {
  if (spec.w === 400 && spec.h === 300) return PANELS["bwry42"]!;
  return TAG213;
}

/** The panel for a tag resolution, resolved to a known spec (area-nearest fallback). */
export function tagPanel(width: number, height: number): Panel {
  return specPanel(resolveSpec(width, height));
}
