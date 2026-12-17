// Types for the ink-gateway canvas protocol, ported 1:1 from the Go server (canvas.go /
// main.go) so the existing index.html designer keeps working unchanged.

export interface CanvasItem {
  type: string; // text/todo/rect/line/divider/table/list/qrcode/image/stroke/device/weather/imageslot
  text?: string;
  x: number;
  y: number;
  w?: number;
  h?: number;
  size?: number;
  color?: number; // 0=black 1=white 2=yellow 3=red
  font?: string;
  align?: string; // left/center/right
  bold?: boolean;
  done?: boolean;
  locked?: boolean;
  cells?: string[][];
  items?: string[];
  checks?: boolean[];
  points?: [number, number][];
  thickness?: number;
  data?: string; // image base64 (may carry a data: prefix) / QR content
  dither?: string; // hybrid/bayer/quantize/none
  shape?: "ellipse" | "rounded" | "diagonal-left" | "diagonal-right";
  header?: boolean;
  calendar?: boolean;
  today?: number;
  trend?: boolean;
  isDay?: boolean;
  fit?: string; // contain/cover/stretch
  runs?: TextRun[];
  device?: string; // clock/calendar/battery
  preview?: string; // time / battery level / weather "temp|code" / slot "1,3,2"
  slot_secs?: number;
  show_lunar?: boolean;
  banded_weekdays?: boolean;
  grid_lines?: boolean;
  twelve_hour?: boolean;
  group_id?: string;
}

export interface TextRun {
  text: string;
  font?: string;
  size?: number;
  color?: number;
  bold?: boolean;
}

export interface Canvas {
  background: number; // 0-3
  width: number;
  height: number;
  items: CanvasItem[];
  /** Target screen id (mac/name); set by the designer, else by the ?dev= query. */
  dev?: string;
}

export interface TodoItem {
  text: string;
  done: boolean;
}

/** A BLE tag as the gateway reports it in its status message. */
export interface TagDevice {
  name: string;
  mac: string;
  /** Logical canvas size (px); absent on older gateway firmware. */
  w?: number;
  h?: number;
  /** Battery voltage in millivolts (CR2450 coin cell). */
  battery_mv?: number;
  /** Size selected by the user instead of reported by the gateway. */
  manualSize?: boolean;
  /** WiFi/BLE signal strength in dBm. */
  rssi?: number;
}

export interface Gateway {
  id: string;
  online: boolean;
  content: string; // weather/todo/canvas/image
  devices: TagDevice[];
  lastSeen: number; // unix seconds
  todoItems: TodoItem[];
  heartbeatSec: number;
}
