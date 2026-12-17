// Resolve live fields on a copy. Saved canvases keep their editable placeholders.
import { LUNAR_DATE, LUNAR_MONTH, WEEKDAY, daysInMonth, lunarOf } from "../data/calendar.js";
import { describeCode, getWeather, windDirection, windLevel, type WeatherData } from "../data/weather.js";
import type { Db, Device } from "../db.js";
import { tagBatteryPercent } from "./db.js";
import type { Canvas } from "./types.js";

const pad = (n: number) => String(n).padStart(2, "0");
const weatherField = /{{(city|temp|humidity|sky|range|wind|feels|forecast)}}/;

export async function prepareCanvas(db: Db, c: Canvas, d: Device, now = new Date()) {
  const needsWeather = c.items.some(it => it.trend || it.type === "weatherIcon" ||
    weatherField.test(it.text ?? "") || it.runs?.some(r => weatherField.test(r.text)));
  const { WEATHER_LAT, WEATHER_LON, WEATHER_CITY } = process.env;
  const fallback = WEATHER_LAT && WEATHER_LON ? {
    name: WEATHER_CITY || "当地", lat: Number(WEATHER_LAT), lon: Number(WEATHER_LON), timezone: "auto",
  } : undefined;
  const weather = needsWeather ? await getWeather(db, now, fallback) : undefined;
  return resolveCanvas(c, now, weather, d.battery_v);
}

export function resolveCanvas(c: Canvas, now: Date, weather?: WeatherData, volts?: number | null): Canvas {
  const year = now.getFullYear(), month = now.getMonth() + 1, day = now.getDate();
  const lunar = lunarOf(year, month, day), today = weather?.daily[0];
  const fields: Record<string, string> = {
    date: year + "-" + pad(month) + "-" + pad(day), shortDate: pad(month) + "/" + pad(day),
    month: year + "年" + month + "月", day: pad(day), weekday: "星期" + WEEKDAY[now.getDay()],
    time: pad(now.getHours()) + ":" + pad(now.getMinutes()),
    lunar: (lunar.leap ? "闰" : "") + LUNAR_MONTH[lunar.month] + LUNAR_DATE[lunar.day],
    city: weather?.place.name ?? "天气", sky: weather ? describeCode(weather.current.code).text : "暂无数据",
    temp: weather ? Math.round(weather.current.temp) + "℃" : "--℃",
    humidity: weather ? Math.round(weather.current.humidity) + "%" : "--%",
    wind: weather ? windDirection(weather.current.windDir) + windLevel(weather.current.windKmh) + "级" : "风力 --",
    feels: weather ? "体感 " + Math.round(weather.current.feels) + "℃" : "体感 --",
    forecast: weather?.daily.slice(1,4).map((v,i) => ["明天","后天","大后天"][i] + " " +
      Math.round(v.tmin) + "~" + Math.round(v.tmax) + "℃").join("\n") ?? "",
    range: today ? Math.round(today.tmin) + " ~ " + Math.round(today.tmax) + "℃" : "请设置城市",
  };
  const replace = (s: string) => s.replace(/{{([a-zA-Z]+)}}/g, (original, k) => Object.hasOwn(fields, k) ? fields[k] : original);
  return { ...c, items: c.items.map(it => {
    if (it.type === "weatherIcon") return { ...it, preview: weather ? String(weather.current.code) : "", isDay: weather?.current.isDay };
    if (it.calendar) {
      const first = new Date(year, month - 1, 1).getDay(), count = daysInMonth(year, month);
      const cells = [WEEKDAY, ...Array.from({ length: Math.ceil((count + first) / 7) }, (_, r) =>
        WEEKDAY.map((_, i) => {
          const n = r * 7 + i - first + 1;
          return n > 0 && n <= count ? String(n) : "";
        }))];
      return { ...it, cells, today: day };
    }
    if (it.trend) {
      const temps = weather?.hourly.slice(0, 24).map(h => h.temp) ?? [];
      if (temps.length < 2) return { ...it, type: "text", text: "暂无逐小时预报", size: 12, align: "center" };
      const lo = Math.min(...temps), hi = Math.max(...temps);
      const points = temps.map((v,i): [number,number] => [
        Math.round(i * (it.w! - 3) / (temps.length - 1)) + 1,
        Math.round((hi === lo ? .5 : (hi - v) / (hi - lo)) * (it.h! - 3)) + 1,
      ]);
      return { ...it, points };
    }
    if (it.type === "text") return { ...it, text: replace(it.text ?? ""), runs: it.runs?.map(r => ({ ...r, text: replace(r.text) })) };
    if (it.device === "battery" && volts) return { ...it, preview: String(Math.round(tagBatteryPercent(volts * 1000) / 25)) };
    return it;
  }) };
}

// Only the template picker uses example weather. The editor and MQTT sender
// always use the target's configured location or an explicit missing-data label.
export const galleryWeather: WeatherData = {
  place: { name: "杭州", lat: 30.27, lon: 120.15, timezone: "Asia/Shanghai" },
  fetchedAt: "", current: { temp: 22, feels: 23, humidity: 62, code: 1, isDay: true, windDir: 45, windKmh: 10 },
  daily: [22, 20, 21, 23].map(t => ({ date: "", tmin: t - 4, tmax: t + 3, code: 1, pop: 0 })),
  hourly: [22,23,24,25,25,24,23,22,21,21,20,20,19,19,18,18,18,18,19,20,21,22,23,24]
    .map(temp => ({ time: "", temp, code: 1, pop: 0 })),
};
