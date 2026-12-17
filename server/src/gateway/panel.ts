// Panels of the BLE price tags managed through the gateway. Same Ink/codes layout as the
// ESP32 panels (see panels.ts): 0=black 1=white 2=yellow 3=red, 4 px/byte MSB first.
import { type Panel, PANELS, orientedPanel } from "../panels.js";
import { resolveSpec, type ScreenSpec } from "./screen_specs.js";

/** The inkboard Panel for a screen spec; 400×300 reuses inkboard's 4.2" panel, else 2.13". */
export function specPanel(spec: ScreenSpec): Panel {
  if (spec.w === 400 && spec.h === 300) return PANELS["bwry42"]!;
  return PANELS["tag213"]!;
}

/** The panel for a tag resolution, resolved to a known spec (area-nearest fallback). */
export function tagPanel(width: number, height: number): Panel {
  const native = specPanel(resolveSpec(width, height));
  return orientedPanel(native, height > width ? "portrait" : "landscape");
}
