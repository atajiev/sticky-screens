"""Личные данные для экранов: задачи Trello и Google Calendar.

Ключи берутся из переменных окружения (секреты GitHub), в логи ничего личного не печатается:
  TRELLO_KEY, TRELLO_TOKEN  — доступ к Trello
  GCAL_ICS_URL              — секретный адрес календаря в формате iCal
"""
import datetime as dt
import json
import os
import re
import urllib.parse
import urllib.request

BOARD_ID = "6afcaa4e7b7d56ddff33369e"  # «Все проекты»
LISTS = {
    "week": "6afcac4d4276aebcfab13dad",    # 🎯 На этой неделе
    "todo": "6afcaa55025e3c4bb17015c2",    # 📋 Сделать
    "done": "6afcaa5745627722e7cc943a",    # ✅ Готово
    "work": "6afcaa556f22d609914786be",    # 🔨 В работе
    "wait": "6afcaa564ae13d00032a8ea2",    # ⏳ Ждём ответа
    "ideas": "6afcaa5513e504182bd152ff",   # 💡 Идеи
}
LIST_NAMES = {v: k for k, v in LISTS.items()}


def _get(url, timeout=20):
    req = urllib.request.Request(url, headers={"User-Agent": "sticky-screens/0.3"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def split_project(name):
    """«Шины: согласовать цены» → ("ШИНЫ", "согласовать цены")."""
    m = re.match(r"^\s*([^:—–\-]{2,18}?)\s*(?::|\s[—–-]\s)\s*(.+)$", name)
    if m:
        t = m.group(2).strip()
        return m.group(1).strip().upper(), t[:1].upper() + t[1:]
    t = name.strip()
    return "", t[:1].upper() + t[1:]


def fetch_trello(now):
    key, token = os.environ.get("TRELLO_KEY"), os.environ.get("TRELLO_TOKEN")
    if not key or not token:
        return None
    q = urllib.parse.urlencode({"key": key, "token": token, "filter": "open",
                                "fields": "name,idList,due,dueComplete,pos"})
    cards = json.loads(_get("https://api.trello.com/1/boards/%s/cards?%s" % (BOARD_ID, q)))
    return build_tasks(cards, now)


def build_tasks(cards, now):
    end_today = now.replace(hour=23, minute=59, second=59)
    items, overdue = [], 0
    for c in cards:
        lst = LIST_NAMES.get(c.get("idList"), "")
        if lst in ("done", "ideas"):
            continue
        due = None
        if c.get("due"):
            due = dt.datetime.fromisoformat(c["due"].replace("Z", "+00:00")).astimezone(now.tzinfo)
        done = bool(c.get("dueComplete"))
        is_over = bool(due and due < now and not done)
        overdue += is_over
        relevant = lst in ("week", "work") or (due is not None and due <= end_today and not done)
        if not relevant:
            continue
        tag, title = split_project(c["name"])
        if is_over:
            rank = 0
        elif due and due <= end_today:
            rank = 1
        elif lst == "week":
            rank = 2
        else:
            rank = 3
        items.append({"id": c["id"], "title": title, "tag": tag, "list": lst, "due": due.isoformat() if due else None,
                      "overdue": is_over, "rank": rank, "pos": c.get("pos", 0)})
    items.sort(key=lambda x: (x["rank"], x["due"] or "9999", x["pos"]))
    week = sorted([c for c in cards if c.get("idList") == LISTS["week"]], key=lambda c: c.get("pos", 0))
    main_task = None
    if week:
        tag, title = split_project(week[0]["name"])
        main_task = {"id": week[0]["id"], "title": title, "tag": tag}
    return {"items": items, "overdue": overdue, "main": main_task}


def fetch_calendar(now):
    url = os.environ.get("GCAL_ICS_URL")
    if not url:
        return None
    import icalendar
    import recurring_ical_events
    cal = icalendar.Calendar.from_ical(_get(url, timeout=30))
    start = now.replace(hour=0, minute=0, second=0, microsecond=0)
    end = start + dt.timedelta(days=2)
    events = []
    for ev in recurring_ical_events.of(cal).between(start, end):
        s = ev.get("DTSTART").dt
        e = ev.get("DTEND").dt if ev.get("DTEND") else None
        all_day = not isinstance(s, dt.datetime)
        if all_day:
            s = dt.datetime.combine(s, dt.time(0, 0), tzinfo=now.tzinfo)
            e = dt.datetime.combine(e, dt.time(0, 0), tzinfo=now.tzinfo) if e else s + dt.timedelta(days=1)
        else:
            s = s.astimezone(now.tzinfo)
            e = e.astimezone(now.tzinfo) if e else s
        events.append({"title": str(ev.get("SUMMARY", "(без названия)")), "start": s.isoformat(), "end": e.isoformat(),
                       "all_day": all_day, "where": str(ev.get("LOCATION", "") or "")})
    events.sort(key=lambda x: (x["start"], not x["all_day"]))
    return events


def mock_tasks(now):
    def card(i, name, lst, due=None, done=False):
        return {"id": "c%d" % i, "name": name, "idList": LISTS[lst], "pos": i,
                "due": due.astimezone(dt.timezone.utc).isoformat().replace("+00:00", "Z") if due else None,
                "dueComplete": done}
    cards = [
        card(1, "Шины: согласовать цены на CST", "week", now.replace(hour=18)),
        card(2, "Мото: оплатить счёт поставщику в Японии", "work", now - dt.timedelta(days=2)),
        card(3, "Еда: варианты названия бренда", "week", now - dt.timedelta(days=1)),
        card(4, "Личное: забрать документы", "todo", now.replace(hour=18)),
        card(5, "Личное: оплатить интернет", "week"),
        card(6, "МФО: созвон с юристом", "wait"),
    ]
    return build_tasks(cards, now)


def mock_calendar(now):
    d = now.replace(minute=0, second=0, microsecond=0)
    return [
        {"title": "Планёрка", "start": d.replace(hour=9, minute=30).isoformat(), "end": d.replace(hour=10).isoformat(), "all_day": False, "where": ""},
        {"title": "Таможня — партия CST", "start": d.replace(hour=13).isoformat(), "end": d.replace(hour=14).isoformat(), "all_day": False, "where": ""},
        {"title": "Звонок поставщику", "start": d.replace(hour=17).isoformat(), "end": d.replace(hour=17, minute=30).isoformat(), "all_day": False, "where": ""},
        {"title": "Встреча с партнёром", "start": (d + dt.timedelta(days=1)).replace(hour=11).isoformat(),
         "end": (d + dt.timedelta(days=1)).replace(hour=12).isoformat(), "all_day": False, "where": ""},
    ]


