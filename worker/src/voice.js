// Голосовой ввод: запись WAV с устройства → Whisper (Workers AI) → картинка 800×480 с текстом.
// Шрифт — растровый, из render/voice_font.py (font.js), потому что в воркере нет Pillow.

import { FONTS } from "./font.js";

const W = 800, H = 480, ROW = W / 8;
const MAX_AUDIO = 1_200_000;   // ~37 с при 16 кГц / 16 бит; устройство шлёт до 15 с
const LOG_KEY = "voice_log.json";
const LOG_MAX = 50;

// Подсказка Whisper: словарь, который часто встречается в командах
const PROMPT = "Задача, Trello, календарь, встреча, калории, завтрак, обед, ужин, плов, таймер, минут, напомни, завтра.";

const faces = {};
function face(name) {
  if (!faces[name]) {
    const f = FONTS[name];
    faces[name] = { h: f.h, glyphs: f.glyphs, data: Uint8Array.from(atob(f.data), (c) => c.charCodeAt(0)) };
  }
  return faces[name];
}

function glyph(f, ch) {
  return f.glyphs[ch] || f.glyphs["?"];
}

function textWidth(f, s) {
  let w = 0;
  for (const ch of s) w += glyph(f, ch)[0];
  return w;
}

function setPx(buf, x, y) {
  if (x < 0 || y < 0 || x >= W || y >= H) return;
  buf[y * ROW + (x >> 3)] |= 0x80 >> (x & 7);
}

function fillRect(buf, x0, y0, w, h) {
  for (let y = y0; y < y0 + h; y++) for (let x = x0; x < x0 + w; x++) setPx(buf, x, y);
}

function drawText(buf, faceName, s, x, y) {
  const f = face(faceName);
  for (const ch of s) {
    const [gw, off] = glyph(f, ch);
    const rb = (gw + 7) >> 3;
    for (let gy = 0; gy < f.h; gy++) {
      for (let gx = 0; gx < gw; gx++) {
        if (f.data[off + gy * rb + (gx >> 3)] & (0x80 >> (gx & 7))) setPx(buf, x + gx, y + gy);
      }
    }
    x += gw;
  }
  return x;
}

// Перенос по словам; слишком длинное слово режется по буквам.
function wrap(faceName, text, maxW) {
  const f = face(faceName);
  const lines = [];
  let line = "";
  for (const word of text.split(/\s+/).filter(Boolean)) {
    const cand = line ? line + " " + word : word;
    if (textWidth(f, cand) <= maxW) { line = cand; continue; }
    if (line) lines.push(line);
    line = "";
    let part = "";
    for (const ch of word) {
      if (textWidth(f, part + ch) > maxW) { lines.push(part); part = ""; }
      part += ch;
    }
    line = part;
  }
  if (line) lines.push(line);
  return lines;
}

export function renderVoiceScreen(text, seconds) {
  const buf = new Uint8Array(ROW * H);
  const body = face("body");
  drawText(buf, "title", text ? "Вы сказали:" : "Не расслышал", 28, 18);
  drawText(buf, "small", `запись ${seconds.toFixed(1)} с`, W - 28 - textWidth(face("small"), `запись ${seconds.toFixed(1)} с`), 30);
  fillRect(buf, 28, 70, W - 56, 3);

  if (text) {
    const maxLines = Math.floor((H - 70 - 20 - 56) / (body.h + 6));
    let lines = wrap("body", text, W - 56);
    if (lines.length > maxLines) {
      lines = lines.slice(0, maxLines);
      lines[maxLines - 1] = lines[maxLines - 1].replace(/\s*\S*$/, "") + " …";
    }
    lines.forEach((l, i) => drawText(buf, "body", l, 28, 90 + i * (body.h + 6)));
  } else {
    drawText(buf, "body", "Скажите ещё раз — чуть громче,", 28, 110);
    drawText(buf, "body", "микрофон снизу, у отверстия.", 28, 110 + body.h + 6);
  }

  fillRect(buf, 0, H - 44, W, 44);
  // нижняя строка — белым по чёрному: рисуем в отдельный буфер и инвертируем полосу
  const foot = "Скоро: задачи, калории, таймер голосом   ·   любая кнопка — назад";
  const tmp = new Uint8Array(ROW * H);
  drawText(tmp, "small", foot, 28, H - 44 + 10);
  for (let i = (H - 44) * ROW; i < H * ROW; i++) buf[i] &= ~tmp[i];
  return buf;
}

function toBase64(bytes) {
  let s = "";
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
  return btoa(s);
}

export async function handleVoice(req, env) {
  const audio = new Uint8Array(await req.arrayBuffer());
  if (audio.length < 1000 || audio.length > MAX_AUDIO) {
    return new Response(JSON.stringify({ error: "bad audio size", size: audio.length }), { status: 400 });
  }
  const seconds = Math.max(0, audio.length - 44) / 32000;
  let text = "";
  try {
    const r = await env.AI.run("@cf/openai/whisper-large-v3-turbo", {
      audio: toBase64(audio),
      language: "ru",
      initial_prompt: PROMPT,
    });
    text = (r && r.text ? r.text : "").trim();
  } catch (e) {
    console.log("whisper error", e && e.message);
    return new Response(JSON.stringify({ error: "whisper failed" }), { status: 502 });
  }
  // Whisper на тишине иногда «слышит» подсказку или титры — считаем это пустым
  if (/^(продолжение следует|субтитры|редактор субтитров)/i.test(text) || text === PROMPT) text = "";

  // журнал последних фраз (для отладки и будущего разбора команд)
  try {
    const log = (await env.STICKY.get(LOG_KEY, "json")) || [];
    log.unshift({ t: new Date().toISOString(), s: Number(seconds.toFixed(1)), text });
    await env.STICKY.put(LOG_KEY, JSON.stringify(log.slice(0, LOG_MAX)));
  } catch (e) {
    console.log("log error", e && e.message);
  }

  return new Response(renderVoiceScreen(text, seconds), {
    headers: {
      "content-type": "application/octet-stream",
      "cache-control": "no-store",
      "x-text-len": String(text.length),
    },
  });
}
