// Server-side weather for the gateway: Open-Meteo + render to 2bpp (ported from weather.go).
import { renderCanvas, weatherDesc } from "./canvas.js";
import { tagPanel } from "./panel.js";
import { type Canvas as CanvasDef } from "./types.js";

export interface WeatherNow { temp: number; code: number }

export async function fetchWeather(lat: string, lon: string): Promise<WeatherNow> {
  const url = `https://api.open-meteo.com/v1/forecast?latitude=${encodeURIComponent(lat)}&longitude=${encodeURIComponent(lon)}&current_weather=true`;
  const resp = await fetch(url, { signal: AbortSignal.timeout(10_000) });
  if (!resp.ok) throw new Error(`weather service HTTP ${resp.status}`);
  const d = (await resp.json()) as { current_weather: { temperature: number; weathercode: number } };
  return { temp: d.current_weather.temperature, code: d.current_weather.weathercode };
}

/** Renders a weather snapshot for a target size (base layout 250×122, scaled by height). */
export function renderWeather(temp: number, code: number, w: number, h: number, city = ""): Uint8Array {
  if (w <= 0) w = 250;
  if (h <= 0) h = 122;
  const scale = Math.max(1, h / 122);
  const pad = Math.round(10 * scale);
  const c: CanvasDef = { background: 1, width: w, height: h, items: [] };
  if (city) c.items.push({ type: "text", text: city, x: pad, y: Math.round(6 * scale), size: 22 * scale, color: 0 });
  c.items.push({ type: "text", text: `${temp.toFixed(1)}C`, x: pad, y: Math.round(36 * scale), size: 40 * scale, color: 0 });
  c.items.push({ type: "text", text: weatherDesc(code), x: pad, y: Math.round(88 * scale), size: 20 * scale, color: 3 });
  return renderCanvas(c, tagPanel(w, h));
}
