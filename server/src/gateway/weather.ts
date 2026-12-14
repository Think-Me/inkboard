// Server-side weather for the gateway: Open-Meteo + render to 2bpp (ported from weather.go).
import type { Panel } from "../panels.js";
import { renderCanvas, weatherDesc } from "./canvas.js";
import { type Canvas as CanvasDef } from "./types.js";

export interface WeatherNow { temp: number; code: number }

export async function fetchWeather(lat: string, lon: string): Promise<WeatherNow> {
  const url = `https://api.open-meteo.com/v1/forecast?latitude=${encodeURIComponent(lat)}&longitude=${encodeURIComponent(lon)}&current_weather=true`;
  const resp = await fetch(url, { signal: AbortSignal.timeout(10_000) });
  if (!resp.ok) throw new Error(`weather service HTTP ${resp.status}`);
  const d = (await resp.json()) as { current_weather: { temperature: number; weathercode: number } };
  return { temp: d.current_weather.temperature, code: d.current_weather.weathercode };
}

/** Renders a weather snapshot (city optional) to the packed 2bpp frame. */
export function renderWeather(temp: number, code: number, panel: Panel, city = ""): Uint8Array {
  const c: CanvasDef = { background: 1, width: panel.width, height: panel.height, items: [] };
  if (city) c.items.push({ type: "text", text: city, x: 10, y: 6, size: 22, color: 0 });
  c.items.push({ type: "text", text: `${temp.toFixed(1)}C`, x: 10, y: 36, size: 40, color: 0 });
  c.items.push({ type: "text", text: weatherDesc(code), x: 10, y: 88, size: 20, color: 3 });
  return renderCanvas(c, panel);
}
