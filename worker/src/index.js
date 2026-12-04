// Закрытый сервер Sticky на Cloudflare Workers.
// Отдаёт устройству личные экраны из KV и выполняет действия (отметить задачу в Trello).
// Доступ — по ключу устройства; здесь хранится только его SHA-256, сам ключ в коде не лежит.

const DEVICE_KEY_SHA256 = "3b39c0331acb658c5e8d31a1fb0ef1c375d4a0b601a56e3ecde791e9998a61f8";

async function sha256hex(s) {
  const buf = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(s));
  return [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

function json(obj, status = 200) {
  return new Response(JSON.stringify(obj), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store" },
  });
}

export default {
  async fetch(req, env) {
    const url = new URL(req.url);
    if (url.pathname === "/") return new Response("sticky-api ok");

    const key = req.headers.get("x-key") || url.searchParams.get("k") || "";
    if ((await sha256hex(key)) !== DEVICE_KEY_SHA256) return json({ error: "forbidden" }, 403);

    let m;
    // Экраны и служебные файлы: /s/main.bin, /s/manifest.json, /s/tasks.json …
    if (req.method === "GET" && (m = url.pathname.match(/^\/s\/([a-z_]+)\.(bin|json)$/))) {
      const name = `${m[1]}.${m[2]}`;
      const val = await env.STICKY.get(name, "arrayBuffer");
      if (!val) return json({ error: "not found" }, 404);
      return new Response(val, {
        headers: {
          "content-type": m[2] === "bin" ? "application/octet-stream" : "application/json; charset=utf-8",
          "cache-control": "no-store",
        },
      });
    }

    // Отметить задачу выполненной: переносим карточку в «✅ Готово»
    if (req.method === "POST" && (m = url.pathname.match(/^\/trello\/done\/([0-9a-f]{24})$/))) {
      if (!env.TRELLO_KEY || !env.TRELLO_TOKEN) return json({ error: "trello not configured" }, 503);
      const q = new URLSearchParams({
        key: env.TRELLO_KEY,
        token: env.TRELLO_TOKEN,
        idList: env.DONE_LIST,
        dueComplete: "true",
        pos: "top",
      });
      const r = await fetch(`https://api.trello.com/1/cards/${m[1]}?${q}`, { method: "PUT" });
      return json({ ok: r.ok }, r.ok ? 200 : 502);
    }

    return json({ error: "not found" }, 404);
  },
};
// deploy 1796399520
